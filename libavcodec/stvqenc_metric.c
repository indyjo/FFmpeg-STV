/*
 * Atari ST video (STVQ) encoder: weighted YUV-DCT tile metric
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

#include <math.h>
#include <string.h>

#include "libavutil/common.h"
#include "libavutil/mathematics.h"

#include "stvq.h"
#include "stvqenc.h"

/* Keep bitstreams identical across compilers that would otherwise fuse. */
#pragma STDC FP_CONTRACT OFF

static unsigned plane_slots(unsigned n)
{
    return n + (n < STVQ_METRIC_MAX_COEFFS);
}

void ff_stvq_metric_init(STVQMetric *m, float alpha, unsigned ny, unsigned nc,
                         float chroma_weight, float gamma)
{
    int u = 0, v = 0;

    memset(m, 0, sizeof(*m));
    m->alpha         = FFMAX(alpha, 0.0f);
    m->gamma         = gamma;
    m->chroma_weight = FFMAX(chroma_weight, 0.0f);
    m->chroma_scale  = sqrt(m->chroma_weight);
    m->ny            = av_clip(ny, 1, STVQ_METRIC_MAX_COEFFS);
    m->nc            = FFMIN(nc, STVQ_METRIC_MAX_COEFFS);
    m->coeff_len     = m->ny + 2 * m->nc;
    m->feat_len      = plane_slots(m->ny) + 2 * plane_slots(m->nc);

    for (int i = 0; i < 64; i++) {
        m->zz_u[i] = u;
        m->zz_v[i] = v;
        if ((u + v) & 1) {
            if (u == 7)      v++;
            else if (v == 0) u++;
            else           { u++; v--; }
        } else {
            if (v == 7)      u++;
            else if (u == 0) v++;
            else           { u--; v++; }
        }
    }
    for (int i = 0; i < 64; i++) {
        int uu = m->zz_u[i], vv = m->zz_v[i];
        m->sqrt_w[i] = sqrt(1.0 / (1.0 + m->alpha * (uu * uu + vv * vv)));
    }
    for (int k = 0; k < 8; k++)
        for (int n = 0; n < 8; n++)
            m->dct_cos[k][n] = cos(M_PI / 8.0 * (n + 0.5) * k) *
                               (k ? sqrt(2.0 / 8.0) : 1.0 / sqrt(8.0));
}

void ff_stvq_metric_palette_yuv(const STVQMetric *m, STVQPalette *pal)
{
    for (int i = 0; i < 16; i++) {
        float c[3];
        for (int k = 0; k < 3; k++)
            c[k] = pow(((pal->rgb[i] >> (16 - 8 * k)) & 0xff) / 255.0, m->gamma);
        {
            float y = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
            pal->yuv[i][0] = y;
            pal->yuv[i][1] = 0.492f * (c[2] - y);
            pal->yuv[i][2] = 0.877f * (c[0] - y);
        }
    }
}

/* Orthonormal 8x8 DCT-II, out[v * 8 + u]. */
static void dct8x8(const STVQMetric *m, const float *in, float *out)
{
    float tmp[8][8];

    for (int y = 0; y < 8; y++)
        for (int u = 0; u < 8; u++) {
            float s = 0.0f;
            for (int x = 0; x < 8; x++)
                s += in[y * 8 + x] * m->dct_cos[u][x];
            tmp[y][u] = s;
        }
    for (int u = 0; u < 8; u++)
        for (int v = 0; v < 8; v++) {
            float s = 0.0f;
            for (int y = 0; y < 8; y++)
                s += tmp[y][u] * m->dct_cos[v][y];
            out[v * 8 + u] = s;
        }
}

static void dct_plane(const STVQMetric *m, const STVQPalette *pal,
                      const uint8_t pens[64], int comp, float *coeff)
{
    float plane[64];

    for (int i = 0; i < 64; i++)
        plane[i] = pal->yuv[pens[i] & 15][comp];
    dct8x8(m, plane, coeff);
}

static void store_kept(const STVQMetric *m, const float *coeff, unsigned n,
                       float scale, float *out)
{
    for (unsigned i = 0; i < n; i++)
        out[i] = scale * m->sqrt_w[i] * coeff[m->zz_v[i] * 8 + m->zz_u[i]];
}

static float tail_energy(const STVQMetric *m, const float *coeff, unsigned n,
                         float energy_scale)
{
    float tail = 0.0f;

    if (n >= STVQ_METRIC_MAX_COEFFS || energy_scale == 0.0f)
        return 0.0f;
    for (unsigned i = n; i < STVQ_METRIC_MAX_COEFFS; i++) {
        float f = m->sqrt_w[i] * coeff[m->zz_v[i] * 8 + m->zz_u[i]];
        tail += f * f;
    }
    return energy_scale * tail;
}

void ff_stvq_metric_feat_pens(const STVQMetric *m, const STVQPalette *pal,
                              const uint8_t pens[64], float *feat)
{
    unsigned ny = m->ny, nc = m->nc;
    float coeff[64], ey, eu, ev;
    float *p;

    dct_plane(m, pal, pens, 0, coeff);
    store_kept(m, coeff, ny, 1.0f, feat);
    ey = tail_energy(m, coeff, ny, 1.0f);
    p  = feat + ny;
    if (m->chroma_weight == 0.0f) {
        memset(p, 0, (m->feat_len - ny) * sizeof(*p));
        if (ny < STVQ_METRIC_MAX_COEFFS)
            feat[m->coeff_len] = ey;
        return;
    }
    dct_plane(m, pal, pens, 1, coeff);
    store_kept(m, coeff, nc, m->chroma_scale, p);
    eu = tail_energy(m, coeff, nc, m->chroma_weight);
    p += nc;
    dct_plane(m, pal, pens, 2, coeff);
    store_kept(m, coeff, nc, m->chroma_scale, p);
    ev = tail_energy(m, coeff, nc, m->chroma_weight);
    p += nc;
    if (ny < STVQ_METRIC_MAX_COEFFS)
        *p++ = ey;
    if (nc < STVQ_METRIC_MAX_COEFFS) {
        *p++ = eu;
        *p++ = ev;
    }
}

void ff_stvq_metric_feat_tile(const STVQMetric *m, const STVQPalette *pal,
                              const uint8_t tile[32], float *feat)
{
    uint8_t pens[64];

    ff_stvq_unpack_tile(tile, pens);
    ff_stvq_metric_feat_pens(m, pal, pens, feat);
}

uint32_t ff_stvq_metric_hash_pens(const uint8_t pens[64])
{
    uint32_t h = 2166136261U;

    for (int i = 0; i < 64; i++) {
        h ^= pens[i] & 15;
        h *= 16777619U;
    }
    return h;
}

uint32_t ff_stvq_metric_hash_tile(const uint8_t tile[32])
{
    uint8_t pens[64];

    ff_stvq_unpack_tile(tile, pens);
    return ff_stvq_metric_hash_pens(pens);
}

/*
 * Partial sums only grow, so returning early once the limit is reached never
 * changes which candidate wins; callers only test d < max_d.
 */
unsigned ff_stvq_metric_dist_lim(const STVQMetric *m, const float *a,
                                 const float *b, unsigned max_d)
{
    unsigned i = 0, ncoeff = m->coeff_len, n = m->feat_len;
    float s0 = 0.0f, s1 = 0.0f, s2 = 0.0f, s3 = 0.0f, sum;

    for (; i + 8 <= ncoeff; i += 8) {
        for (int k = 0; k < 8; k += 4) {
            float d0 = a[i + k    ] - b[i + k    ];
            float d1 = a[i + k + 1] - b[i + k + 1];
            float d2 = a[i + k + 2] - b[i + k + 2];
            float d3 = a[i + k + 3] - b[i + k + 3];
            s0 += d0 * d0;
            s1 += d1 * d1;
            s2 += d2 * d2;
            s3 += d3 * d3;
        }
        sum = (s0 + s1) + (s2 + s3);
        if ((unsigned)(sum * STVQ_METRIC_SCALE) >= max_d)
            return sum * STVQ_METRIC_SCALE + 0.5f;
    }
    for (; i < ncoeff; i++) {
        float d = a[i] - b[i];
        s0 += d * d;
    }
    sum = (s0 + s1) + (s2 + s3);
    /* Tail slots are energies: uncorrelated discarded coeffs give E_a + E_b. */
    for (; i < n; i++)
        sum += a[i] + b[i];
    return sum * STVQ_METRIC_SCALE + 0.5f;
}

unsigned ff_stvq_metric_dist_hash_lim(const STVQMetric *m,
                                      const float *a, uint32_t ha,
                                      const float *b, uint32_t hb, unsigned max_d)
{
    if (ha == hb)
        return 0;
    return ff_stvq_metric_dist_lim(m, a, b, max_d);
}

unsigned ff_stvq_metric_tile_error(const STVQMetric *m, const STVQPalette *pal,
                                   const uint8_t a[32], const uint8_t b[32])
{
    float fa[STVQ_METRIC_MAX_FEAT_LEN], fb[STVQ_METRIC_MAX_FEAT_LEN];

    if (!memcmp(a, b, 32))
        return 0;
    ff_stvq_metric_feat_tile(m, pal, a, fa);
    ff_stvq_metric_feat_tile(m, pal, b, fb);
    return ff_stvq_metric_dist_lim(m, fa, fb, ~0U);
}
