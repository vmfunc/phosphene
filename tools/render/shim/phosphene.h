#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

#define PHOS_MAX_WIDTH 4096
#define PHOS_MAX_HEIGHT 2400
#define PHOS_BYPP 4
#define PHOS_Q15 32768
#define PHOS_WARP_FRAC 4
#define BIT(n) (1u<<(n))
#define PHOS_WARP_STEP BIT(PHOS_WARP_FRAC)
#define PHOS_WARP_OOB 0xffffffffU
#define PHOS_DMG_MARGIN 4
#define PHOS_MASK_KEEP 160
#define PHOS_PRESET_LEN 16
#define PHOS_DECAY_CAP 2048
#define PHOS_BLOOM_SHIFT 2
#define PHOS_BLOOM_THRESH 160
#define U16_MAX 0xffff
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))

#define __min(a,b) ((a)<(b)?(a):(b))
#define __max(a,b) ((a)>(b)?(a):(b))
#define min(a,b) __min(a,b)
#define max(a,b) __max(a,b)
#define min_t(t,a,b) __min((t)(a),(t)(b))
#define max_t(t,a,b) __max((t)(a),(t)(b))
#define clamp(v,lo,hi) __max((lo),__min((v),(hi)))
#define clamp_t(t,v,lo,hi) __max((t)(lo),__min((t)(v),(t)(hi)))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x,v) ((x)=(v))
#define pr_warn(...) ((void)0)
#define ENOMEM 12
#define EINVAL 22

struct phos_params { int scanline,mask,persistence,curvature,aberration,vignette,bloom,flicker; s16 matrix[9]; };
struct phos_lut { u32 width,height; u32 *warp; u8 *vignette; u16 *span; };
struct phos_preset { const char *name; struct phos_params params; };
struct phos_state {
    u32 width,height,pitch;
    u8 *shadow;
    struct phos_params cfg;
    struct phos_lut *lut;
    bool matrix_identity;
    char preset[PHOS_PRESET_LEN];
    u32 *compose;
    u16 *bloom,*bloom_tmp,*bloom_row; u32 *line; u32 bw,bh;
    u32 frames_since_damage,decay_frames;
    bool was_effects,live;
    int enabled;
    int enable_timeout;
    int lock;
};
extern struct phos_state phos;
static inline void mutex_lock(int*x){(void)x;}
static inline void mutex_unlock(int*x){(void)x;}
static inline int atomic_read(int*x){return *x;}
struct phos_lut *phos_lut_build(const struct phos_params*,u32,u32);
void phos_lut_free(struct phos_lut*);
int phos_lut_rebuild(void);
int phos_apply_preset(const char*);
void phos_render(u32,u32);
int phos_update_decay(void);
bool phos_decay_pending(void);
void phos_damage(u32,u32);
void phos_kick(void);
void phos_output_copy_rows(const void*,u32,u32,u32);
