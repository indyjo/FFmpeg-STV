/*
 * Atari ST video (STVQ) encoder: per-frame codebook replace selection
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

/**
 * @file
 * Two-stage STCR selection. Stage 1 shortlists candidate blocks from the
 * lookahead window (worst residuals plus random draws). Stage 2 installs the
 * candidate with the best add-utility over the whole window (Minoux lazy
 * greedy), evicting the slot whose loss hurts the window least. After a
 * palette change, slots from older epochs are evicted first.
 */

#include <stdlib.h>
#include <string.h>

#include "libavutil/error.h"
#include "libavutil/mem.h"

#include "stvq.h"
#include "stvqenc.h"

int ff_stvq_codebook_alloc(STVQCodebook *cb, unsigned entries, unsigned feat_len)
{
    memset(cb, 0, sizeof(*cb));
    cb->entries     = entries;
    cb->feat_stride = feat_len;
    cb->tiles       = av_calloc(entries, 32);
    cb->pens        = av_calloc(entries, 64);
    cb->feats       = av_calloc(entries, feat_len * sizeof(*cb->feats));
    cb->color_hash  = av_calloc(entries, sizeof(*cb->color_hash));
    cb->use_count   = av_calloc(entries, sizeof(*cb->use_count));
    cb->last_used   = av_calloc(entries, sizeof(*cb->last_used));
    cb->tile_epoch  = av_calloc(entries, sizeof(*cb->tile_epoch));
    if (!cb->tiles || !cb->pens || !cb->feats || !cb->color_hash ||
        !cb->use_count || !cb->last_used || !cb->tile_epoch) {
        ff_stvq_codebook_free(cb);
        return AVERROR(ENOMEM);
    }
    return 0;
}

void ff_stvq_codebook_free(STVQCodebook *cb)
{
    av_freep(&cb->tiles);
    av_freep(&cb->pens);
    av_freep(&cb->feats);
    av_freep(&cb->color_hash);
    av_freep(&cb->use_count);
    av_freep(&cb->last_used);
    av_freep(&cb->tile_epoch);
}

static float *cb_feat(const STVQCodebook *cb, unsigned i)
{
    return cb->feats + (size_t)i * cb->feat_stride;
}

static void cb_set_tile(STVQCodebook *cb, const STVQMetric *m, const STVQPalette *pal,
                        unsigned i, const uint8_t tile[32], uint32_t epoch)
{
    memcpy(cb->tiles + i * 32, tile, 32);
    ff_stvq_unpack_tile(tile, cb->pens + i * 64);
    ff_stvq_metric_feat_pens(m, pal, cb->pens + i * 64, cb_feat(cb, i));
    cb->color_hash[i] = ff_stvq_metric_hash_pens(cb->pens + i * 64);
    cb->tile_epoch[i] = epoch;
}

void ff_stvq_codebook_recompute_feats(STVQCodebook *cb, const STVQMetric *m,
                                      const STVQPalette *pal)
{
    for (unsigned i = 0; i < cb->entries; i++) {
        ff_stvq_metric_feat_pens(m, pal, cb->pens + i * 64, cb_feat(cb, i));
        cb->color_hash[i] = ff_stvq_metric_hash_pens(cb->pens + i * 64);
    }
}

void ff_stvq_codebook_on_palette_change(STVQCodebook *cb)
{
    cb->pal_epoch++;
}

static unsigned nearest_current_feat(const STVQCodebook *cb, const STVQMetric *m,
                                     const float *q, uint32_t qh, unsigned *out_dist)
{
    unsigned best = 0, best_d = ~0U;
    int have = 0;

    for (unsigned i = 0; i < cb->entries; i++) {
        unsigned d;
        if (cb->tile_epoch[i] != cb->pal_epoch)
            continue;
        d = ff_stvq_metric_dist_hash_lim(m, q, qh, cb_feat(cb, i),
                                         cb->color_hash[i], best_d);
        if (!have || d < best_d) {
            best_d = d;
            best   = i;
            have   = 1;
            if (!d)
                break;
        }
    }
    if (out_dist)
        *out_dist = have ? best_d : ~0U;
    return best;
}

unsigned ff_stvq_codebook_nearest(const STVQCodebook *cb, const STVQMetric *m,
                                  const STVQPalette *pal, const uint8_t tile[32],
                                  unsigned *out_dist)
{
    float q[STVQ_METRIC_MAX_FEAT_LEN];

    ff_stvq_metric_feat_tile(m, pal, tile, q);
    return nearest_current_feat(cb, m, q, ff_stvq_metric_hash_tile(tile), out_dist);
}

typedef struct Residual {
    unsigned tile;
    unsigned dist;
} Residual;

typedef struct WinTile {
    const uint8_t  *tile;
    float          *feat;
    uint32_t        color_hash;
    const float    *cb_feats;   ///< codebook feature bank for this tile's palette
    const uint32_t *cb_hash;
    uint32_t        legal_epoch; ///< only slots of this epoch may cover the tile
    unsigned        nearest, dist;
    unsigned        second, second_dist;
} WinTile;

/** Scratch state of one selection call. */
typedef struct Select {
    STVQCodebook      *cb;
    const STVQMetric  *m;
    const uint8_t *const *frame_tiles;
    const STVQPalette *cur_pal, *post_pal;
    unsigned           tiles_n, cut_at, now;
    WinTile           *win;
    unsigned           win_n;
    float             *feats_post;  ///< codebook feats under post_pal (cut only)
    uint32_t          *hash_post;
    unsigned          *d_new;
    unsigned          *shortlist;
    unsigned           n_sl;
    unsigned          *sl_dist;     ///< n_sl x win_n cached distances
    uint8_t           *slot_taken, *tile_taken;
} Select;

static int residual_cmp_desc(const void *a, const void *b)
{
    const Residual *ra = a, *rb = b;
    if (ra->dist != rb->dist)
        return ra->dist < rb->dist ? 1 : -1;
    if (ra->tile != rb->tile)
        return ra->tile < rb->tile ? 1 : -1;
    return 0;
}

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x ? x : 0xA5A5A5A5U;
    return *state;
}

static void refresh_win_nearest(const Select *s, WinTile *w)
{
    const STVQCodebook *cb = s->cb;
    int have = 0;

    w->nearest = w->second = cb->entries;
    w->dist = w->second_dist = ~0U;
    for (unsigned i = 0; i < cb->entries; i++) {
        unsigned d;
        if (cb->tile_epoch[i] != w->legal_epoch)
            continue;
        d = ff_stvq_metric_dist_hash_lim(s->m, w->feat, w->color_hash,
                                         w->cb_feats + (size_t)i * cb->feat_stride,
                                         w->cb_hash[i], w->second_dist);
        if (!have || d < w->dist) {
            w->second_dist = w->dist;
            w->second      = w->nearest;
            w->dist        = d;
            w->nearest     = i;
            have = 1;
        } else if (d < w->second_dist) {
            w->second_dist = d;
            w->second      = i;
        }
    }
}

/* Returns 1 if any window distance rose, which breaks lazy-greedy bounds. */
static int update_window_after_replace(Select *s, unsigned victim, int next_epoch)
{
    uint32_t installed = s->cb->pal_epoch + !!next_epoch;
    int rose = 0;

    for (unsigned i = 0; i < s->win_n; i++) {
        WinTile *w = &s->win[i];
        unsigned dT = s->d_new[i];

        if (w->nearest == victim || w->second == victim) {
            unsigned prev = w->dist;
            refresh_win_nearest(s, w);
            if (w->dist > prev)
                rose = 1;
            continue;
        }
        if (w->legal_epoch != installed)
            continue;
        if (dT < w->dist) {
            w->second      = w->nearest;
            w->second_dist = w->dist;
            w->nearest     = victim;
            w->dist        = dT;
        } else if (dT < w->second_dist) {
            w->second      = victim;
            w->second_dist = dT;
        }
    }
    return rose;
}

static void tile_feats(const Select *s, const uint8_t *tile, float *feat_cur,
                       float *feat_post, uint32_t *hash)
{
    ff_stvq_metric_feat_tile(s->m, s->cur_pal, tile, feat_cur);
    *hash = ff_stvq_metric_hash_tile(tile);
    if (s->feats_post)
        ff_stvq_metric_feat_tile(s->m, s->post_pal, tile, feat_post);
    else
        memcpy(feat_post, feat_cur, s->m->feat_len * sizeof(*feat_cur));
}

/*
 * Distance row of one candidate against every window tile. A pre-cut
 * candidate only serves pre-cut tiles and vice versa; ~0 marks "not drawable".
 */
static void candidate_row(const Select *s, unsigned wi, unsigned *row)
{
    float feat_cur[STVQ_METRIC_MAX_FEAT_LEN], feat_post[STVQ_METRIC_MAX_FEAT_LEN];
    unsigned src_frame = wi / s->tiles_n;
    int next_epoch = s->cut_at && src_frame >= s->cut_at;
    const uint8_t *tile = s->frame_tiles[src_frame] + (wi % s->tiles_n) * 32;
    uint32_t hash;

    tile_feats(s, tile, feat_cur, feat_post, &hash);
    for (unsigned i = 0; i < s->win_n; i++) {
        const WinTile *w = &s->win[i];
        const float *nf;
        int post_tile = w->cb_feats != s->cb->feats;

        if (next_epoch) {
            if (!post_tile) {
                row[i] = ~0U;
                continue;
            }
            nf = feat_post;
        } else if (s->feats_post && post_tile) {
            row[i] = ~0U;
            continue;
        } else {
            nf = feat_cur;
        }
        row[i] = ff_stvq_metric_dist_hash_lim(s->m, w->feat, w->color_hash,
                                              nf, hash, ~0U);
    }
}

static long long utility_from_row(const Select *s, const unsigned *row)
{
    long long util = 0;

    for (unsigned i = 0; i < s->win_n; i++) {
        s->d_new[i] = row[i];
        if (row[i] < s->win[i].dist)
            util += s->win[i].dist - row[i];
    }
    return util;
}

static long long eval_sl(const Select *s, unsigned sl)
{
    if (s->sl_dist)
        return utility_from_row(s, s->sl_dist + (size_t)sl * s->win_n);
    candidate_row(s, s->shortlist[sl], s->d_new);
    return utility_from_row(s, s->d_new);
}

/* Eviction cost of slot v: tiles whose nearest is v fall back to second. */
static void accumulate_evict_damage(const Select *s, unsigned long long *damage)
{
    unsigned k = s->cb->entries;

    memset(damage, 0, k * sizeof(*damage));
    for (unsigned i = 0; i < s->win_n; i++) {
        const WinTile *w = &s->win[i];
        if (w->nearest < k && w->second_dist > w->dist)
            damage[w->nearest] += w->second_dist - w->dist;
    }
}

/*
 * Lowest-index stale prime first; else least damage among current-epoch
 * slots (ties: lower use count, then older). Pre-buffered slots are last.
 */
static unsigned pick_victim(const Select *s, const unsigned long long *damage)
{
    const STVQCodebook *cb = s->cb;

    for (unsigned v = 0; v < cb->entries; v++)
        if (!s->slot_taken[v] && cb->tile_epoch[v] < cb->pal_epoch)
            return v;

    for (int pass = 0; pass < 2; pass++) {
        unsigned long long best_d = ~0ULL;
        uint32_t best_use = ~0U;
        unsigned best_age = 0, best_v = 0;
        int have = 0;

        for (unsigned v = 0; v < cb->entries; v++) {
            unsigned long long d;
            uint32_t use;
            unsigned age;
            if (s->slot_taken[v])
                continue;
            if (!pass && cb->tile_epoch[v] != cb->pal_epoch)
                continue;
            d   = damage[v];
            use = cb->use_count[v];
            age = s->now - cb->last_used[v];
            if (!have || d < best_d ||
                (d == best_d && (use < best_use || (use == best_use && age > best_age)))) {
                best_d   = d;
                best_v   = v;
                best_use = use;
                best_age = age;
                have     = 1;
            }
        }
        if (have)
            return best_v;
    }
    return 0;
}

static void install_slot(Select *s, unsigned slot, const uint8_t *tile,
                         uint32_t epoch, STVQReplace *out, unsigned *n)
{
    STVQCodebook *cb = s->cb;

    s->slot_taken[slot] = 1;
    cb_set_tile(cb, s->m, s->cur_pal, slot, tile, epoch);
    if (s->feats_post) {
        ff_stvq_metric_feat_pens(s->m, s->post_pal, cb->pens + slot * 64,
                                 s->feats_post + (size_t)slot * cb->feat_stride);
        s->hash_post[slot] = cb->color_hash[slot];
    }
    cb->use_count[slot] = 1;
    cb->last_used[slot] = s->now;
    out[*n].index = slot;
    memcpy(out[*n].tile, tile, 32);
    (*n)++;
}

static int epoch_occupied(const STVQCodebook *cb, uint32_t epoch)
{
    for (unsigned i = 0; i < cb->entries; i++)
        if (cb->tile_epoch[i] == epoch)
            return 1;
    return 0;
}

/* Lowest-index stale slot, else current epoch, else anything free. */
static unsigned pick_seed_slot(const Select *s)
{
    const STVQCodebook *cb = s->cb;

    for (int pass = 0; pass < 3; pass++)
        for (unsigned v = 0; v < cb->entries; v++) {
            if (s->slot_taken[v])
                continue;
            if ((pass == 0 && cb->tile_epoch[v] <  cb->pal_epoch) ||
                (pass == 1 && cb->tile_epoch[v] == cb->pal_epoch) ||
                 pass == 2)
                return v;
        }
    return 0;
}

/* An epoch without any slot gets one flat pen-0 tile; uses one replace. */
static void seed_color0(Select *s, uint32_t epoch, STVQReplace *out,
                        unsigned *n, unsigned *quota)
{
    static const uint8_t flat[32] = { 0 };

    if (!*quota || epoch_occupied(s->cb, epoch))
        return;
    install_slot(s, pick_seed_slot(s), flat, epoch, out, n);
    (*quota)--;
}

static int shortlist_has_hash(const Select *s, uint32_t h)
{
    for (unsigned i = 0; i < s->n_sl; i++)
        if (s->win[s->shortlist[i]].color_hash == h)
            return 1;
    return 0;
}

/* Whether a slot of this epoch already stores h. Hash 0 is a vacant slot. */
static int epoch_has_hash(const Select *s, uint32_t epoch, uint32_t h)
{
    const STVQCodebook *cb = s->cb;

    if (!h)
        return 0;
    for (unsigned i = 0; i < cb->entries; i++) {
        uint32_t slot_h;
        if (cb->tile_epoch[i] != epoch)
            continue;
        slot_h = (s->hash_post && epoch != cb->pal_epoch) ? s->hash_post[i]
                                                          : cb->color_hash[i];
        if (slot_h && slot_h == h)
            return 1;
    }
    return 0;
}

/* Cap the window at one segment change; returns the cut frame or 0. */
static unsigned cap_lookahead_one_cut(const int *frame_seg, unsigned *f_end_io)
{
    unsigned f_end = *f_end_io, cut_at = 0;
    int cur = frame_seg[0];

    for (unsigned f = 1; f <= f_end; f++) {
        if (frame_seg[f] == cur)
            continue;
        if (!cut_at) {
            cut_at = f;
            cur    = frame_seg[f];
        } else {
            *f_end_io = f - 1;
            break;
        }
    }
    return cut_at;
}

typedef struct LazyCand {
    unsigned  sl, wi;
    long long bound;
    unsigned  gen;
} LazyCand;

static int lazy_better(const LazyCand *a, const LazyCand *b)
{
    if (a->bound != b->bound)
        return a->bound > b->bound;
    return a->wi > b->wi;
}

static void lazy_push(LazyCand *h, unsigned *n, LazyCand c)
{
    unsigned i = (*n)++;

    h[i] = c;
    while (i > 0) {
        unsigned p = (i - 1) / 2;
        LazyCand t;
        if (!lazy_better(&h[i], &h[p]))
            break;
        t = h[i]; h[i] = h[p]; h[p] = t;
        i = p;
    }
}

static LazyCand lazy_pop(LazyCand *h, unsigned *n)
{
    LazyCand c = h[0];
    unsigned i = 0;

    if (!--(*n))
        return c;
    h[0] = h[*n];
    for (;;) {
        unsigned l = 2 * i + 1, r = l + 1, b = i;
        LazyCand t;
        if (l < *n && lazy_better(&h[l], &h[b]))
            b = l;
        if (r < *n && lazy_better(&h[r], &h[b]))
            b = r;
        if (b == i)
            break;
        t = h[i]; h[i] = h[b]; h[b] = t;
        i = b;
    }
    return c;
}

/* Push every untaken shortlist tile whose utility is still positive. */
static unsigned lazy_load(const Select *s, LazyCand *heap, unsigned gen)
{
    unsigned n = 0;

    for (unsigned sl = 0; sl < s->n_sl; sl++) {
        long long util;
        if (s->tile_taken[s->shortlist[sl]])
            continue;
        util = eval_sl(s, sl);
        if (util > 0)
            lazy_push(heap, &n, (LazyCand){ sl, s->shortlist[sl], util, gen });
    }
    return n;
}

int ff_stvq_codebook_select(STVQCodebook *cb, const STVQMetric *m,
                            const uint8_t *const *frame_tiles,
                            const int *frame_seg,
                            const STVQPalette *const *frame_pal,
                            unsigned nframes, unsigned now, unsigned tiles_n,
                            unsigned max_replaces, unsigned random_pct,
                            unsigned lookahead, const uint8_t *recon_n2,
                            const uint8_t *recon_n1, int shortlist_all,
                            STVQReplace *out, unsigned *out_nearest,
                            unsigned *out_dist)
{
    const unsigned thresh = 0.05f * STVQ_METRIC_SCALE + 0.5f;
    Select sel = { 0 }, *s = &sel;
    Residual *res = NULL;
    uint8_t *in_shortlist = NULL;
    unsigned *eff_dist = NULL;
    unsigned long long *damage = NULL;
    float *win_feats = NULL;
    LazyCand *heap = NULL;
    unsigned n = 0, f_end, pool_n, residual_cap, shortlist_cap, n_rand, quota;
    unsigned stride = cb->feat_stride;
    uint32_t rng;
    int ret = 0;

    if (!max_replaces || !tiles_n || !nframes)
        return 0;
    random_pct = FFMIN(random_pct, 100);
    n_rand = max_replaces * random_pct / 100;
    quota  = max_replaces;

    for (unsigned i = 0; i < cb->entries; i++)
        cb->use_count[i] >>= 1;

    f_end = FFMIN(lookahead, nframes - 1);
    s->cb          = cb;
    s->m           = m;
    s->frame_tiles = frame_tiles;
    s->tiles_n     = tiles_n;
    s->now         = now;
    s->cut_at      = cap_lookahead_one_cut(frame_seg, &f_end);
    s->cur_pal     = frame_pal[0];
    s->post_pal    = s->cut_at ? frame_pal[s->cut_at] : NULL;

    pool_n       = (f_end + 1) * tiles_n;
    s->win_n     = pool_n;
    residual_cap = shortlist_all ? pool_n : FFMIN(max_replaces * 2, pool_n);
    shortlist_cap = shortlist_all ? residual_cap : FFMIN(residual_cap + n_rand, pool_n);

    res             = av_malloc_array(pool_n, sizeof(*res));
    s->slot_taken   = av_calloc(cb->entries, 1);
    s->tile_taken   = av_calloc(s->win_n, 1);
    in_shortlist    = av_calloc(s->win_n, 1);
    s->shortlist    = av_malloc_array(shortlist_cap, sizeof(*s->shortlist));
    s->win          = av_malloc_array(s->win_n, sizeof(*s->win));
    win_feats       = av_malloc_array(s->win_n, stride * sizeof(*win_feats));
    s->d_new        = av_malloc_array(s->win_n, sizeof(*s->d_new));
    eff_dist        = av_malloc_array(s->win_n, sizeof(*eff_dist));
    damage          = av_malloc_array(cb->entries, sizeof(*damage));
    heap            = av_malloc_array(shortlist_cap, sizeof(*heap));
    if (s->cut_at) {
        s->feats_post = av_malloc_array(cb->entries, stride * sizeof(*s->feats_post));
        s->hash_post  = av_malloc_array(cb->entries, sizeof(*s->hash_post));
    }
    if (!res || !s->slot_taken || !s->tile_taken || !in_shortlist || !s->shortlist ||
        !s->win || !win_feats || !s->d_new || !eff_dist || !damage || !heap ||
        (s->cut_at && (!s->feats_post || !s->hash_post))) {
        ret = AVERROR(ENOMEM);
        goto end;
    }

    if (s->cut_at)
        for (unsigned i = 0; i < cb->entries; i++) {
            ff_stvq_metric_feat_pens(m, s->post_pal, cb->pens + i * 64,
                                     s->feats_post + (size_t)i * stride);
            s->hash_post[i] = ff_stvq_metric_hash_pens(cb->pens + i * 64);
        }

    seed_color0(s, cb->pal_epoch, out, &n, &quota);
    if (s->cut_at)
        seed_color0(s, cb->pal_epoch + 1, out, &n, &quota);

    for (unsigned f = 0, wi = 0; f <= f_end; f++) {
        int post = s->cut_at && f >= s->cut_at;
        const STVQPalette *pal = post ? s->post_pal : s->cur_pal;
        for (unsigned t = 0; t < tiles_n; t++, wi++) {
            WinTile *w = &s->win[wi];
            w->tile        = frame_tiles[f] + t * 32;
            w->feat        = win_feats + (size_t)wi * stride;
            w->cb_feats    = post ? s->feats_post : cb->feats;
            w->cb_hash     = post ? s->hash_post  : cb->color_hash;
            w->legal_epoch = cb->pal_epoch + post;
            ff_stvq_metric_feat_tile(m, pal, w->tile, w->feat);
            w->color_hash  = ff_stvq_metric_hash_tile(w->tile);
            refresh_win_nearest(s, w);
        }
    }

    /* Stage 1: shortlist by residual (or every block), one copy per hash. */
    {
        unsigned n_cand = 0;
        for (unsigned wi = 0; wi < pool_n; wi++) {
            unsigned dist = s->win[wi].dist;
            if (wi < tiles_n && recon_n2 && recon_n1) {
                const uint8_t *n2 = recon_n2 + wi * 32;
                if (!memcmp(n2, recon_n1 + wi * 32, 32)) {
                    unsigned dist_n2 = ff_stvq_metric_tile_error(m, s->cur_pal,
                                                                 s->win[wi].tile, n2);
                    dist = FFMIN(dist, dist_n2);
                }
            }
            eff_dist[wi] = dist;
            if (shortlist_all) {
                in_shortlist[wi] = 1;
                if (!shortlist_has_hash(s, s->win[wi].color_hash))
                    s->shortlist[s->n_sl++] = wi;
            } else {
                res[n_cand++] = (Residual){ wi, dist };
            }
        }
        if (!shortlist_all) {
            qsort(res, n_cand, sizeof(*res), residual_cmp_desc);
            for (unsigned i = 0; i < n_cand && s->n_sl < residual_cap; i++) {
                unsigned t = res[i].tile;
                if (res[i].dist <= thresh)
                    break;
                in_shortlist[t] = 1;
                if (!shortlist_has_hash(s, s->win[t].color_hash))
                    s->shortlist[s->n_sl++] = t;
            }
            if (s->n_sl < residual_cap) {
                n_cand = 0;
                for (unsigned wi = 0; wi < pool_n; wi++)
                    if (!in_shortlist[wi])
                        res[n_cand++] = (Residual){ wi, eff_dist[wi] };
                qsort(res, n_cand, sizeof(*res), residual_cmp_desc);
                for (unsigned i = 0; i < n_cand && s->n_sl < residual_cap; i++) {
                    unsigned t = res[i].tile;
                    in_shortlist[t] = 1;
                    if (!shortlist_has_hash(s, s->win[t].color_hash))
                        s->shortlist[s->n_sl++] = t;
                }
            }
        }
    }

    /* Random pool blocks join the shortlist; utility decides if they install. */
    rng = 0x9E3779B9U;
    for (unsigned i = 0; i < n_rand && s->n_sl < shortlist_cap; i++) {
        int added = 0;
        for (unsigned tries = 0; tries < pool_n; tries++) {
            unsigned wi = xorshift32(&rng) % pool_n;
            int next_epoch = s->cut_at && wi / tiles_n >= s->cut_at;
            if (in_shortlist[wi])
                continue;
            if (shortlist_has_hash(s, s->win[wi].color_hash)) {
                in_shortlist[wi] = 1;
                continue;
            }
            if (epoch_has_hash(s, cb->pal_epoch + next_epoch, s->win[wi].color_hash))
                continue;
            in_shortlist[wi] = 1;
            s->shortlist[s->n_sl++] = wi;
            added = 1;
            break;
        }
        if (!added)
            break;
    }

    /* Stage 2: Minoux lazy greedy over cached candidate distances. */
    if (s->n_sl) {
        unsigned n_heap, gen = 0;

        s->sl_dist = av_malloc_array((size_t)s->n_sl * s->win_n, sizeof(*s->sl_dist));
        if (s->sl_dist)
            for (unsigned sl = 0; sl < s->n_sl; sl++)
                candidate_row(s, s->shortlist[sl], s->sl_dist + (size_t)sl * s->win_n);

        n_heap = lazy_load(s, heap, gen);
        while (quota > 0 && n_heap > 0) {
            LazyCand top = lazy_pop(heap, &n_heap);
            unsigned wi = top.wi;
            unsigned src_frame = wi / tiles_n;
            int next_epoch = s->cut_at && src_frame >= s->cut_at;
            const uint8_t *tile = frame_tiles[src_frame] + (wi % tiles_n) * 32;
            long long actual;
            unsigned victim;

            if (s->tile_taken[wi])
                continue;
            actual = eval_sl(s, top.sl);
            if (actual <= 0)
                continue;
            if (top.gen != gen) {
                LazyCand refreshed = top;
                refreshed.bound = actual;
                refreshed.gen   = gen;
                /* A strictly better stored bound is still ahead; wait. */
                if (n_heap > 0 && lazy_better(&heap[0], &refreshed)) {
                    lazy_push(heap, &n_heap, refreshed);
                    continue;
                }
            }
            accumulate_evict_damage(s, damage);
            victim = pick_victim(s, damage);
            if (s->slot_taken[victim])
                break;
            s->tile_taken[wi] = 1;
            install_slot(s, victim, tile, cb->pal_epoch + next_epoch, out, &n);
            quota--;
            gen++;
            if (update_window_after_replace(s, victim, next_epoch))
                n_heap = lazy_load(s, heap, gen);
        }
    }

    for (unsigned t = 0; t < tiles_n; t++) {
        unsigned nd, ni = nearest_current_feat(cb, m, s->win[t].feat,
                                               s->win[t].color_hash, &nd);
        cb->use_count[ni]++;
        cb->last_used[ni] = now;
        if (out_nearest)
            out_nearest[t] = ni;
        if (out_dist)
            out_dist[t] = nd;
    }
    ret = n;

end:
    av_free(res);
    av_free(s->slot_taken);
    av_free(s->tile_taken);
    av_free(in_shortlist);
    av_free(s->shortlist);
    av_free(s->win);
    av_free(win_feats);
    av_free(s->d_new);
    av_free(eff_dist);
    av_free(damage);
    av_free(heap);
    av_free(s->feats_post);
    av_free(s->hash_post);
    av_free(s->sl_dist);
    return ret;
}
