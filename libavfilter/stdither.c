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

#include <errno.h>
#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavutil/common.h"
#include "libavutil/error.h"
#include "libavutil/file_open.h"
#include "libavutil/log.h"
#include "libavutil/mem.h"

#include "stdither.h"

#pragma STDC FP_CONTRACT OFF

#define U_OFFSET 0.5f
#define V_OFFSET 0.7f

void ff_stdither_metric_init(STDMetric *m, float gamma, float y_scale)
{
    m->gamma   = gamma;
    m->y_scale = y_scale;
    for (int i = 0; i < 256; i++)
        m->lut8[i] = powf(i / 255.0f, gamma);
    for (int i = 0; i < 16; i++)
        m->lut4[i] = powf(i / 15.0f, gamma);
}

static void lin_to_metric(const STDMetric *m, float r, float g, float b, float out[3])
{
    const float y = 0.299f * r + 0.587f * g + 0.114f * b;

    out[0] = m->y_scale * y;
    out[1] = 0.492f * (b - y);
    out[2] = 0.877f * (r - y);
}

void ff_stdither_metric_rgb8(const STDMetric *m, int r, int g, int b, float out[3])
{
    lin_to_metric(m, m->lut8[r], m->lut8[g], m->lut8[b], out);
}

void ff_stdither_metric_rgbf(const STDMetric *m, const float rgb[3], float out[3])
{
    lin_to_metric(m, powf(av_clipf(rgb[0] / 255.0f, 0.0f, 1.0f), m->gamma),
                     powf(av_clipf(rgb[1] / 255.0f, 0.0f, 1.0f), m->gamma),
                     powf(av_clipf(rgb[2] / 255.0f, 0.0f, 1.0f), m->gamma), out);
}

void ff_stdither_metric_ste(const STDMetric *m, unsigned ste, float out[3])
{
    lin_to_metric(m, m->lut4[ste >> 8 & 15], m->lut4[ste >> 4 & 15], m->lut4[ste & 15], out);
}

void ff_stdither_metric_to_rgb(const STDMetric *m, const float in[3], float rgb[3])
{
    const float y = in[0] / m->y_scale;
    const float b = in[1] / 0.492f + y;
    const float r = in[2] / 0.877f + y;
    const float g = (y - 0.299f * r - 0.114f * b) / 0.587f;
    const float lin[3] = { r, g, b };

    for (int c = 0; c < 3; c++)
        rgb[c] = powf(av_clipf(lin[c], 0.0f, 1.0f), 1.0f / m->gamma);
}

unsigned ff_stdither_rgb_to_ste(const float rgb[3])
{
    unsigned ste = 0;

    for (int c = 0; c < 3; c++)
        ste = ste << 4 | av_clip((int)lrintf(rgb[c] * 15.0f), 0, 15);
    return ste;
}

uint32_t ff_stdither_ste_to_rgb32(unsigned ste)
{
    return 0xFF000000u | (ste >> 8 & 15) * 17 << 16 | (ste >> 4 & 15) * 17 << 8 | (ste & 15) * 17;
}

float ff_stdither_default_cell(float y_scale, enum STDPattern pattern)
{
    return y_scale / 15.0f / (pattern == STD_PATTERN_4X4 ? 16 : 4);
}

uint32_t ff_stdither_cell_key(const float metric[3], float cell)
{
    const int i = av_clip((int)floorf(metric[0] / cell), 0, 2047);
    const int j = av_clip((int)floorf((metric[1] + U_OFFSET) / cell), 0, 2047);
    const int k = av_clip((int)floorf((metric[2] + V_OFFSET) / cell), 0, 1023);

    return ff_stdither_cell_from_ijk(i, j, k);
}

uint32_t ff_stdither_cell_from_ijk(int i, int j, int k)
{
    return (uint32_t)av_clip(i, 0, 2047) << 21 | (uint32_t)av_clip(j, 0, 2047) << 10 |
           av_clip(k, 0, 1023);
}

void ff_stdither_cell_ijk(uint32_t key, int *i, int *j, int *k)
{
    *i = key >> 21;
    *j = key >> 10 & 2047;
    *k = key & 1023;
}

void ff_stdither_cell_center(uint32_t key, float cell, float metric[3])
{
    int i, j, k;

    ff_stdither_cell_ijk(key, &i, &j, &k);
    metric[0] = (i + 0.5f) * cell;
    metric[1] = (j + 0.5f) * cell - U_OFFSET;
    metric[2] = (k + 0.5f) * cell - V_OFFSET;
}

static unsigned hash_key(uint32_t key)
{
    key ^= key >> 16;
    key *= 0x7feb352du;
    key ^= key >> 15;
    key *= 0x846ca68bu;
    return key ^ key >> 16;
}

int ff_stdither_map_init(STDCellMap *map, int expected)
{
    unsigned size = 64;

    while (size < 2u * FFMAX(expected, 1))
        size <<= 1;
    memset(map, 0, sizeof(*map));
    map->keys = av_calloc(size, sizeof(*map->keys));
    map->vals = av_malloc_array(size, sizeof(*map->vals));
    if (!map->keys || !map->vals) {
        ff_stdither_map_free(map);
        return AVERROR(ENOMEM);
    }
    map->mask = size - 1;
    return 0;
}

void ff_stdither_map_free(STDCellMap *map)
{
    av_freep(&map->keys);
    av_freep(&map->vals);
    map->count = 0;
}

int ff_stdither_map_find(const STDCellMap *map, uint32_t key)
{
    for (unsigned h = hash_key(key) & map->mask;; h = (h + 1) & map->mask) {
        if (!map->keys[h])
            return -1;
        if (map->keys[h] == key + 1)
            return map->vals[h];
    }
}

static void map_put(uint32_t *keys, int *vals, unsigned mask, uint32_t key1, int val)
{
    unsigned h = hash_key(key1 - 1) & mask;

    while (keys[h] && keys[h] != key1)
        h = (h + 1) & mask;
    keys[h] = key1;
    vals[h] = val;
}

int ff_stdither_map_insert(STDCellMap *map, uint32_t key, int val)
{
    if (2u * (map->count + 1) > map->mask + 1) {
        const unsigned size = 2 * (map->mask + 1);
        uint32_t *keys = av_calloc(size, sizeof(*keys));
        int      *vals = av_malloc_array(size, sizeof(*vals));

        if (!keys || !vals) {
            av_free(keys);
            av_free(vals);
            return AVERROR(ENOMEM);
        }
        for (unsigned h = 0; h <= map->mask; h++)
            if (map->keys[h])
                map_put(keys, vals, size - 1, map->keys[h], map->vals[h]);
        av_free(map->keys);
        av_free(map->vals);
        map->keys = keys;
        map->vals = vals;
        map->mask = size - 1;
    }
    if (ff_stdither_map_find(map, key) < 0)
        map->count++;
    map_put(map->keys, map->vals, map->mask, key + 1, val);
    return 0;
}

static const uint8_t bayer2x2[4] = { 0, 8, 12, 4 };

static const uint8_t bayer4x4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 },
};

int ff_stdither_rank(enum STDPattern pattern, int x, int y)
{
    if (pattern == STD_PATTERN_4X4)
        return bayer4x4[y & 3][x & 3];
    return bayer2x2[(y & 1) << 1 | (x & 1)];
}

static float dist_sq(const float *a, const float *b)
{
    const float d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    return d0 * d0 + d1 * d1 + d2 * d2;
}

static float blend(const STDSolver *s, const float t[3], float e1_sum, const float m[3],
                   float *e1, float *e2)
{
    const float mix[3] = { m[0] / STD_WEIGHT_SUM, m[1] / STD_WEIGHT_SUM, m[2] / STD_WEIGHT_SUM };
    const float a = e1_sum / STD_WEIGHT_SUM;
    const float b = dist_sq(t, mix);

    if (e1)
        *e1 = a;
    if (e2)
        *e2 = b;
    return (1.0f - s->lambda) * a + s->lambda * b;
}

static float solve_2x2(const STDSolver *s, const float t[3], const int *near, int n,
                       const float *d, uint8_t w[STD_NB_PENS])
{
    float best = FLT_MAX;
    int sel[4] = { 0 };

    for (int a = 0; a < n; a++) {
        const float *pa = s->pen[near[a]];
        for (int b = a; b < n; b++) {
            const float *pb = s->pen[near[b]];
            const float sb[3] = { pa[0] + pb[0], pa[1] + pb[1], pa[2] + pb[2] };
            const float eb = d[near[a]] + d[near[b]];
            for (int c = b; c < n; c++) {
                const float *pc = s->pen[near[c]];
                const float sc[3] = { sb[0] + pc[0], sb[1] + pc[1], sb[2] + pc[2] };
                const float ec = eb + d[near[c]];
                for (int e = c; e < n; e++) {
                    const float *pe = s->pen[near[e]];
                    const float mix[3] = { 0.25f * (sc[0] + pe[0]), 0.25f * (sc[1] + pe[1]),
                                           0.25f * (sc[2] + pe[2]) };
                    const float cost = (1.0f - s->lambda) * 0.25f * (ec + d[near[e]]) +
                                       s->lambda * dist_sq(t, mix);
                    if (cost < best) {
                        best = cost;
                        sel[0] = a; sel[1] = b; sel[2] = c; sel[3] = e;
                    }
                }
            }
        }
    }
    memset(w, 0, STD_NB_PENS);
    for (int i = 0; i < 4; i++)
        w[near[sel[i]]] += STD_WEIGHT_SUM / 4;
    return best;
}

static int linsolve(double *A, double *b, int n)
{
    for (int col = 0; col < n; col++) {
        int piv = col;
        double amax = fabs(A[col * n + col]);
        for (int r = col + 1; r < n; r++) {
            const double v = fabs(A[r * n + col]);
            if (v > amax) {
                amax = v;
                piv = r;
            }
        }
        if (amax < 1e-12)
            return -1;
        if (piv != col) {
            for (int c = col; c < n; c++) {
                const double tmp = A[col * n + c];
                A[col * n + c] = A[piv * n + c];
                A[piv * n + c] = tmp;
            }
            FFSWAP(double, b[col], b[piv]);
        }
        {
            const double diag = A[col * n + col];
            for (int r = col + 1; r < n; r++) {
                const double f = A[r * n + col] / diag;
                for (int c = col; c < n; c++)
                    A[r * n + c] -= f * A[col * n + c];
                b[r] -= f * b[col];
            }
        }
    }
    for (int i = n - 1; i >= 0; i--) {
        double s = b[i];
        for (int c = i + 1; c < n; c++)
            s -= A[i * n + c] * b[c];
        b[i] = s / A[i * n + i];
    }
    return 0;
}

/* Least-squares mix of k<=4 pens on the simplex, then round to sixteenths. */
static int ls_set(const STDSolver *s, const float t[3], const int *idx, int k,
                  const float *d, uint8_t w[STD_NB_PENS])
{
    float alpha[4] = { 0 };

    if (k == 1 || s->lambda < 1e-8f) {
        int best = 0;
        for (int i = 1; i < k; i++)
            if (d[idx[i]] < d[idx[best]])
                best = i;
        memset(w, 0, STD_NB_PENS);
        w[idx[best]] = STD_WEIGHT_SUM;
        return 0;
    }

    {
        const int m = k - 1, last = k - 1;
        const float *pk = s->pen[idx[last]];
        double A[9] = { 0 }, b[3] = { 0 };
        const double coef = (1.0 - s->lambda) / (2.0 * s->lambda);

        for (int j = 0; j < m; j++) {
            const float *pj = s->pen[idx[j]];
            const double dP[3] = { pj[0] - pk[0], pj[1] - pk[1], pj[2] - pk[2] };
            const double tm[3] = { t[0] - pk[0], t[1] - pk[1], t[2] - pk[2] };
            b[j] = dP[0] * tm[0] + dP[1] * tm[1] + dP[2] * tm[2] -
                   coef * (d[idx[j]] - d[idx[last]]);
            for (int i = 0; i < m; i++) {
                const float *pi = s->pen[idx[i]];
                const double dPi[3] = { pi[0] - pk[0], pi[1] - pk[1], pi[2] - pk[2] };
                A[j * m + i] = dP[0] * dPi[0] + dP[1] * dPi[1] + dP[2] * dPi[2];
            }
        }
        if (linsolve(A, b, m) < 0)
            return -1;
        {
            double sum = 0;
            for (int j = 0; j < m; j++) {
                if (b[j] < -1e-5 || b[j] > 1.0 + 1e-5)
                    return -1;
                alpha[j] = (float)b[j];
                sum += b[j];
            }
            if (sum < -1e-5 || sum > 1.0 + 1e-5)
                return -1;
            alpha[last] = (float)(1.0 - sum);
            if (alpha[last] < -1e-5)
                return -1;
        }
    }

    memset(w, 0, STD_NB_PENS);
    {
        int used = 0, rest = STD_WEIGHT_SUM;
        int wi[4], order[4];
        for (int i = 0; i < k; i++) {
            wi[i] = av_clip((int)lrint(alpha[i] * STD_WEIGHT_SUM), 0, STD_WEIGHT_SUM);
            order[i] = i;
            rest -= wi[i];
        }
        while (rest) {
            int bi = 0;
            for (int i = 1; i < k; i++) {
                const float ai = alpha[order[i]] * STD_WEIGHT_SUM - wi[order[i]];
                const float ab = alpha[order[bi]] * STD_WEIGHT_SUM - wi[order[bi]];
                if ((rest > 0 && ai > ab) || (rest < 0 && ai < ab))
                    bi = i;
            }
            if (rest > 0) {
                wi[order[bi]]++;
                rest--;
            } else if (wi[order[bi]] > 0) {
                wi[order[bi]]--;
                rest++;
            } else {
                break;
            }
        }
        for (int i = 0; i < k; i++) {
            w[idx[i]] = wi[i];
            used += !!wi[i];
        }
        if (used > STD_MIX_PENS)
            return -1;
    }
    return 0;
}

static void local_1(const STDSolver *s, const float t[3], const int *near, int n,
                    const float *d, uint8_t w[STD_NB_PENS])
{
    float e1_sum = 0, m[3] = { 0 }, cur;
    int distinct = 0;

    for (int k = 0; k < STD_NB_PENS; k++) {
        if (!w[k])
            continue;
        distinct++;
        e1_sum += w[k] * d[k];
        for (int c = 0; c < 3; c++)
            m[c] += w[k] * s->pen[k][c];
    }
    cur = blend(s, t, e1_sum, m, NULL, NULL);

    for (int iter = 0; iter < 64; iter++) {
        float best = cur;
        int ba = -1, bb = -1;

        for (int a = 0; a < STD_NB_PENS; a++) {
            if (!w[a])
                continue;
            for (int bi = 0; bi < n; bi++) {
                const int b = near[bi];
                int nd;
                float m2[3], cost;
                if (b == a)
                    continue;
                nd = distinct + !w[b] - (w[a] == 1);
                if (nd > STD_MIX_PENS)
                    continue;
                for (int c = 0; c < 3; c++)
                    m2[c] = m[c] + (s->pen[b][c] - s->pen[a][c]);
                cost = blend(s, t, e1_sum + (d[b] - d[a]), m2, NULL, NULL);
                if (cost < best) {
                    best = cost;
                    ba = a;
                    bb = b;
                }
            }
        }
        if (ba < 0)
            break;
        distinct += !w[bb];
        distinct -= w[ba] == 1;
        w[ba]--;
        w[bb]++;
        e1_sum += d[bb] - d[ba];
        for (int c = 0; c < 3; c++)
            m[c] += s->pen[bb][c] - s->pen[ba][c];
        cur = best;
    }
}

static float solve_4x4(const STDSolver *s, const float t[3], const int *near, int n,
                       const float *d, uint8_t w[STD_NB_PENS])
{
    uint8_t best_w[STD_NB_PENS] = { 0 }, trial[STD_NB_PENS];
    float best = FLT_MAX;
    int idx[4];

    for (int a = 0; a < n; a++) {
        idx[0] = near[a];
        if (ls_set(s, t, idx, 1, d, trial) == 0) {
            float e1s = 0, m[3] = { 0 }, c;
            local_1(s, t, near, n, d, trial);
            for (int k = 0; k < STD_NB_PENS; k++) {
                e1s += trial[k] * d[k];
                for (int i = 0; i < 3; i++)
                    m[i] += trial[k] * s->pen[k][i];
            }
            c = blend(s, t, e1s, m, NULL, NULL);
            if (c < best) {
                best = c;
                memcpy(best_w, trial, sizeof(best_w));
            }
        }
        for (int b = a + 1; b < n; b++) {
            idx[1] = near[b];
            if (ls_set(s, t, idx, 2, d, trial) == 0) {
                float e1s = 0, m[3] = { 0 }, c;
                local_1(s, t, near, n, d, trial);
                for (int k = 0; k < STD_NB_PENS; k++) {
                    e1s += trial[k] * d[k];
                    for (int i = 0; i < 3; i++)
                        m[i] += trial[k] * s->pen[k][i];
                }
                c = blend(s, t, e1s, m, NULL, NULL);
                if (c < best) {
                    best = c;
                    memcpy(best_w, trial, sizeof(best_w));
                }
            }
            for (int e = b + 1; e < n; e++) {
                idx[2] = near[e];
                if (ls_set(s, t, idx, 3, d, trial) == 0) {
                    float e1s = 0, m[3] = { 0 }, c;
                    local_1(s, t, near, n, d, trial);
                    for (int k = 0; k < STD_NB_PENS; k++) {
                        e1s += trial[k] * d[k];
                        for (int i = 0; i < 3; i++)
                            m[i] += trial[k] * s->pen[k][i];
                    }
                    c = blend(s, t, e1s, m, NULL, NULL);
                    if (c < best) {
                        best = c;
                        memcpy(best_w, trial, sizeof(best_w));
                    }
                }
                for (int f = e + 1; f < n; f++) {
                    idx[3] = near[f];
                    if (ls_set(s, t, idx, 4, d, trial) == 0) {
                        float e1s = 0, m[3] = { 0 }, c;
                        local_1(s, t, near, n, d, trial);
                        for (int k = 0; k < STD_NB_PENS; k++) {
                            e1s += trial[k] * d[k];
                            for (int i = 0; i < 3; i++)
                                m[i] += trial[k] * s->pen[k][i];
                        }
                        c = blend(s, t, e1s, m, NULL, NULL);
                        if (c < best) {
                            best = c;
                            memcpy(best_w, trial, sizeof(best_w));
                        }
                    }
                }
            }
        }
    }
    memcpy(w, best_w, STD_NB_PENS);
    return best;
}

float ff_stdither_solve(const STDSolver *s, const float t[3], uint8_t w[STD_NB_PENS],
                        float *e1, float *e2)
{
    float d[STD_NB_PENS], e1_sum = 0, m[3] = { 0 };
    int near[STD_NB_PENS], used[STD_NB_PENS] = { 0 };
    const int n = av_clip(s->nearest, 1, STD_NB_PENS);

    for (int k = 0; k < STD_NB_PENS; k++)
        d[k] = dist_sq(t, s->pen[k]);
    for (int i = 0; i < n; i++) {
        int best = -1;
        for (int k = 0; k < STD_NB_PENS; k++)
            if (!used[k] && (best < 0 || d[k] < d[best]))
                best = k;
        used[best] = 1;
        near[i] = best;
    }

    if (s->pattern == STD_PATTERN_4X4)
        solve_4x4(s, t, near, n, d, w);
    else
        solve_2x2(s, t, near, n, d, w);

    for (int k = 0; k < STD_NB_PENS; k++) {
        e1_sum += w[k] * d[k];
        for (int c = 0; c < 3; c++)
            m[c] += w[k] * s->pen[k][c];
    }
    return blend(s, t, e1_sum, m, e1, e2);
}

void ff_stdither_weights_to_ranks(const uint8_t w[STD_NB_PENS], uint8_t ranks[STD_WEIGHT_SUM])
{
    int r = 0;

    for (int k = 0; k < STD_NB_PENS; k++)
        for (int u = 0; u < w[k] && r < STD_WEIGHT_SUM; u++)
            ranks[r++] = k;
    for (; r < STD_WEIGHT_SUM; r++)
        ranks[r] = r ? ranks[r - 1] : 0;
}

void ff_stdither_ranks_to_weights(const uint8_t ranks[STD_WEIGHT_SUM], uint8_t w[STD_NB_PENS])
{
    memset(w, 0, STD_NB_PENS);
    for (int r = 0; r < STD_WEIGHT_SUM; r++)
        w[ranks[r] & 15]++;
}

const char *ff_stdither_pattern_name(enum STDPattern pattern)
{
    return pattern == STD_PATTERN_4X4 ? "4x4" : "2x2";
}

int ff_stdither_pattern_parse(const char *name)
{
    if (!strcmp(name, "2x2"))
        return STD_PATTERN_2X2;
    if (!strcmp(name, "4x4"))
        return STD_PATTERN_4X4;
    return AVERROR(EINVAL);
}

/* Text files: a "name value" header, then counted sections, then "end". */

typedef struct Reader {
    FILE *f;
    const char *path;
    void *log_ctx;
    int line;
    char buf[512];
} Reader;

static int next_line(Reader *r)
{
    while (fgets(r->buf, sizeof(r->buf), r->f)) {
        char *p = r->buf;
        r->line++;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p && *p != '\n' && *p != '\r' && *p != '#')
            return 0;
    }
    return AVERROR_EOF;
}

static int parse_error(Reader *r)
{
    av_log(r->log_ctx, AV_LOG_ERROR, "%s:%d: cannot parse '%.40s'\n",
           r->path, r->line, r->buf);
    return AVERROR_INVALIDDATA;
}

static int open_reader(Reader *r, const char *path, const char *magic, void *log_ctx)
{
    int version;
    char word[16];

    memset(r, 0, sizeof(*r));
    r->path    = path;
    r->log_ctx = log_ctx;
    r->f = avpriv_fopen_utf8(path, "r");
    if (!r->f) {
        int ret = AVERROR(errno);
        av_log(log_ctx, AV_LOG_ERROR, "cannot open %s\n", path);
        return ret;
    }
    if (next_line(r) < 0 || sscanf(r->buf, "%15s %d", word, &version) != 2 ||
        strcmp(word, magic) || version != 1) {
        av_log(log_ctx, AV_LOG_ERROR, "%s: not a version 1 %s file\n", path, magic);
        fclose(r->f);
        return AVERROR_INVALIDDATA;
    }
    return 0;
}

static FILE *open_writer(const char *path, void *log_ctx)
{
    FILE *f = avpriv_fopen_utf8(path, "w");

    if (!f)
        av_log(log_ctx, AV_LOG_ERROR, "cannot create %s\n", path);
    return f;
}

static int close_writer(FILE *f, const char *path, void *log_ctx)
{
    int err = ferror(f);

    if (fclose(f) || err) {
        av_log(log_ctx, AV_LOG_ERROR, "error writing %s\n", path);
        return AVERROR(EIO);
    }
    return 0;
}

int ff_stdither_hist_write(const char *path, const STDHist *h, void *log_ctx)
{
    FILE *f = open_writer(path, log_ctx);

    if (!f)
        return AVERROR(errno ? errno : EIO);
    fprintf(f, "STH 1\n");
    fprintf(f, "gamma %.9g\ny_scale %.9g\ncell %.9g\npattern %s\n",
            h->gamma, h->y_scale, h->cell, ff_stdither_pattern_name(h->pattern));
    fprintf(f, "frames %"PRId64"\npixels %"PRId64"\n", h->frames, h->pixels);
    fprintf(f, "cells %d\n", h->nb_cells);
    for (int n = 0; n < h->nb_cells; n++) {
        const STDHistCell *c = &h->cells[n];
        int i, j, k;
        ff_stdither_cell_ijk(c->key, &i, &j, &k);
        fprintf(f, "%d %d %d %.4f %.4f %.4f %"PRIu64"\n",
                i, j, k, c->rgb[0], c->rgb[1], c->rgb[2], c->count);
    }
    fprintf(f, "end\n");
    return close_writer(f, path, log_ctx);
}

static int read_count(Reader *r, const char *section, int *count)
{
    char word[32];

    if (next_line(r) < 0 || sscanf(r->buf, "%31s %d", word, count) != 2 ||
        strcmp(word, section) || *count < 0)
        return parse_error(r);
    return 0;
}

int ff_stdither_hist_read(const char *path, STDHist *h, void *log_ctx)
{
    Reader r;
    int ret = open_reader(&r, path, "STH", log_ctx);

    memset(h, 0, sizeof(*h));
    h->gamma   = STD_DEFAULT_GAMMA;
    h->y_scale = STD_DEFAULT_Y_SCALE;
    if (ret < 0)
        return ret;

    for (;;) {
        char key[32], val[64];
        if (next_line(&r) < 0 || sscanf(r.buf, "%31s %63s", key, val) != 2) {
            ret = parse_error(&r);
            goto fail;
        }
        if (!strcmp(key, "cells")) {
            h->nb_cells = atoi(val);
            break;
        }
        if      (!strcmp(key, "gamma"))   h->gamma   = strtof(val, NULL);
        else if (!strcmp(key, "y_scale")) h->y_scale = strtof(val, NULL);
        else if (!strcmp(key, "cell"))    h->cell    = strtof(val, NULL);
        else if (!strcmp(key, "frames"))  h->frames  = strtoll(val, NULL, 10);
        else if (!strcmp(key, "pixels"))  h->pixels  = strtoll(val, NULL, 10);
        else if (!strcmp(key, "pattern")) {
            if ((ret = ff_stdither_pattern_parse(val)) < 0) {
                ret = parse_error(&r);
                goto fail;
            }
            h->pattern = ret;
        }
    }
    if (h->nb_cells < 0 || h->cell <= 0 || h->gamma <= 0 || h->y_scale <= 0) {
        ret = parse_error(&r);
        goto fail;
    }
    h->cells = av_calloc(FFMAX(h->nb_cells, 1), sizeof(*h->cells));
    if (!h->cells) {
        ret = AVERROR(ENOMEM);
        goto fail;
    }
    for (int n = 0; n < h->nb_cells; n++) {
        STDHistCell *c = &h->cells[n];
        int i, j, k;
        if (next_line(&r) < 0 ||
            sscanf(r.buf, "%d %d %d %f %f %f %"SCNu64, &i, &j, &k,
                   &c->rgb[0], &c->rgb[1], &c->rgb[2], &c->count) != 7) {
            ret = parse_error(&r);
            goto fail;
        }
        c->key = ff_stdither_cell_from_ijk(i, j, k);
    }
    fclose(r.f);
    return 0;
fail:
    fclose(r.f);
    ff_stdither_hist_free(h);
    return ret;
}

void ff_stdither_hist_free(STDHist *h)
{
    av_freep(&h->cells);
    h->nb_cells = 0;
}

int ff_stdither_solution_write(const char *path, const STDSolution *s, void *log_ctx)
{
    FILE *f = open_writer(path, log_ctx);

    if (!f)
        return AVERROR(errno ? errno : EIO);
    fprintf(f, "STP 1\n");
    fprintf(f, "gamma %.9g\ny_scale %.9g\ncell %.9g\npattern %s\n",
            s->gamma, s->y_scale, s->cell, ff_stdither_pattern_name(s->pattern));
    fprintf(f, "lambda %.9g\nnearest %d\ntargets_param %d\ntarget_weight_exp %.9g\n",
            s->lambda, s->nearest, s->targets_param, s->target_weight_exp);
    fprintf(f, "seed %"PRIu32"\niterations %d\ncost %.9g\ne1 %.9g\ne2 %.9g\n",
            s->seed, s->iterations, s->cost, s->e1, s->e2);
    fprintf(f, "pens\n");
    for (int k = 0; k < STD_NB_PENS; k++)
        fprintf(f, "0x%03x\n", s->pens[k]);
    fprintf(f, "targets %d\n", s->nb_targets);
    for (int n = 0; n < s->nb_targets; n++) {
        const STDTarget *t = &s->targets[n];
        fprintf(f, "%.4f %.4f %.4f %.9g", t->rgb[0], t->rgb[1], t->rgb[2], t->alpha);
        for (int k = 0; k < STD_NB_PENS; k++)
            if (t->w[k])
                fprintf(f, " %d:%d", k, t->w[k]);
        fprintf(f, "\n");
    }
    fprintf(f, "cells %d\n", s->nb_cells);
    for (int n = 0; n < s->nb_cells; n++) {
        const int nr = s->pattern == STD_PATTERN_4X4 ? 16 : 4;
        const int step = STD_WEIGHT_SUM / nr;
        int i, j, k;
        ff_stdither_cell_ijk(s->cell_keys[n], &i, &j, &k);
        fprintf(f, "%d %d %d ", i, j, k);
        for (int r = 0; r < nr; r++)
            fputc("0123456789abcdef"[s->cell_ranks[n][r * step]], f);
        fprintf(f, "\n");
    }
    fprintf(f, "end\n");
    return close_writer(f, path, log_ctx);
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int ff_stdither_solution_read(const char *path, STDSolution *s, void *log_ctx)
{
    Reader r;
    int ret = open_reader(&r, path, "STP", log_ctx);

    memset(s, 0, sizeof(*s));
    s->gamma             = STD_DEFAULT_GAMMA;
    s->y_scale           = STD_DEFAULT_Y_SCALE;
    s->lambda            = STD_DEFAULT_LAMBDA;
    s->nearest           = STD_DEFAULT_NEAREST;
    s->target_weight_exp = 1.0f;
    if (ret < 0)
        return ret;

    for (;;) {
        char key[32], val[64] = "";
        if (next_line(&r) < 0 || sscanf(r.buf, "%31s %63s", key, val) < 1) {
            ret = parse_error(&r);
            goto fail;
        }
        if (!strcmp(key, "pens"))
            break;
        if      (!strcmp(key, "gamma"))             s->gamma             = strtof(val, NULL);
        else if (!strcmp(key, "y_scale"))           s->y_scale           = strtof(val, NULL);
        else if (!strcmp(key, "cell"))              s->cell              = strtof(val, NULL);
        else if (!strcmp(key, "lambda"))            s->lambda            = strtof(val, NULL);
        else if (!strcmp(key, "nearest"))           s->nearest           = atoi(val);
        else if (!strcmp(key, "targets_param"))     s->targets_param     = atoi(val);
        else if (!strcmp(key, "target_weight_exp")) s->target_weight_exp = strtof(val, NULL);
        else if (!strcmp(key, "seed"))              s->seed              = strtoul(val, NULL, 10);
        else if (!strcmp(key, "iterations"))        s->iterations        = atoi(val);
        else if (!strcmp(key, "cost"))              s->cost              = strtod(val, NULL);
        else if (!strcmp(key, "e1"))                s->e1                = strtod(val, NULL);
        else if (!strcmp(key, "e2"))                s->e2                = strtod(val, NULL);
        else if (!strcmp(key, "pattern")) {
            if ((ret = ff_stdither_pattern_parse(val)) < 0) {
                ret = parse_error(&r);
                goto fail;
            }
            s->pattern = ret;
        }
    }
    if (s->cell <= 0 || s->gamma <= 0 || s->y_scale <= 0) {
        ret = parse_error(&r);
        goto fail;
    }

    for (int k = 0; k < STD_NB_PENS; k++) {
        unsigned v;
        if (next_line(&r) < 0 || sscanf(r.buf, "%x", &v) != 1 || v > 0xFFF) {
            ret = parse_error(&r);
            goto fail;
        }
        s->pens[k] = v;
    }

    if ((ret = read_count(&r, "targets", &s->nb_targets)) < 0)
        goto fail;
    s->targets = av_calloc(FFMAX(s->nb_targets, 1), sizeof(*s->targets));
    if (!s->targets) {
        ret = AVERROR(ENOMEM);
        goto fail;
    }
    for (int n = 0; n < s->nb_targets; n++) {
        STDTarget *t = &s->targets[n];
        int len, sum = 0;
        const char *p = r.buf;
        if (next_line(&r) < 0 ||
            sscanf(p, "%f %f %f %lf%n", &t->rgb[0], &t->rgb[1], &t->rgb[2], &t->alpha, &len) != 4) {
            ret = parse_error(&r);
            goto fail;
        }
        for (p += len;;) {
            int pen, wv, l;
            if (sscanf(p, " %d:%d%n", &pen, &wv, &l) != 2)
                break;
            if (pen < 0 || pen >= STD_NB_PENS || wv < 0 || wv > STD_WEIGHT_SUM) {
                ret = parse_error(&r);
                goto fail;
            }
            t->w[pen] = wv;
            sum += wv;
            p += l;
        }
        if (sum != STD_WEIGHT_SUM) {
            ret = parse_error(&r);
            goto fail;
        }
    }

    if ((ret = read_count(&r, "cells", &s->nb_cells)) < 0)
        goto fail;
    s->cell_keys  = av_malloc_array(FFMAX(s->nb_cells, 1), sizeof(*s->cell_keys));
    s->cell_ranks = av_malloc_array(FFMAX(s->nb_cells, 1), sizeof(*s->cell_ranks));
    if (!s->cell_keys || !s->cell_ranks) {
        ret = AVERROR(ENOMEM);
        goto fail;
    }
    for (int n = 0; n < s->nb_cells; n++) {
        const int nr = s->pattern == STD_PATTERN_4X4 ? 16 : 4;
        const int step = STD_WEIGHT_SUM / nr;
        char hex[24];
        int i, j, k;
        if (next_line(&r) < 0 || sscanf(r.buf, "%d %d %d %23s", &i, &j, &k, hex) != 4 ||
            strlen(hex) != nr) {
            ret = parse_error(&r);
            goto fail;
        }
        s->cell_keys[n] = ff_stdither_cell_from_ijk(i, j, k);
        for (int q = 0; q < nr; q++) {
            const int v = hexval(hex[q]);
            if (v < 0) {
                ret = parse_error(&r);
                goto fail;
            }
            for (int u = 0; u < step; u++)
                s->cell_ranks[n][q * step + u] = v;
        }
    }
    fclose(r.f);
    return 0;
fail:
    fclose(r.f);
    ff_stdither_solution_free(s);
    return ret;
}

void ff_stdither_solution_free(STDSolution *s)
{
    av_freep(&s->targets);
    av_freep(&s->cell_keys);
    av_freep(&s->cell_ranks);
    s->nb_targets = s->nb_cells = 0;
}
