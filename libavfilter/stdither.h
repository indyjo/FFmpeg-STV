/*
 * Atari STe palette optimization and Bayer pattern dithering, shared core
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

#ifndef AVFILTER_STDITHER_H
#define AVFILTER_STDITHER_H

#include <stdint.h>

#define STD_NB_PENS     16
#define STD_MIX_PENS    4   ///< maximum number of distinct pens in one weight row
#define STD_WEIGHT_SUM  16  ///< weight rows sum to this; one unit per 4x4 Bayer rank

#define STD_DEFAULT_GAMMA   1.6f
#define STD_DEFAULT_Y_SCALE 2.0f
#define STD_DEFAULT_LAMBDA  0.6f
#define STD_DEFAULT_NEAREST 8

enum STDPattern {
    STD_PATTERN_2X2,    ///< weights in multiples of 4, 2x2 Bayer
    STD_PATTERN_4X4,    ///< weights in multiples of 1, 4x4 Bayer
};

/**
 * palette-opt metric: each gun in 0..1 raised to gamma, then YUV with Y
 * multiplied by y_scale. Mixing and distances both use this space.
 */
typedef struct STDMetric {
    float gamma, y_scale;
    float lut8[256];    ///< (v / 255)^gamma
    float lut4[16];     ///< (q / 15)^gamma, STe gun levels
} STDMetric;

void ff_stdither_metric_init(STDMetric *m, float gamma, float y_scale);
void ff_stdither_metric_rgb8(const STDMetric *m, int r, int g, int b, float out[3]);
/** R'G'B' in 0..255 as floats (histogram centroids). */
void ff_stdither_metric_rgbf(const STDMetric *m, const float rgb[3], float out[3]);
/** STe color word 0xRGB with 4-bit linear gun levels. */
void ff_stdither_metric_ste(const STDMetric *m, unsigned ste, float out[3]);
/** Inverse transform to R'G'B' in 0..1, clipped. */
void ff_stdither_metric_to_rgb(const STDMetric *m, const float in[3], float rgb[3]);
/** STe color word nearest to R'G'B' in 0..1. */
unsigned ff_stdither_rgb_to_ste(const float rgb[3]);
uint32_t ff_stdither_ste_to_rgb32(unsigned ste);

/**
 * Default cell size: the average STe luma step divided by the number of
 * sub-steps the pattern can show between two neighboring pens.
 */
float ff_stdither_default_cell(float y_scale, enum STDPattern pattern);
uint32_t ff_stdither_cell_key(const float metric[3], float cell);
void ff_stdither_cell_ijk(uint32_t key, int *i, int *j, int *k);
uint32_t ff_stdither_cell_from_ijk(int i, int j, int k);
void ff_stdither_cell_center(uint32_t key, float cell, float metric[3]);

/** Open addressing map from cell keys to indices. */
typedef struct STDCellMap {
    uint32_t *keys;     ///< key + 1, 0 marks an empty slot
    int      *vals;
    unsigned  mask;
    int       count;
} STDCellMap;

int  ff_stdither_map_init(STDCellMap *map, int expected);
void ff_stdither_map_free(STDCellMap *map);
int  ff_stdither_map_find(const STDCellMap *map, uint32_t key);
int  ff_stdither_map_insert(STDCellMap *map, uint32_t key, int val);

/**
 * Bayer rank of a pixel in units of 1/16: 2x2 uses 0, 8, 12, 4 as in
 * palette-opt, 4x4 the standard ordered dither matrix. The phase uses
 * absolute coordinates so the pattern lines up with 8x8 tiles.
 */
int ff_stdither_rank(enum STDPattern pattern, int x, int y);

typedef struct STDSolver {
    enum STDPattern pattern;
    float lambda;
    int   nearest;          ///< pens considered per color, 4..16
    float pen[STD_NB_PENS][3];
} STDSolver;

/**
 * Find the weight row minimizing (1-lambda)*e1 + lambda*e2 for target t.
 * 2x2 searches all mixes of at most 4 of the nearest pens; 4x4 refines the
 * 2x2 optimum with weight transfers between the nearest pens.
 *
 * @param w  receives STD_NB_PENS weights summing to STD_WEIGHT_SUM
 * @return the blended cost
 */
float ff_stdither_solve(const STDSolver *s, const float t[3], uint8_t w[STD_NB_PENS],
                        float *e1, float *e2);
/** Expand a weight row into the pen for each of the 16 ranks, in pen order. */
void ff_stdither_weights_to_ranks(const uint8_t w[STD_NB_PENS], uint8_t ranks[STD_WEIGHT_SUM]);
void ff_stdither_ranks_to_weights(const uint8_t ranks[STD_WEIGHT_SUM], uint8_t w[STD_NB_PENS]);

typedef struct STDHistCell {
    uint32_t key;
    float    rgb[3];    ///< R'G'B' centroid, 0..255
    uint64_t count;
} STDHistCell;

typedef struct STDHist {
    float   gamma, y_scale, cell;
    enum STDPattern pattern;
    int64_t frames, pixels;
    STDHistCell *cells;
    int     nb_cells;
} STDHist;

int  ff_stdither_hist_write(const char *path, const STDHist *h, void *log_ctx);
int  ff_stdither_hist_read(const char *path, STDHist *h, void *log_ctx);
void ff_stdither_hist_free(STDHist *h);

typedef struct STDTarget {
    float   rgb[3];     ///< R'G'B' centroid, 0..255
    double  alpha;
    uint8_t w[STD_NB_PENS];
} STDTarget;

typedef struct STDSolution {
    float   gamma, y_scale, cell;
    enum STDPattern pattern;
    float   lambda;
    int     nearest;
    int     targets_param;      ///< requested K, 0 = all cells
    float   target_weight_exp;
    uint32_t seed;
    int     iterations;
    double  cost, e1, e2;
    uint16_t pens[STD_NB_PENS];
    STDTarget *targets;
    int     nb_targets;
    uint32_t *cell_keys;
    uint8_t (*cell_ranks)[STD_WEIGHT_SUM];
    int     nb_cells;
} STDSolution;

int  ff_stdither_solution_write(const char *path, const STDSolution *s, void *log_ctx);
int  ff_stdither_solution_read(const char *path, STDSolution *s, void *log_ctx);
void ff_stdither_solution_free(STDSolution *s);

const char *ff_stdither_pattern_name(enum STDPattern pattern);
int ff_stdither_pattern_parse(const char *name);

#endif /* AVFILTER_STDITHER_H */
