// SPDX-License-Identifier: GPL-2.0
/*
 * The per-frame pipeline. Integer-only by design: this runs off a worker
 * at up to PHOS_MAX_HZ and must never touch FP state. Coordinates come
 * precooked from the LUT; what's left is gathers, multiplies and shifts.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/string.h>

#include "phosphene.h"

struct phos_fx {
	const u32 *src;
	u32 sstride;		/* shadow stride in pixels, not bytes */
	u32 *compose;
	const struct phos_lut *lut;
	u32 w;
	u32 h;
	u32 cx;			/* optical center, Q12.4 */
	u32 cy;
	u32 ab_r;		/* Q15 radial scale of the R/B taps */
	u32 ab_b;
	int ab;
	int vig;
	int mask;
	bool ident;
	const s16 *m;
	u32 decay;		/* Q8 phosphor retention, 0 = off */
	u32 bloom;
	u32 tint[3];		/* Q8 glow color from the matrix row sums */
	u32 rowgain[2];
	u8 maskgain[2][3][3];	/* [row band][column phase][channel] */
};

static u32 phos_prng = 0x50484f53;

static u32 phos_noise(void)
{
	u32 x = phos_prng;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	phos_prng = x;
	return x;
}

static u32 phos_sample(const u32 *src, u32 sx, u32 sy, u32 stride, u32 w,
		       u32 h)
{
	u32 x0 = sx >> PHOS_WARP_FRAC;
	u32 y0 = sy >> PHOS_WARP_FRAC;
	u32 fx = sx & (PHOS_WARP_STEP - 1);
	u32 fy = sy & (PHOS_WARP_STEP - 1);
	u32 x1 = min(x0 + 1, w - 1);
	u32 y1 = min(y0 + 1, h - 1);
	const u32 *r0 = src + (size_t)y0 * stride;
	const u32 *r1 = src + (size_t)y1 * stride;
	u32 c00 = r0[x0], c01 = r0[x1], c10 = r1[x0], c11 = r1[x1];
	u32 w00 = (PHOS_WARP_STEP - fx) * (PHOS_WARP_STEP - fy);
	u32 w01 = fx * (PHOS_WARP_STEP - fy);
	u32 w10 = (PHOS_WARP_STEP - fx) * fy;
	u32 w11 = fx * fy;
	u64 rb;
	u32 g;

	/* r and b lanes ride in one 64-bit accumulator, weights sum to 256 */
	rb = (u64)(c00 & 0xff00ff) * w00 + (u64)(c01 & 0xff00ff) * w01 +
	     (u64)(c10 & 0xff00ff) * w10 + (u64)(c11 & 0xff00ff) * w11;
	g = (c00 & 0xff00) * w00 + (c01 & 0xff00) * w01 +
	    (c10 & 0xff00) * w10 + (c11 & 0xff00) * w11;

	return ((u32)(rb >> 8) & 0xff00ff) | ((g >> 8) & 0xff00);
}

static u32 phos_ab_coord(u32 s, u32 c, u32 scale, u32 lim)
{
	s32 d = (s32)s - (s32)c;
	s32 v = (s32)c + (s32)(((s64)d * scale) >> 15);

	return (u32)clamp_t(s32, v, 0, (s32)lim);
}

static void phos_render_row(const struct phos_fx *fx, u32 y)
{
	const u32 *lrow = fx->lut->warp + (size_t)y * fx->w;
	const u8 *vrow = fx->lut->vignette + (size_t)y * fx->w;
	u32 *out = fx->compose + (size_t)y * fx->w;
	const u8 (*mg)[3] = fx->maskgain[(y >> 1) & 1];
	u32 xlim = (fx->w - 1) << PHOS_WARP_FRAC;
	u32 ylim = (fx->h - 1) << PHOS_WARP_FRAC;
	u32 rg = fx->rowgain[y & 1];
	u32 x;

	for (x = 0; x < fx->w; x++) {
		u32 e = lrow[x];
		u32 r, g, b, c, gain;

		if (e == PHOS_WARP_OOB) {
			out[x] = 0;
			continue;
		}

		c = phos_sample(fx->src, e & 0xffff, e >> 16, fx->sstride,
				fx->w, fx->h);
		r = c >> 16 & 0xff;
		g = c >> 8 & 0xff;
		b = c & 0xff;

		if (fx->ab) {
			u32 sx = e & 0xffff, sy = e >> 16;

			r = phos_sample(fx->src,
					phos_ab_coord(sx, fx->cx, fx->ab_r, xlim),
					phos_ab_coord(sy, fx->cy, fx->ab_r, ylim),
					fx->sstride, fx->w, fx->h) >> 16 & 0xff;
			b = phos_sample(fx->src,
					phos_ab_coord(sx, fx->cx, fx->ab_b, xlim),
					phos_ab_coord(sy, fx->cy, fx->ab_b, ylim),
					fx->sstride, fx->w, fx->h) & 0xff;
		}

		if (!fx->ident) {
			s32 sr = (s32)r, sg = (s32)g, sb = (s32)b;
			s32 nr = (sr * fx->m[0] + sg * fx->m[1] + sb * fx->m[2]) >> 10;
			s32 ng = (sr * fx->m[3] + sg * fx->m[4] + sb * fx->m[5]) >> 10;
			s32 nb = (sr * fx->m[6] + sg * fx->m[7] + sb * fx->m[8]) >> 10;

			r = (u32)clamp_t(s32, nr, 0, 255);
			g = (u32)clamp_t(s32, ng, 0, 255);
			b = (u32)clamp_t(s32, nb, 0, 255);
		}

		gain = rg * (256 - (u32)(fx->vig * vrow[x] >> 8)) >> 8;
		if (fx->mask) {
			const u8 *p = mg[x % 3];

			r = r * gain * p[0] >> 16;
			g = g * gain * p[1] >> 16;
			b = b * gain * p[2] >> 16;
		} else {
			r = r * gain >> 8;
			g = g * gain >> 8;
			b = b * gain >> 8;
		}

		if (fx->decay) {
			u32 prev = out[x];

			r = max(r, (prev >> 16 & 0xff) * fx->decay >> 8);
			g = max(g, (prev >> 8 & 0xff) * fx->decay >> 8);
			b = max(b, (prev & 0xff) * fx->decay >> 8);
		}

		out[x] = r << 16 | g << 8 | b;
	}
}

static void phos_fx_setup(struct phos_fx *fx)
{
	const struct phos_params *p = &phos.cfg;
	int rp, cp;

	fx->src = (const u32 *)phos.shadow;
	fx->sstride = phos.pitch / PHOS_BYPP;
	fx->compose = phos.compose;
	fx->lut = phos.lut;
	fx->w = phos.width;
	fx->h = phos.height;
	fx->cx = (phos.width - 1) << (PHOS_WARP_FRAC - 1);
	fx->cy = (phos.height - 1) << (PHOS_WARP_FRAC - 1);
	fx->ab = p->aberration;
	fx->ab_r = PHOS_Q15 - (u32)p->aberration * 16;
	fx->ab_b = PHOS_Q15 + (u32)p->aberration * 16;
	fx->vig = p->vignette;
	fx->mask = p->mask;
	fx->ident = phos.matrix_identity;
	fx->m = p->matrix;
	fx->decay = (u32)p->persistence;
	fx->bloom = (u32)p->bloom;
	for (rp = 0; rp < 3; rp++)
		fx->tint[rp] = (u32)clamp((p->matrix[rp * 3] +
					   p->matrix[rp * 3 + 1] +
					   p->matrix[rp * 3 + 2]) >> 2,
					  0, 256);

	/*
	 * Flicker rides on frames that render anyway; it never keeps the
	 * pipeline awake on an idle console by itself.
	 */
	fx->rowgain[0] = 256;
	fx->rowgain[1] = 256 - (u32)clamp(p->scanline, 0, 256);
	if (p->flicker) {
		u32 fl = 256 - phos_noise() % ((u32)p->flicker + 1);

		fx->rowgain[0] = fx->rowgain[0] * fl >> 8;
		fx->rowgain[1] = fx->rowgain[1] * fl >> 8;
	}

	for (rp = 0; rp < 2; rp++) {
		for (cp = 0; cp < 3; cp++) {
			/* slot mask shifts the triad phase every 2 rows */
			int ph = (p->mask == 2) ? (cp + rp) % 3 : cp;
			int ch;

			for (ch = 0; ch < 3; ch++)
				fx->maskgain[rp][cp][ch] =
					(ph == ch) ? 255 : PHOS_MASK_KEEP;
		}
	}
}

/*
 * A dirty input band lands in a different, larger output band once the
 * warp has bent it, so map it through the per-row source spans recorded
 * at LUT build time.
 */
static void phos_out_span(const struct phos_lut *lut, u32 in_y0, u32 in_y1,
			  u32 *oy0, u32 *oy1)
{
	u32 margin = PHOS_DMG_MARGIN +
		     ((u32)phos.cfg.aberration * phos.height >> 12);
	u32 a = in_y0 > margin ? in_y0 - margin : 0;
	u32 b = min(phos.height, in_y1 + margin);
	u32 lo = phos.height;
	u32 hi = 0;
	u32 y;

	for (y = 0; y < lut->height; y++) {
		u16 smin = lut->span[y * 2];
		u16 smax = lut->span[y * 2 + 1];

		if (smin > smax)
			continue;
		if (smax >= a && smin < b) {
			lo = min(lo, y);
			hi = y + 1;
		}
	}

	*oy0 = lo;
	*oy1 = hi;
}

static void phos_bloom_blur(u16 *dst, const u16 *src, u32 w, u32 h,
			    bool vertical)
{
	u32 stride = vertical ? w : 1;
	u32 major = vertical ? w : h;
	u32 minor = vertical ? h : w;
	u32 i, j;

	for (i = 0; i < major; i++) {
		const u16 *s = src + (vertical ? i : i * w);
		u16 *d = dst + (vertical ? i : i * w);

		for (j = 0; j < minor; j++) {
			u32 sum = 0;
			int t;

			for (t = -2; t <= 2; t++) {
				u32 k = (u32)clamp((int)j + t, 0,
						   (int)minor - 1);

				sum += s[k * stride];
			}
			/* sum / 5 */
			d[j * stride] = (u16)(sum * 6554 >> 15);
		}
	}
}

static void phos_bloom_pass(const struct phos_fx *fx)
{
	u32 bw = phos.bw;
	u32 bh = phos.bh;
	u32 bx, by;

	for (by = 0; by < bh; by++) {
		u32 sy = min(by * 4 + 2, fx->h - 1);
		const u32 *row = fx->compose + (size_t)sy * fx->w;

		for (bx = 0; bx < bw; bx++) {
			u32 c = row[min(bx * 4 + 2, fx->w - 1)];
			u32 luma = ((c >> 16 & 0xff) * 2 +
				    (c >> 8 & 0xff) * 5 + (c & 0xff)) >> 3;

			phos.bloom[by * bw + bx] = (u16)
				(luma > PHOS_BLOOM_THRESH ?
				 (luma - PHOS_BLOOM_THRESH) * fx->bloom >> 8 :
				 0);
		}
	}

	phos_bloom_blur(phos.bloom_tmp, phos.bloom, bw, bh, false);
	phos_bloom_blur(phos.bloom, phos.bloom_tmp, bw, bh, true);
}

static void phos_bloom_blit_row(const struct phos_fx *fx, u32 y)
{
	u32 bw = phos.bw;
	u32 by = min(y >> PHOS_BLOOM_SHIFT, phos.bh - 1);
	u32 by1 = min(by + 1, phos.bh - 1);
	u32 fy = y & 3;
	const u32 *crow = fx->compose + (size_t)y * fx->w;
	u32 x;

	for (x = 0; x < bw; x++)
		phos.bloom_row[x] = (u16)((phos.bloom[by * bw + x] * (4 - fy) +
					   phos.bloom[by1 * bw + x] * fy) >> 2);

	for (x = 0; x < fx->w; x++) {
		u32 bx = min(x >> PHOS_BLOOM_SHIFT, bw - 1);
		u32 bx1 = min(bx + 1, bw - 1);
		u32 fxr = x & 3;
		u32 v = (phos.bloom_row[bx] * (4 - fxr) +
			 phos.bloom_row[bx1] * fxr) >> 2;
		u32 c = crow[x];

		phos.line[x] = min(255U, (c >> 16 & 0xff) +
					 (v * fx->tint[0] >> 8)) << 16 |
			       min(255U, (c >> 8 & 0xff) +
					 (v * fx->tint[1] >> 8)) << 8 |
			       min(255U, (c & 0xff) + (v * fx->tint[2] >> 8));
	}

	phos_output_copy_rows(phos.line, phos.pitch, y, y + 1);
}

int phos_update_decay(void)
{
	u32 v = 255U << 8;
	u32 n = 0;
	int p;

	mutex_lock(&phos.lock);
	p = phos.cfg.persistence;
	if (p) {
		while (v >= 256 && n < PHOS_DECAY_CAP) {
			v = v * (u32)p >> 8;
			n++;
		}
	}
	phos.decay_frames = n;
	mutex_unlock(&phos.lock);
	return 0;
}

bool phos_decay_pending(void)
{
	return phos.cfg.persistence &&
	       phos.frames_since_damage <= phos.decay_frames;
}

void phos_render(u32 in_y0, u32 in_y1)
{
	struct phos_fx fx;
	u32 y0, y1, y;

	if (!phos.lut) {
		if (in_y0 < in_y1)
			phos_output_copy_rows(phos.shadow +
					      (size_t)in_y0 * phos.pitch,
					      phos.pitch, in_y0, in_y1);
		return;
	}

	/*
	 * While phosphor is still glowing anywhere we recompose the whole
	 * frame: trails live outside the dirty band by definition. Bloom
	 * spills across the band too, so it forces the same.
	 * TODO: track the lit rows instead of going full-frame.
	 */
	if (phos_decay_pending() || phos.cfg.bloom ||
	    (in_y0 == 0 && in_y1 >= phos.height)) {
		y0 = 0;
		y1 = phos.height;
	} else {
		if (in_y0 >= in_y1)
			return;
		phos_out_span(phos.lut, in_y0, in_y1, &y0, &y1);
		if (y0 >= y1)
			return;
	}

	phos_fx_setup(&fx);
	for (y = y0; y < y1; y++)
		phos_render_row(&fx, y);

	if (fx.bloom) {
		phos_bloom_pass(&fx);
		for (y = y0; y < y1; y++)
			phos_bloom_blit_row(&fx, y);
	} else {
		phos_output_copy_rows(phos.compose + (size_t)y0 * phos.width,
				      phos.width * PHOS_BYPP, y0, y1);
	}
}
