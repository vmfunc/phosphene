/* SPDX-License-Identifier: GPL-2.0 */
#ifndef PHOSPHENE_H
#define PHOSPHENE_H

#include <linux/atomic.h>
#include <linux/fb.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#define PHOS_MIN_WIDTH		320
#define PHOS_MIN_HEIGHT		200
#define PHOS_MAX_WIDTH		4096
#define PHOS_MAX_HEIGHT		2400
#define PHOS_BYPP		4	/* XRGB8888 only for now */

#define PHOS_MIN_HZ		1
#define PHOS_MAX_HZ		240
#define PHOS_DEF_HZ		60

#define PHOS_MAX_TIMEOUT	600	/* dead-man ceiling, seconds */

#define PHOS_Q15		32768
#define PHOS_WARP_FRAC		4	/* Q12.4 sample coords */
#define PHOS_WARP_STEP		BIT(PHOS_WARP_FRAC)
#define PHOS_WARP_OOB		0xffffffffU
#define PHOS_DMG_MARGIN		4	/* rows, covers bilinear spill */
#define PHOS_MASK_KEEP		160	/* Q8 gain of dimmed triad channels */
#define PHOS_PRESET_LEN		16
#define PHOS_DECAY_CAP		2048	/* frames, worst case p=255 is ~1400 */
#define PHOS_BLOOM_SHIFT	2	/* glow field is 1/4 res per axis */
#define PHOS_BLOOM_THRESH	160	/* luma floor feeding the glow */

struct phos_params {
	int scanline;		/* 0..256, odd-row darkening */
	int mask;		/* 0 off, 1 aperture grille, 2 slot mask */
	int persistence;	/* 0..255, per-frame phosphor decay */
	int curvature;		/* -128..127, positive is barrel */
	int aberration;		/* 0..64, radial rgb spread */
	int vignette;		/* 0..256, edge darkening */
	int bloom;		/* 0..255, highlight glow */
	int flicker;		/* 0..64, per-frame brightness noise */
	s16 matrix[9];		/* Q10 color tint, row-major */
};

struct phos_lut {
	u32 width;
	u32 height;
	u32 *warp;		/* per px: sy Q12.4 << 16 | sx Q12.4 */
	u8 *vignette;		/* per px: 0 center .. 255 corner */
	u16 *span;		/* per row: min,max source row */
};

struct phos_preset {
	const char *name;
	struct phos_params params;
};

enum phos_out_kind {
	PHOS_OUT_NONE,
	PHOS_OUT_FBDEV,
	PHOS_OUT_PHYS,
};

struct phos_output {
	enum phos_out_kind kind;
	struct file *filp;		/* pins the target driver module */
	struct fb_info *target;
	struct device *sysfb_dev;
	void __iomem *base;		/* PHOS_OUT_PHYS mapping */
	u32 width;
	u32 height;
	u32 pitch;
	char desc[48];
};

struct phos_state {
	struct fb_info *info;	/* NULL in inplace mode */
	struct fb_info *draw_info; /* what the draw wrappers render into */
	bool inplace;
	u8 *shadow;
	u32 width;
	u32 height;
	u32 pitch;

	struct phos_output out;

	struct workqueue_struct *wq;
	struct delayed_work work;
	u64 last_frame_ns;
	int refresh_hz;

	/* serializes config changes against the frame worker */
	struct mutex lock;
	struct phos_params cfg;
	struct phos_lut *lut;
	bool matrix_identity;
	char preset[PHOS_PRESET_LEN];

	u32 *compose;		/* last composed output frame */

	/* bloom scratch, quarter resolution per axis */
	u16 *bloom;
	u16 *bloom_tmp;
	u16 *bloom_row;
	u32 *line;		/* one output row, compose + glow */
	u32 bw;
	u32 bh;

	/* worker-private phosphor decay bookkeeping */
	u32 frames_since_damage;
	u32 decay_frames;
	bool was_effects;

	/* nothing has rendered into the shadow yet; do not blit */
	bool live;

	atomic_t enabled;
	struct timer_list deadman;
	int enable_timeout;

	/* dirty output rows, half-open; y0 > y1 means clean */
	spinlock_t damage_lock;
	u32 dmg_y0;
	u32 dmg_y1;

	u64 frames;
	u64 dropped;
	u32 last_us;
	u32 avg_us;
};

extern struct phos_state phos;

void phos_damage(u32 y0, u32 y1);
void phos_kick(void);

int phos_output_attach(const char *spec);
void phos_output_detach(void);
void phos_output_copy_rows(const void *src, u32 src_pitch, u32 y0, u32 y1);
int phos_inplace_attach(void);
void phos_inplace_detach(void);

/* damage-tracking sys_* wrappers, shared with the inplace interpose */
void phos_fb_fillrect(struct fb_info *info, const struct fb_fillrect *rect);
void phos_fb_copyarea(struct fb_info *info, const struct fb_copyarea *area);
void phos_fb_imageblit(struct fb_info *info, const struct fb_image *image);

void phos_set_enabled(bool on, const char *why);
void phos_keepalive(void);
int phos_timeout_changed(void);
int phos_toggle_init(void);
void phos_toggle_exit(void);

int phos_sysfs_init(void);
void phos_sysfs_exit(void);

struct phos_lut *phos_lut_build(const struct phos_params *p, u32 w, u32 h);
void phos_lut_free(struct phos_lut *lut);
int phos_lut_rebuild(void);
int phos_apply_preset(const char *name);

/* input-row damage in, composed rows out; caller holds phos.lock */
void phos_render(u32 in_y0, u32 in_y1);
int phos_update_decay(void);
bool phos_decay_pending(void);

#endif
