#include "phosphene.h"
#include <stdio.h>
#include <stdlib.h>

struct phos_state phos;
static u32 *capture;

void phos_damage(u32 a, u32 b){(void)a;(void)b;}
void phos_kick(void){}

/* real render path calls this to reach the "scanout"; capture it */
void phos_output_copy_rows(const void *src, u32 src_pitch, u32 y0, u32 y1)
{
	const u8 *s = src;
	for (u32 y = y0; y < y1; y++) {
		memcpy(capture + (size_t)y * phos.width,
		       s + (size_t)(y - y0) * src_pitch, phos.width * 4);
	}
}

/* a blocky "console": dark bg, bright text-ish glyph rectangles, a few
 * saturated color bars so aberration/tint/bloom have something to bite */
static void paint_console(void)
{
	u32 *fb = (u32 *)phos.shadow;
	u32 w = phos.width, h = phos.height;
	for (u32 y = 0; y < h; y++)
		for (u32 x = 0; x < w; x++)
			fb[y * w + x] = 0x000000;

	/* rows of "text": 8x16 cell grid, random-ish lit cells in green */
	unsigned seed = 12345;
	for (u32 cy = 1; cy < h / 16 - 1; cy++) {
		for (u32 cx = 1; cx < w / 8 - 1; cx++) {
			seed = seed * 1103515245 + 12345;
			if ((seed >> 16 & 7) < 3) continue; /* gaps -> words */
			u32 col = 0xc8ffc8; /* near-white green console */
			for (u32 iy = 2; iy < 13; iy++)
				for (u32 ix = 1; ix < 6; ix++) {
					/* crude glyph: skip some pixels */
					if (((ix + iy + (seed >> 8)) & 3) == 0)
						continue;
					fb[(cy*16+iy)*w + cx*8+ix] = col;
				}
		}
	}
	/* three bright color bars near the top for bloom/aberration */
	for (u32 y = 8; y < 40; y++) {
		for (u32 x = 0; x < w; x++) {
			u32 c = 0;
			if (x < w/3) c = 0xff2020;
			else if (x < 2*w/3) c = 0x20ff20;
			else c = 0x4040ff;
			fb[y*w+x] = c;
		}
	}
}

static void write_png(const char *path)
{
	char cmd[512];
	char tmp[512]; snprintf(tmp,sizeof(tmp),"%s.bgra",path);
	FILE *raw = fopen(tmp, "wb");
	/* capture is 0xRRGGBB in u32; emit as BGRA bytes for imagemagick */
	for (u32 i = 0; i < phos.width * phos.height; i++) {
		u32 c = capture[i];
		u8 px[4] = { c & 0xff, c >> 8 & 0xff, c >> 16 & 0xff, 0xff };
		fwrite(px, 1, 4, raw);
	}
	fclose(raw);
	snprintf(cmd, sizeof(cmd),
		 "magick -size %ux%u -depth 8 bgra:/tmp/cap.bgra -alpha off %s",
		 phos.width, phos.height, path);
	if (system(cmd)) fprintf(stderr, "convert failed\n");
}

static void alloc_all(u32 w, u32 h)
{
	phos.width = w; phos.height = h; phos.pitch = w * 4;
	phos.shadow = calloc((size_t)w * h, 4);
	phos.compose = calloc((size_t)w * h, 4);
	phos.bw = (w >> PHOS_BLOOM_SHIFT) > 1 ? w >> PHOS_BLOOM_SHIFT : 1;
	phos.bh = (h >> PHOS_BLOOM_SHIFT) > 1 ? h >> PHOS_BLOOM_SHIFT : 1;
	phos.bloom = calloc((size_t)phos.bw * phos.bh, 2);
	phos.bloom_tmp = calloc((size_t)phos.bw * phos.bh, 2);
	phos.bloom_row = calloc(phos.bw, 2);
	phos.line = calloc(w, 4);
	capture = calloc((size_t)w * h, 4);
}

int main(int argc, char **argv)
{
	const char *preset = argc > 1 ? argv[1] : "trinitron";
	const char *out = argc > 2 ? argv[2] : "out.png";
	int frames = argc > 3 ? atoi(argv[3]) : 1;

	alloc_all(1280, 800);
	paint_console();

	if (!strcmp(preset, "bypass")) {
		phos.enabled = 0;
		phos_output_copy_rows(phos.shadow, phos.pitch, 0, phos.height);
		write_png(out);
		printf("bypass: verbatim copy, %ux%u\n", phos.width, phos.height);
		return 0;
	}

	if (phos_apply_preset(preset)) {
		fprintf(stderr, "unknown preset %s\n", preset);
		return 1;
	}
	phos.enabled = 1; phos.live = true; phos.was_effects = true;

	/* run N frames so persistence/decay actually accumulate */
	for (int f = 0; f < frames; f++) {
		if (f) phos.frames_since_damage++;
		phos_render(0, phos.height);
	}
	write_png(out);

	/* quick sanity: count non-black + black-corner check for the warp */
	u32 lit = 0, corner_black = 0;
	for (u32 i = 0; i < phos.width * phos.height; i++)
		if (capture[i] & 0xffffff) lit++;
	if (!(capture[0] & 0xffffff)) corner_black = 1;
	printf("%s: %u lit px, top-left corner %s (warp rounds it off), %d frame(s)\n",
	       preset, lit, corner_black ? "black" : "LIT", frames);
	return 0;
}
