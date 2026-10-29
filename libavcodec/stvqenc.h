/*
 * Atari ST video (STVQ) encoder internals
 * Copyright (c) 2026 Jonas Eschenburg
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#ifndef AVCODEC_STVQENC_H
#define AVCODEC_STVQENC_H

#include <stdint.h>

/** Fixed-point scale of the unsigned tile error: round(sum_sq * SCALE). */
#define STVQ_METRIC_SCALE        65536.0f
#define STVQ_METRIC_MAX_COEFFS   64
#define STVQ_METRIC_MAX_FEAT_LEN (STVQ_METRIC_MAX_COEFFS * 3)

/**
 * Weighted YUV-DCT tile metric. Per plane, the first n zig-zag DCT
 * coefficients are kept as sqrt(w(u,v)) * C with w = 1 / (1 + alpha*(u^2+v^2));
 * U and V are also scaled by sqrt(chroma_weight). A truncated plane stores the
 * weighted energy of its discarded coefficients as one tail slot.
 * Layout: [Y x ny | U x nc | V x nc | E_y? | E_u? | E_v?].
 */
typedef struct STVQMetric {
    float    alpha, gamma, chroma_weight, chroma_scale;
    unsigned ny, nc;
    unsigned coeff_len, feat_len;
    uint8_t  zz_u[64], zz_v[64];
    float    sqrt_w[64];
    float    dct_cos[8][8];
} STVQMetric;

/** One palette segment: up to 16 pens. */
typedef struct STVQPalette {
    uint32_t rgb[16];
    uint16_t ste[16];
    int      nb_colors;
    float    yuv[16][3];   ///< metric color space (gamma, YUV)
} STVQPalette;

void ff_stvq_metric_init(STVQMetric *m, float alpha, unsigned ny, unsigned nc,
                         float chroma_weight, float gamma);
void ff_stvq_metric_palette_yuv(const STVQMetric *m, STVQPalette *pal);

void ff_stvq_metric_feat_pens(const STVQMetric *m, const STVQPalette *pal,
                              const uint8_t pens[64], float *feat);
void ff_stvq_metric_feat_tile(const STVQMetric *m, const STVQPalette *pal,
                              const uint8_t tile[32], float *feat);
/** FNV-1a of the 64 pens; equal hashes are treated as identical tiles. */
uint32_t ff_stvq_metric_hash_pens(const uint8_t pens[64]);
uint32_t ff_stvq_metric_hash_tile(const uint8_t tile[32]);

/** Scaled SSE of kept coeffs plus E_a + E_b per tail, stopping once >= max_d. */
unsigned ff_stvq_metric_dist_lim(const STVQMetric *m, const float *a,
                                 const float *b, unsigned max_d);
unsigned ff_stvq_metric_dist_hash_lim(const STVQMetric *m,
                                      const float *a, uint32_t ha,
                                      const float *b, uint32_t hb, unsigned max_d);
unsigned ff_stvq_metric_tile_error(const STVQMetric *m, const STVQPalette *pal,
                                   const uint8_t a[32], const uint8_t b[32]);

typedef struct STVQCodebook {
    unsigned  entries;
    unsigned  feat_stride;
    uint8_t  *tiles;       ///< entries * 32
    uint8_t  *pens;        ///< entries * 64 unpacked pens
    float    *feats;       ///< entries * feat_stride, under the current palette
    uint32_t *color_hash;  ///< 0 = vacant slot
    uint32_t *use_count;
    uint32_t *last_used;
    /**
     * A slot is a stale prime iff tile_epoch < pal_epoch. Tiles pre-buffered
     * for the far side of a palette cut are stamped pal_epoch + 1.
     */
    uint32_t  pal_epoch;
    uint32_t *tile_epoch;
} STVQCodebook;

typedef struct STVQReplace {
    uint16_t index;
    uint8_t  tile[32];
} STVQReplace;

int  ff_stvq_codebook_alloc(STVQCodebook *cb, unsigned entries, unsigned feat_len);
void ff_stvq_codebook_free(STVQCodebook *cb);
void ff_stvq_codebook_recompute_feats(STVQCodebook *cb, const STVQMetric *m,
                                      const STVQPalette *pal);
void ff_stvq_codebook_on_palette_change(STVQCodebook *cb);
/** Nearest current-epoch entry to a tile. */
unsigned ff_stvq_codebook_nearest(const STVQCodebook *cb, const STVQMetric *m,
                                  const STVQPalette *pal, const uint8_t tile[32],
                                  unsigned *out_dist);

/**
 * Choose up to max_replaces STCR installs for window frame 0, scoring the
 * whole window [0, lookahead] (capped at one palette cut). Candidates come
 * from every frame in the window; past a cut they are stamped pal_epoch + 1.
 * Fills out_nearest/out_dist for each tile of frame 0 after the installs.
 *
 * @param frame_seg segment id per window frame; a change is a palette cut
 * @param frame_pal palette per window frame
 * @return number of replaces written to out, or a negative AVERROR
 */
int ff_stvq_codebook_select(STVQCodebook *cb, const STVQMetric *m,
                            const uint8_t *const *frame_tiles,
                            const int *frame_seg,
                            const STVQPalette *const *frame_pal,
                            unsigned nframes, unsigned now, unsigned tiles_n,
                            unsigned max_replaces, unsigned random_pct,
                            unsigned lookahead, const uint8_t *recon_n2,
                            const uint8_t *recon_n1, int shortlist_all,
                            STVQReplace *out, unsigned *out_nearest,
                            unsigned *out_dist);

#endif /* AVCODEC_STVQENC_H */
