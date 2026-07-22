// SPDX-License-Identifier: GPL-2.0
/*
 * phosphene - CRT post-processing for the framebuffer console
 *
 * Registers a virtual framebuffer for fbcon to render into and blits it to
 * the real scanout from a throttled worker. Right now that blit is a plain
 * dirty-region copy; the effect pipeline hangs off the same worker later.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/init.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/vmalloc.h>

#include "phosphene.h"

static bool enabled;
module_param(enabled, bool, 0);
MODULE_PARM_DESC(enabled, "start with effects on instead of bypass");

static char *output_fb = "auto";
module_param(output_fb, charp, 0);
MODULE_PARM_DESC(output_fb, "output target: auto, fbN, sysfb, phys:ADDR:WxH:PITCH");

static unsigned int refresh_hz = PHOS_DEF_HZ;
module_param(refresh_hz, uint, 0);
MODULE_PARM_DESC(refresh_hz, "worker rate, runtime-tunable via sysfs");

static char *preset = "trinitron";
module_param(preset, charp, 0);
MODULE_PARM_DESC(preset, "initial preset: off, trinitron, vt220, navi");

static char *mode = "shadow";
module_param(mode, charp, 0);
MODULE_PARM_DESC(mode, "shadow (own /dev/fbN) or inplace (wrap the target fb)");

struct phos_state phos;

static u32 phos_pseudo_palette[16];

void phos_damage(u32 y0, u32 y1)
{
	unsigned long flags;

	y1 = min(y1, phos.height);
	if (y0 >= y1)
		return;

	spin_lock_irqsave(&phos.damage_lock, flags);
	phos.dmg_y0 = min(phos.dmg_y0, y0);
	phos.dmg_y1 = max(phos.dmg_y1, y1);
	spin_unlock_irqrestore(&phos.damage_lock, flags);
}

/* no-op while a run is already pending, so producers can spam it */
void phos_kick(void)
{
	queue_delayed_work(phos.wq, &phos.work, 0);
}

static void phos_worker(struct work_struct *work)
{
	u64 period = div_u64(NSEC_PER_SEC,
			     (u32)clamp(READ_ONCE(phos.refresh_hz),
					PHOS_MIN_HZ, PHOS_MAX_HZ));
	u64 now = ktime_get_ns();
	u64 since = now - phos.last_frame_ns;
	unsigned long flags;
	u32 y0, y1, us;
	u64 dt;

	if (since < period) {
		queue_delayed_work(phos.wq, &phos.work,
				   nsecs_to_jiffies(period - since));
		return;
	}

	spin_lock_irqsave(&phos.damage_lock, flags);
	y0 = phos.dmg_y0;
	y1 = phos.dmg_y1;
	phos.dmg_y0 = U32_MAX;
	phos.dmg_y1 = 0;
	spin_unlock_irqrestore(&phos.damage_lock, flags);

	/* park; the next phos_damage() caller kicks us awake */
	if (y0 >= y1 &&
	    !(atomic_read(&phos.enabled) && phos_decay_pending()))
		return;
	if (!READ_ONCE(phos.live))
		return;

	/*
	 * The shadow is written under console_lock and read here without
	 * it. A torn glyph lasts one frame and self-heals on the next
	 * damage; taking console_lock per frame would cost far more.
	 */
	mutex_lock(&phos.lock);
	if (atomic_read(&phos.enabled)) {
		if (!phos.was_effects) {
			memset(phos.compose, 0,
			       (size_t)phos.pitch * phos.height);
			phos.was_effects = true;
		}
		if (y0 < y1)
			phos.frames_since_damage = 0;
		else
			phos.frames_since_damage++;
		phos_render(y0, y1);
	} else {
		phos.was_effects = false;
		if (y0 < y1)
			phos_output_copy_rows(phos.shadow +
					      (size_t)y0 * phos.pitch,
					      phos.pitch, y0, y1);
	}
	mutex_unlock(&phos.lock);

	phos.last_frame_ns = now;
	dt = ktime_get_ns() - now;
	us = (u32)div_u64(dt, NSEC_PER_USEC);
	phos.frames++;
	phos.last_us = us;
	/* symmetric rounding, or the ema settles a few us low */
	phos.avg_us += (u32)((((s32)us - (s32)phos.avg_us) + 4) >> 3);
	if (dt > period)
		phos.dropped++;

	queue_delayed_work(phos.wq, &phos.work, nsecs_to_jiffies(period));
}

/*
 * fbcon draws through the accel ops, not through mmap, so deferred I/O
 * alone never sees console output. Wrap the sys_* ops and mark rows dirty
 * ourselves. These run under console_lock, possibly in atomic context.
 */
void phos_fb_fillrect(struct fb_info *info, const struct fb_fillrect *rect)
{
	sys_fillrect(phos.draw_info, rect);
	WRITE_ONCE(phos.live, true);
	phos_damage(rect->dy, rect->dy + rect->height);
	phos_kick();
}

void phos_fb_copyarea(struct fb_info *info, const struct fb_copyarea *area)
{
	sys_copyarea(phos.draw_info, area);
	WRITE_ONCE(phos.live, true);
	phos_damage(area->dy, area->dy + area->height);
	phos_kick();
}

void phos_fb_imageblit(struct fb_info *info, const struct fb_image *image)
{
	sys_imageblit(phos.draw_info, image);
	WRITE_ONCE(phos.live, true);
	phos_damage(image->dy, image->dy + image->height);
	phos_kick();
}

static ssize_t phos_fb_write(struct fb_info *info, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	u32 off = (u32)*ppos;
	ssize_t ret;

	ret = fb_sys_write(info, buf, count, ppos);
	if (ret > 0) {
		WRITE_ONCE(phos.live, true);
		phos_damage(off / phos.pitch,
			    (off + (u32)ret + phos.pitch - 1) / phos.pitch);
		phos_kick();
	}
	return ret;
}

static void phos_deferred_io(struct fb_info *info,
			     struct list_head *pagereflist)
{
	struct fb_deferred_io_pageref *pref;
	u32 y0 = U32_MAX;
	u32 y1 = 0;

	list_for_each_entry(pref, pagereflist, list) {
		u32 off = (u32)pref->offset;

		y0 = min(y0, off / phos.pitch);
		y1 = max(y1, (off + (u32)PAGE_SIZE + phos.pitch - 1) /
			     phos.pitch);
	}
	WRITE_ONCE(phos.live, true);
	phos_damage(y0, y1);
	phos_kick();
}

static int phos_fb_check_var(struct fb_var_screeninfo *var,
			     struct fb_info *info)
{
	if (var->xres != phos.width || var->yres != phos.height ||
	    var->bits_per_pixel != 32)
		return -EINVAL;

	*var = info->var;
	return 0;
}

static int phos_fb_setcolreg(u_int regno, u_int red, u_int green, u_int blue,
			     u_int transp, struct fb_info *info)
{
	u32 *pal = info->pseudo_palette;

	if (regno >= ARRAY_SIZE(phos_pseudo_palette))
		return -EINVAL;

	pal[regno] = (red & 0xff00) << 8 | (green & 0xff00) | blue >> 8;
	return 0;
}

static const struct fb_ops phos_fb_ops = {
	.owner		= THIS_MODULE,
	.fb_read	= fb_sys_read,
	.fb_write	= phos_fb_write,
	.fb_fillrect	= phos_fb_fillrect,
	.fb_copyarea	= phos_fb_copyarea,
	.fb_imageblit	= phos_fb_imageblit,
	.fb_check_var	= phos_fb_check_var,
	.fb_setcolreg	= phos_fb_setcolreg,
	.fb_mmap	= fb_deferred_io_mmap,
};

static struct fb_deferred_io phos_defio = {
	.delay		= HZ / 30,
	.deferred_io	= phos_deferred_io,
};

static int phos_fb_register(void)
{
	struct fb_info *info;
	int ret;

	info = framebuffer_alloc(0, NULL);
	if (!info)
		return -ENOMEM;

	info->screen_buffer = (char *)phos.shadow;
	info->fbops = &phos_fb_ops;
	info->fbdefio = &phos_defio;
	info->flags = FBINFO_VIRTFB;
	info->pseudo_palette = phos_pseudo_palette;

	strscpy(info->fix.id, "phosphenefb", sizeof(info->fix.id));
	info->fix.type = FB_TYPE_PACKED_PIXELS;
	info->fix.visual = FB_VISUAL_TRUECOLOR;
	info->fix.line_length = phos.pitch;
	info->fix.smem_len = phos.pitch * phos.height;

	info->var.xres = phos.width;
	info->var.yres = phos.height;
	info->var.xres_virtual = phos.width;
	info->var.yres_virtual = phos.height;
	info->var.bits_per_pixel = 32;
	info->var.red = (struct fb_bitfield){ .offset = 16, .length = 8 };
	info->var.green = (struct fb_bitfield){ .offset = 8, .length = 8 };
	info->var.blue = (struct fb_bitfield){ .offset = 0, .length = 8 };
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.height = -1;
	info->var.width = -1;
	info->var.vmode = FB_VMODE_NONINTERLACED;

	ret = fb_deferred_io_init(info);
	if (ret) {
		framebuffer_release(info);
		return ret;
	}

	phos.draw_info = info;
	ret = register_framebuffer(info);
	if (ret) {
		fb_deferred_io_cleanup(info);
		framebuffer_release(info);
		phos.draw_info = NULL;
		return ret;
	}

	phos.info = info;
	pr_info("fb%d ready, map a console to it with con2fbmap\n",
		info->node);
	return 0;
}

static int __init phos_init(void)
{
	int ret;

	phos.inplace = !strcmp(mode, "inplace");
	if (!phos.inplace && strcmp(mode, "shadow")) {
		pr_err("unknown mode '%s'\n", mode);
		return -EINVAL;
	}

	spin_lock_init(&phos.damage_lock);
	mutex_init(&phos.lock);
	phos.dmg_y0 = U32_MAX;
	phos.refresh_hz = clamp((int)refresh_hz, PHOS_MIN_HZ, PHOS_MAX_HZ);

	ret = phos_output_attach(output_fb);
	if (ret)
		return ret;

	phos.width = phos.out.width;
	phos.height = phos.out.height;
	phos.pitch = phos.width * PHOS_BYPP;
	if (phos.width < PHOS_MIN_WIDTH || phos.width > PHOS_MAX_WIDTH ||
	    phos.height < PHOS_MIN_HEIGHT || phos.height > PHOS_MAX_HEIGHT) {
		pr_err("output %ux%u out of range\n", phos.width, phos.height);
		ret = -EINVAL;
		goto err_output;
	}

	phos.shadow = vzalloc((size_t)phos.pitch * phos.height);
	if (!phos.shadow) {
		ret = -ENOMEM;
		goto err_output;
	}

	phos.compose = kvzalloc((size_t)phos.pitch * phos.height, GFP_KERNEL);
	if (!phos.compose) {
		ret = -ENOMEM;
		goto err_shadow;
	}

	phos.bw = max(1U, phos.width >> PHOS_BLOOM_SHIFT);
	phos.bh = max(1U, phos.height >> PHOS_BLOOM_SHIFT);
	phos.bloom = kvcalloc((size_t)phos.bw * phos.bh, sizeof(u16),
			      GFP_KERNEL);
	phos.bloom_tmp = kvcalloc((size_t)phos.bw * phos.bh, sizeof(u16),
				  GFP_KERNEL);
	phos.bloom_row = kcalloc(phos.bw, sizeof(u16), GFP_KERNEL);
	phos.line = kmalloc_array(phos.width, sizeof(u32), GFP_KERNEL);
	if (!phos.bloom || !phos.bloom_tmp || !phos.bloom_row || !phos.line) {
		ret = -ENOMEM;
		goto err_compose;
	}

	phos.wq = alloc_ordered_workqueue("phosphene", 0);
	if (!phos.wq) {
		ret = -ENOMEM;
		goto err_compose;
	}
	INIT_DELAYED_WORK(&phos.work, phos_worker);

	ret = phos_apply_preset(preset);
	if (ret == -EINVAL) {
		pr_warn("unknown preset '%s', using trinitron\n", preset);
		ret = phos_apply_preset("trinitron");
	}
	if (ret)
		goto err_wq;

	if (phos.inplace)
		ret = phos_inplace_attach();
	else
		ret = phos_fb_register();
	if (ret)
		goto err_wq;

	ret = phos_toggle_init();
	if (ret)
		goto err_wq;

	ret = phos_sysfs_init();
	if (ret)
		goto err_toggle;

	/*
	 * Registration comes last: once the fb is visible it can be opened,
	 * and a failing-init unwind must never yank a live framebuffer.
	 */
	if (phos.inplace)
		ret = phos_inplace_attach();
	else
		ret = phos_fb_register();
	if (ret)
		goto err_sysfs;

	if (enabled)
		phos_set_enabled(true, "modparam");

	return 0;

err_sysfs:
	phos_sysfs_exit();
err_toggle:
	phos_toggle_exit();
err_wq:
	destroy_workqueue(phos.wq);
	phos_lut_free(phos.lut);
err_compose:
	kvfree(phos.bloom);
	kvfree(phos.bloom_tmp);
	kfree(phos.bloom_row);
	kfree(phos.line);
	kvfree(phos.compose);
err_shadow:
	vfree(phos.shadow);
err_output:
	phos_output_detach();
	return ret;
}

static void __exit phos_exit(void)
{
	/*
	 * fbcon must be remapped away from us before rmmod can run at all
	 * (the con2fb binding holds a module ref), and remapping repaints
	 * the target. No restore blit here: with a never-mapped console it
	 * would splat our all-black shadow over someone else's screen.
	 */
	atomic_set(&phos.enabled, 0);
	phos_sysfs_exit();
	phos_toggle_exit();

	/* quiesce every damage producer, then the worker, in that order */
	if (phos.inplace) {
		phos_inplace_detach();
	} else {
		unregister_framebuffer(phos.info);
		fb_deferred_io_cleanup(phos.info);
		framebuffer_release(phos.info);
	}
	cancel_delayed_work_sync(&phos.work);
	destroy_workqueue(phos.wq);
	phos_output_detach();
	phos_lut_free(phos.lut);
	kvfree(phos.bloom);
	kvfree(phos.bloom_tmp);
	kfree(phos.bloom_row);
	kfree(phos.line);
	kvfree(phos.compose);
	vfree(phos.shadow);
}

module_init(phos_init);
module_exit(phos_exit);

MODULE_AUTHOR("vmfunc");
MODULE_DESCRIPTION("CRT post-processing for the framebuffer console");
MODULE_LICENSE("GPL");
