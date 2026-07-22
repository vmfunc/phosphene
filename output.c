// SPDX-License-Identifier: GPL-2.0
/*
 * Output targets. Two ways to reach the real scanout:
 *
 * fbdev: open the target /dev/fbN and write through its screen_base. The
 * open file pins the driver module, and file->private_data is the only way
 * left to resolve a foreign fb_info since registered_fb[] went private in
 * 5.18. Works for efifb, vesafb, plain simplefb.
 *
 * phys: map the firmware scanout region that sysfb hands out. simpledrm's
 * fbdev emulation renders into a shadow buffer, so writing its screen_base
 * goes nowhere; mapping the BOOTFB region directly does what we want.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/console.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/major.h>
#include <linux/module.h>
#include <linux/platform_data/simplefb.h>
#include <linux/platform_device.h>

#include "phosphene.h"

static bool phos_format_ok(const struct fb_var_screeninfo *var)
{
	return var->bits_per_pixel == 32 && var->red.offset == 16 &&
	       var->green.offset == 8 && var->blue.offset == 0;
}

static int phos_output_fbdev(const char *name, bool probing)
{
	struct fb_info *target;
	struct file *filp;
	char path[32];
	int ret;

	snprintf(path, sizeof(path), "/dev/%s", name);
	filp = filp_open(path, O_RDWR, 0);
	if (IS_ERR(filp)) {
		if (!probing)
			pr_err("cannot open %s: %pe\n", path, filp);
		return PTR_ERR(filp);
	}

	ret = -EINVAL;
	if (imajor(file_inode(filp)) != FB_MAJOR) {
		if (!probing)
			pr_err("%s is not a framebuffer device\n", path);
		goto err_put;
	}

	target = filp->private_data;
	if (target->fbdefio || !target->screen_base) {
		if (!probing)
			pr_err("%s (%s) is a shadowed fb, use output_fb=sysfb\n",
			       path, target->fix.id);
		goto err_put;
	}
	if (!phos_format_ok(&target->var)) {
		/* TODO: RGB565 targets */
		if (!probing)
			pr_err("%s is not XRGB8888 (%u bpp)\n", path,
			       target->var.bits_per_pixel);
		goto err_put;
	}
	if (target->fix.line_length < target->var.xres * PHOS_BYPP) {
		if (!probing)
			pr_err("%s pitch %u too small for %u px rows\n",
			       path, target->fix.line_length,
			       target->var.xres);
		goto err_put;
	}

	phos.out.kind = PHOS_OUT_FBDEV;
	phos.out.filp = filp;
	phos.out.target = target;
	phos.out.width = target->var.xres;
	phos.out.height = target->var.yres;
	phos.out.pitch = target->fix.line_length;
	snprintf(phos.out.desc, sizeof(phos.out.desc), "%s (%s)", name,
		 target->fix.id);
	return 0;

err_put:
	fput(filp);
	return ret;
}

static int phos_output_sysfb(bool probing)
{
	struct simplefb_platform_data *pd;
	struct platform_device *pdev;
	struct resource *res;
	struct device *dev;
	int ret = -EINVAL;

	dev = bus_find_device_by_name(&platform_bus_type, NULL,
				      "simple-framebuffer.0");
	if (!dev) {
		if (!probing)
			pr_err("no sysfb simple-framebuffer device\n");
		return -ENODEV;
	}

	pdev = to_platform_device(dev);
	pd = dev_get_platdata(dev);
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!pd || !res)
		goto err_put;

	if (strcmp(pd->format, "x8r8g8b8") && strcmp(pd->format, "a8r8g8b8")) {
		if (!probing)
			pr_err("sysfb format %s unsupported\n", pd->format);
		goto err_put;
	}
	if (pd->stride < pd->width * PHOS_BYPP ||
	    (u64)pd->stride * pd->height > resource_size(res))
		goto err_put;

	phos.out.base = ioremap_wc(res->start, resource_size(res));
	if (!phos.out.base) {
		ret = -ENOMEM;
		goto err_put;
	}

	phos.out.kind = PHOS_OUT_PHYS;
	phos.out.sysfb_dev = dev;
	phos.out.width = pd->width;
	phos.out.height = pd->height;
	phos.out.pitch = pd->stride;
	snprintf(phos.out.desc, sizeof(phos.out.desc), "sysfb @%pa",
		 &res->start);
	return 0;

err_put:
	put_device(dev);
	return ret;
}

static int phos_output_phys(const char *spec)
{
	u32 w, h, pitch;
	u64 base;

	if (sscanf(spec, "phys:%llx:%ux%u:%u", &base, &w, &h, &pitch) != 4) {
		pr_err("output_fb phys spec is phys:ADDR:WxH:PITCH\n");
		return -EINVAL;
	}
	if (w < PHOS_MIN_WIDTH || w > PHOS_MAX_WIDTH ||
	    h < PHOS_MIN_HEIGHT || h > PHOS_MAX_HEIGHT ||
	    pitch < w * PHOS_BYPP) {
		pr_err("bad phys geometry %ux%u pitch %u\n", w, h, pitch);
		return -EINVAL;
	}

	phos.out.base = ioremap_wc(base, (resource_size_t)pitch * h);
	if (!phos.out.base)
		return -ENOMEM;

	phos.out.kind = PHOS_OUT_PHYS;
	phos.out.width = w;
	phos.out.height = h;
	phos.out.pitch = pitch;
	snprintf(phos.out.desc, sizeof(phos.out.desc), "phys @%llx", base);
	return 0;
}

int phos_output_attach(const char *spec)
{
	int ret;

	if (!strcmp(spec, "auto")) {
		ret = phos_output_fbdev("fb0", true);
		if (ret)
			ret = phos_output_sysfb(true);
		if (ret)
			pr_err("no usable output found, set output_fb= (fbN, sysfb, phys:...)\n");
	} else if (!strncmp(spec, "phys:", 5)) {
		ret = phos_output_phys(spec);
	} else if (!strcmp(spec, "sysfb")) {
		ret = phos_output_sysfb(false);
	} else if (!strncmp(spec, "fb", 2)) {
		ret = phos_output_fbdev(spec, false);
	} else {
		pr_err("unparseable output_fb '%s'\n", spec);
		ret = -EINVAL;
	}

	if (!ret)
		pr_info("output: %s, %ux%u\n", phos.out.desc, phos.out.width,
			phos.out.height);
	return ret;
}

void phos_output_detach(void)
{
	switch (phos.out.kind) {
	case PHOS_OUT_FBDEV:
		/*
		 * TODO: nothing notices if the target driver unbinds while
		 * we hold it. The open file keeps the module alive, which
		 * covers rmmod, but not an explicit device unbind.
		 */
		fput(phos.out.filp);
		break;
	case PHOS_OUT_PHYS:
		iounmap(phos.out.base);
		if (phos.out.sysfb_dev)
			put_device(phos.out.sysfb_dev);
		break;
	case PHOS_OUT_NONE:
		break;
	}
	phos.out.kind = PHOS_OUT_NONE;
}

static struct fb_ops phos_inplace_ops;
static const struct fb_ops *phos_orig_ops;

/* src points at the first row to copy, not the buffer base */
void phos_output_copy_rows(const void *src, u32 src_pitch, u32 y0, u32 y1)
{
	u32 line = phos.width * PHOS_BYPP;
	const u8 *s = src;
	u8 __iomem *d;
	u32 y;

	if (phos.out.kind == PHOS_OUT_FBDEV) {
		/* target driver unbound under us; don't scribble on its
		 * grave. Narrow guard, not a full answer.
		 */
		if (!READ_ONCE(phos.out.target->dev))
			return;
		d = (u8 __iomem *)phos.out.target->screen_base;
	} else {
		d = phos.out.base;
	}
	d += (size_t)y0 * phos.out.pitch;

	for (y = y0; y < y1; y++) {
		memcpy_toio(d, s, line);
		d += phos.out.pitch;
		s += src_pitch;
	}
}

/*
 * In-place mode: no second framebuffer, no con2fbmap. The target keeps its
 * screen_base and every userspace path untouched; only the three draw ops
 * are swapped, and they render into a private, never-registered fb_info
 * whose screen_buffer is our shadow. fbcon calls draw ops strictly under
 * console_lock, so taking console_lock around the swap in both directions
 * fences every entry into module text; that is also why the copied ops
 * keep the target's .owner. Raw /dev/fbN writes and mmap hit the real
 * scanout directly and are simply never processed in this mode.
 */
int phos_inplace_attach(void)
{
	struct fb_info *t = phos.out.target;
	struct fb_info *s;
	u32 y;

	if (phos.out.kind != PHOS_OUT_FBDEV) {
		pr_err("inplace mode needs an fbdev output\n");
		return -EINVAL;
	}

	s = framebuffer_alloc(0, NULL);
	if (!s)
		return -ENOMEM;

	s->screen_buffer = (char *)phos.shadow;
	s->var = t->var;
	s->fix = t->fix;
	s->fix.line_length = phos.pitch;
	s->flags = FBINFO_VIRTFB;
	/* fbcon keeps palette updates flowing to the target's setcolreg */
	s->pseudo_palette = t->pseudo_palette;
	phos.draw_info = s;

	phos_inplace_ops = *t->fbops;
	phos_inplace_ops.fb_fillrect = phos_fb_fillrect;
	phos_inplace_ops.fb_copyarea = phos_fb_copyarea;
	phos_inplace_ops.fb_imageblit = phos_fb_imageblit;

	console_lock();
	phos_orig_ops = t->fbops;

	/* seed the shadow with whatever is on screen right now */
	for (y = 0; y < phos.height; y++)
		memcpy_fromio(phos.shadow + (size_t)y * phos.pitch,
			      t->screen_base + (size_t)y * phos.out.pitch,
			      phos.width * PHOS_BYPP);

	t->fbops = &phos_inplace_ops;
	console_unlock();

	WRITE_ONCE(phos.live, true);
	pr_info("inplace on %s\n", phos.out.desc);
	return 0;
}

void phos_inplace_detach(void)
{
	struct fb_info *t = phos.out.target;
	u32 y;

	console_lock();
	t->fbops = phos_orig_ops;

	/* nobody repaints for us in this mode; put the console back */
	for (y = 0; y < phos.height; y++)
		memcpy_toio(t->screen_base + (size_t)y * phos.out.pitch,
			    phos.shadow + (size_t)y * phos.pitch,
			    phos.width * PHOS_BYPP);
	console_unlock();

	framebuffer_release(phos.draw_info);
	phos.draw_info = NULL;
}
