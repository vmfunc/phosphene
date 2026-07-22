// SPDX-License-Identifier: GPL-2.0
/*
 * LUT precompute. Anything that smells of geometry happens here, in plain
 * integer math, at preset or knob switch time. The per-frame path in
 * effects.c only gathers and multiplies.
 *
 * Coordinates are Q15 normalized to [-1, 1] across each axis. The warp is
 * the classic radial one: src = dst * (1 + k * r^2). Positive k samples
 * past the edges at the corners, which is what pulls the image into a
 * bulge and rounds the corners off black.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "phosphene.h"

static const s16 phos_identity[9] = { 1024, 0, 0, 0, 1024, 0, 0, 0, 1024 };

static const struct phos_preset phos_presets[] = {
	{
		.name = "off",
		.params = {
			.matrix = { 1024, 0, 0, 0, 1024, 0, 0, 0, 1024 },
		},
	}, {
		.name = "trinitron",
		.params = {
			.scanline = 96,
			.mask = 1,
			.persistence = 64,
			.curvature = 14,
			.aberration = 6,
			.vignette = 72,
			.flicker = 3,
			.matrix = { 1024, 0, 0, 0, 1024, 0, 0, 0, 1024 },
		},
	}, {
		.name = "vt220",
		.params = {
			.scanline = 168,
			.persistence = 200,
			.curvature = 26,
			.vignette = 110,
			.flicker = 5,
			/* P1 phosphor: everything through luma, mostly green */
			.matrix = { 46, 90, 18, 306, 601, 117, 61, 120, 23 },
		},
	}, {
		.name = "navi",
		.params = {
			.scanline = 120,
			.persistence = 120,
			.curvature = 20,
			.aberration = 10,
			.vignette = 96,
			.bloom = 96,
			.flicker = 10,
			/* amber phosphor via luma */
			.matrix = { 307, 602, 115, 190, 373, 71, 15, 30, 6 },
		},
	},
};

static void phos_lut_fill(struct phos_lut *lut, const struct phos_params *p)
{
	s32 k = p->curvature << 6;	/* Q15, |k| <= 0.25 */
	u32 w = lut->width;
	u32 h = lut->height;
	u32 x, y;

	for (y = 0; y < h; y++) {
		s32 ny = (s32)((2 * (s64)y - (h - 1)) * PHOS_Q15 / (h - 1));
		u16 smin = U16_MAX;
		u16 smax = 0;

		for (x = 0; x < w; x++) {
			s32 nx = (s32)((2 * (s64)x - (w - 1)) * PHOS_Q15 /
				       (w - 1));
			u32 r2 = ((u32)(nx * nx) + (u32)(ny * ny)) >> 15;
			s32 scale = PHOS_Q15 + (s32)(((s64)k * (s32)r2) >> 15);
			s64 sx = ((s64)nx * scale) >> 15;
			s64 sy = ((s64)ny * scale) >> 15;
			u32 i = y * w + x;

			lut->vignette[i] = (u8)min(255U, (r2 * 255) >> 16);

			/* [-1,1] Q15 back to Q12.4 sample coords */
			sx = ((sx + PHOS_Q15) * (w - 1)) >>
			     (16 - PHOS_WARP_FRAC);
			sy = ((sy + PHOS_Q15) * (h - 1)) >>
			     (16 - PHOS_WARP_FRAC);

			if (sx < 0 || sy < 0 ||
			    sx > (s64)(w - 1) << PHOS_WARP_FRAC ||
			    sy > (s64)(h - 1) << PHOS_WARP_FRAC) {
				lut->warp[i] = PHOS_WARP_OOB;
				continue;
			}

			lut->warp[i] = (u32)sy << 16 | (u32)sx;
			smin = min(smin, (u16)(sy >> PHOS_WARP_FRAC));
			smax = max(smax, (u16)(sy >> PHOS_WARP_FRAC));
		}

		lut->span[y * 2] = smin;
		lut->span[y * 2 + 1] = smax;
	}
}

struct phos_lut *phos_lut_build(const struct phos_params *p, u32 w, u32 h)
{
	struct phos_lut *lut;

	lut = kzalloc(sizeof(*lut), GFP_KERNEL);
	if (!lut)
		return NULL;

	lut->width = w;
	lut->height = h;
	lut->warp = kvmalloc_array((size_t)w * h, sizeof(u32), GFP_KERNEL);
	lut->vignette = kvmalloc((size_t)w * h, GFP_KERNEL);
	lut->span = kvmalloc_array(h, 2 * sizeof(u16), GFP_KERNEL);
	if (!lut->warp || !lut->vignette || !lut->span) {
		phos_lut_free(lut);
		return NULL;
	}

	phos_lut_fill(lut, p);
	return lut;
}

void phos_lut_free(struct phos_lut *lut)
{
	if (!lut)
		return;
	kvfree(lut->warp);
	kvfree(lut->vignette);
	kvfree(lut->span);
	kfree(lut);
}

/* build outside the lock, swap under it; the worker never waits on us */
int phos_lut_rebuild(void)
{
	struct phos_lut *nlut, *old;
	struct phos_params snap;

	mutex_lock(&phos.lock);
	snap = phos.cfg;
	mutex_unlock(&phos.lock);

	nlut = phos_lut_build(&snap, phos.width, phos.height);
	if (!nlut) {
		pr_warn("lut rebuild failed, keeping previous\n");
		return -ENOMEM;
	}

	mutex_lock(&phos.lock);
	old = phos.lut;
	phos.lut = nlut;
	mutex_unlock(&phos.lock);
	phos_lut_free(old);

	phos_damage(0, phos.height);
	phos_kick();
	return 0;
}

int phos_apply_preset(const char *name)
{
	const struct phos_preset *ps = NULL;
	int i;

	for (i = 0; i < ARRAY_SIZE(phos_presets); i++) {
		if (sysfs_streq(name, phos_presets[i].name)) {
			ps = &phos_presets[i];
			break;
		}
	}
	if (!ps)
		return -EINVAL;

	mutex_lock(&phos.lock);
	phos.cfg = ps->params;
	phos.matrix_identity = !memcmp(phos.cfg.matrix, phos_identity,
				       sizeof(phos_identity));
	strscpy(phos.preset, ps->name, sizeof(phos.preset));
	mutex_unlock(&phos.lock);

	phos_update_decay();
	return phos_lut_rebuild();
}
