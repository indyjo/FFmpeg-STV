/*
 * Atari STe palette and Bayer weight optimizer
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

/*
 * Reads a histogram written by the sthist filter and writes a solution for
 * the stdither filter: 16 STe pens chosen by simulated annealing (the
 * palette-opt cost and schedule) and a Bayer weight row for every cell.
 * Pen 0 is black. Pens 1..15 are ordered by luma, then by color word.
 */

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavutil/common.h"
#include "libavutil/log.h"
#include "libavutil/mem.h"
#include "libavfilter/stdither.h"

#define NB_HULL_SEEDS 6
#define LLOYD_ITERS   6

typedef struct Options {
    const char *input, *output, *cont;
    int   weights_only;
    float lambda, gamma, y_scale, target_weight_exp;
    int   targets, pattern, sa_pattern, nearest;
    float sa_t0, sa_cool, sa_tmin;
    int   sa_iter, sa_t0_auto;
    uint32_t seed;
    /* set from the command line, overriding a continued solution */
    int   set_lambda, set_gamma, set_y_scale, set_twe, set_targets, set_pattern, set_nearest;
} Options;

typedef struct Target {
    float   m[3];       ///< metric position
    float   rgb[3];     ///< R'G'B' 0..255
    double  alpha;
} Target;

typedef struct TargetState {
    float    cost;
    float    dk;        ///< distance to the farthest pen of the nearest set
    uint16_t near;      ///< nearest set as a pen mask
} TargetState;

typedef struct Opt {
    const Options *o;
    STDMetric metric;
    STDSolver solver;
    Target   *t;
    int       nb_t;
    TargetState *st, *trial;
    int      *affected;
    uint16_t  pens[STD_NB_PENS];
    uint32_t  rng;
} Opt;

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static double rand01(uint32_t *state)
{
    return xorshift32(state) / 4294967295.0;
}

static float dist_sq(const float *a, const float *b)
{
    const float d0 = a[0] - b[0], d1 = a[1] - b[1], d2 = a[2] - b[2];
    return d0 * d0 + d1 * d1 + d2 * d2;
}

/* Same nearest-set selection as ff_stdither_solve(). */
static void near_set(const STDSolver *s, const float t[3], uint16_t *mask, float *dk)
{
    float d[STD_NB_PENS];
    int used[STD_NB_PENS] = { 0 }, n = av_clip(s->nearest, 1, STD_NB_PENS);

    *mask = 0;
    *dk   = 0;
    for (int k = 0; k < STD_NB_PENS; k++)
        d[k] = dist_sq(t, s->pen[k]);
    for (int i = 0; i < n; i++) {
        int best = -1;
        for (int k = 0; k < STD_NB_PENS; k++)
            if (!used[k] && (best < 0 || d[k] < d[best]))
                best = k;
        used[best] = 1;
        *mask |= 1 << best;
        *dk = d[best];
    }
}

static void solve_target(const Opt *p, int i, TargetState *st)
{
    uint8_t w[STD_NB_PENS];

    st->cost = ff_stdither_solve(&p->solver, p->t[i].m, w, NULL, NULL);
    near_set(&p->solver, p->t[i].m, &st->near, &st->dk);
}

static double full_cost(Opt *p)
{
    double total = 0;

    for (int i = 0; i < p->nb_t; i++) {
        solve_target(p, i, &p->st[i]);
        total += p->t[i].alpha * p->st[i].cost;
    }
    return total;
}

static void set_pen(Opt *p, int k, uint16_t ste)
{
    p->pens[k] = ste;
    ff_stdither_metric_ste(&p->metric, ste, p->solver.pen[k]);
}

static int pen_used(const Opt *p, uint16_t ste)
{
    for (int k = 0; k < STD_NB_PENS; k++)
        if (p->pens[k] == ste)
            return 1;
    return 0;
}

/**
 * Cost change of replacing pen k by ste, re-solving only targets whose
 * nearest set can change. Results are left in p->trial for commit().
 */
static double trial_delta(Opt *p, int k, uint16_t ste, int *nb_affected)
{
    const uint16_t old = p->pens[k];
    float newpen[3];
    double delta = 0;
    int n = 0;

    ff_stdither_metric_ste(&p->metric, ste, newpen);
    set_pen(p, k, ste);
    for (int i = 0; i < p->nb_t; i++) {
        const TargetState *cur = &p->st[i];
        if (!(cur->near >> k & 1) && p->solver.nearest < STD_NB_PENS &&
            dist_sq(p->t[i].m, newpen) >= cur->dk)
            continue;
        solve_target(p, i, &p->trial[n]);
        delta += p->t[i].alpha * ((double)p->trial[n].cost - cur->cost);
        p->affected[n++] = i;
    }
    set_pen(p, k, old);
    *nb_affected = n;
    return delta;
}

static void commit(Opt *p, int k, uint16_t ste, int nb_affected)
{
    set_pen(p, k, ste);
    for (int n = 0; n < nb_affected; n++)
        p->st[p->affected[n]] = p->trial[n];
}

/* Rec.601 luma of the linear 4-bit guns. Pen 0 is excluded: it stays black. */
static int pen_luma(uint16_t ste)
{
    return 299 * (ste >> 8 & 15) + 587 * (ste >> 4 & 15) + 114 * (ste & 15);
}

/* Keep a continued palette's other colors when pen 0 was not already black. */
static void pin_black(Opt *p)
{
    const uint16_t displaced = p->pens[0];

    set_pen(p, 0, 0);
    if (!displaced)
        return;
    for (int k = 1; k < STD_NB_PENS; k++) {
        if (p->pens[k] == 0) {
            set_pen(p, k, displaced);
            return;
        }
    }
}

static void order_pens(Opt *p)
{
    for (int i = 2; i < STD_NB_PENS; i++) {
        const uint16_t ste = p->pens[i];
        const int y = pen_luma(ste);
        int j = i;

        while (j > 1) {
            const int py = pen_luma(p->pens[j - 1]);
            if (py < y || (py == y && p->pens[j - 1] <= ste))
                break;
            set_pen(p, j, p->pens[j - 1]);
            j--;
        }
        set_pen(p, j, ste);
    }
}

static int propose(Opt *p, int *k, uint16_t *ste)
{
    if (xorshift32(&p->rng) & 1) {
        const int c = xorshift32(&p->rng) % 3, shift = 8 - 4 * c;
        const int dir = xorshift32(&p->rng) & 1 ? 1 : -1;
        int v;
        *k = 1 + xorshift32(&p->rng) % (STD_NB_PENS - 1);
        v = (p->pens[*k] >> shift & 15) + dir;
        if (v < 0 || v > 15)
            return 0;
        *ste = (p->pens[*k] & ~(15u << shift)) | (unsigned)v << shift;
    } else {
        double sum = 0, r;
        int i;
        for (i = 0; i < p->nb_t; i++)
            sum += p->t[i].alpha * p->st[i].cost;
        r = rand01(&p->rng) * sum;
        for (i = 0; i < p->nb_t - 1; i++) {
            r -= p->t[i].alpha * p->st[i].cost;
            if (r <= 0)
                break;
        }
        *k = 1 + xorshift32(&p->rng) % (STD_NB_PENS - 1);
        *ste = ff_stdither_rgb_to_ste((const float[3]){ p->t[i].rgb[0] / 255.0f,
                                                        p->t[i].rgb[1] / 255.0f,
                                                        p->t[i].rgb[2] / 255.0f });
    }
    return !pen_used(p, *ste);
}

/* How many anneal steps the temperature schedule will run. */
static int planned_iterations(double t0, double tmin, double cool, int cap)
{
    int n = 0;
    double t = t0;

    if (cap < 1)
        cap = 1;
    if (!(cool > 0.0 && cool < 1.0) || !(t0 > tmin))
        return 1;
    while (n < cap && t > tmin) {
        n++;
        t *= cool;
    }
    return n > 0 ? n : 1;
}

static void report_palette(int done, int total)
{
    av_log(NULL, AV_LOG_INFO, "palette=%d/%d\n", done, total);
    fflush(stderr);
}

static void anneal(Opt *p, int *iterations)
{
    const Options *o = p->o;
    uint16_t best_pens[STD_NB_PENS];
    double cur = full_cost(p), best = cur, T = o->sa_t0;
    int iter, accepted = 0, planned, last_pct = -1;

    memcpy(best_pens, p->pens, sizeof(best_pens));
    if (o->sa_t0_auto) {
        double sum = 0;
        int samples = 0;
        for (int s = 0; s < 8; s++) {
            int k, nb;
            uint16_t ste;
            if (!propose(p, &k, &ste))
                continue;
            sum += fabs(trial_delta(p, k, ste, &nb));
            samples++;
        }
        T = samples && sum > 0 ? sum / samples * 4.0 : cur * 0.01;
        if (T < 1e-6)
            T = 1e-3;
    }
    av_log(NULL, AV_LOG_INFO, "anneal: %d targets, T0=%.4g, initial cost %.8g\n",
           p->nb_t, T, cur);
    planned = planned_iterations(T, o->sa_tmin, o->sa_cool, o->sa_iter);

    for (iter = 0; iter < o->sa_iter && T > o->sa_tmin; iter++, T *= o->sa_cool) {
        int k, nb, pct;
        uint16_t ste;
        double delta;

        pct = (int)((iter * 100LL) / planned);
        if (pct != last_pct) {
            last_pct = pct;
            report_palette(iter, planned);
        }
        if (!propose(p, &k, &ste))
            continue;
        delta = trial_delta(p, k, ste, &nb);
        if (delta <= 0 || rand01(&p->rng) < exp(-delta / T)) {
            commit(p, k, ste, nb);
            cur += delta;
            accepted++;
            if (cur < best) {
                best = cur;
                memcpy(best_pens, p->pens, sizeof(best_pens));
            }
        }
        if (iter % 500 == 0)
            av_log(NULL, AV_LOG_VERBOSE, "  iter %6d  T %.4g  cost %.8g  best %.8g\n",
                   iter, T, cur, best);
    }
    report_palette(planned, planned);
    for (int k = 0; k < STD_NB_PENS; k++)
        set_pen(p, k, best_pens[k]);
    av_log(NULL, AV_LOG_INFO, "anneal: %d iterations, %d accepted, best cost %.8g\n",
           iter, accepted, best);
    *iterations = iter;
}

/* Targets: weighted median cut of the cells in metric space, then Lloyd. */

typedef struct Box {
    int start, end;
    double sse;
    int axis;
} Box;

typedef struct CellPt {
    float  m[3];
    float  rgb[3];
    double count;
    double pw;      ///< placement weight count^target_weight_exp
} CellPt;

static const CellPt *sort_pts;
static int sort_axis;

static int cmp_idx(const void *a, const void *b)
{
    const float x = sort_pts[*(const int *)a].m[sort_axis];
    const float y = sort_pts[*(const int *)b].m[sort_axis];
    if (x != y)
        return x < y ? -1 : 1;
    return *(const int *)a - *(const int *)b;
}

static void box_stats(const CellPt *pt, const int *idx, Box *b)
{
    double w = 0, mean[3] = { 0 }, var[3] = { 0 };

    for (int i = b->start; i < b->end; i++) {
        const CellPt *c = &pt[idx[i]];
        w += c->pw;
        for (int a = 0; a < 3; a++)
            mean[a] += c->pw * c->m[a];
    }
    for (int a = 0; a < 3; a++)
        mean[a] /= w;
    for (int i = b->start; i < b->end; i++) {
        const CellPt *c = &pt[idx[i]];
        for (int a = 0; a < 3; a++)
            var[a] += c->pw * (c->m[a] - mean[a]) * (c->m[a] - mean[a]);
    }
    b->axis = var[0] >= var[1] ? (var[0] >= var[2] ? 0 : 2) : (var[1] >= var[2] ? 1 : 2);
    b->sse  = b->end - b->start > 1 ? var[0] + var[1] + var[2] : -1;
}

static int build_targets(Opt *p, const CellPt *pt, int nb_pt, int k_param)
{
    const int K = k_param <= 0 || k_param >= nb_pt ? nb_pt : k_param;
    double total = 0;
    int *idx, *assign, nb_box = 1;
    Box *box;
    float (*ctr)[3];

    for (int i = 0; i < nb_pt; i++)
        total += pt[i].count;
    p->t = av_calloc(K, sizeof(*p->t));
    if (!p->t)
        return AVERROR(ENOMEM);
    p->nb_t = K;

    if (K == nb_pt) {
        for (int i = 0; i < nb_pt; i++) {
            memcpy(p->t[i].m, pt[i].m, sizeof(pt[i].m));
            memcpy(p->t[i].rgb, pt[i].rgb, sizeof(pt[i].rgb));
            p->t[i].alpha = pt[i].count / total;
        }
        return 0;
    }

    idx    = av_malloc_array(nb_pt, sizeof(*idx));
    assign = av_malloc_array(nb_pt, sizeof(*assign));
    box    = av_malloc_array(K, sizeof(*box));
    ctr    = av_malloc_array(K, sizeof(*ctr));
    if (!idx || !assign || !box || !ctr) {
        av_free(idx); av_free(assign); av_free(box); av_free(ctr);
        return AVERROR(ENOMEM);
    }
    for (int i = 0; i < nb_pt; i++)
        idx[i] = i;
    box[0] = (Box){ 0, nb_pt };
    box_stats(pt, idx, &box[0]);
    sort_pts = pt;

    while (nb_box < K) {
        int bi = -1;
        double half = 0, acc = 0;
        int split;
        Box *b;

        for (int i = 0; i < nb_box; i++)
            if (box[i].sse > 0 && (bi < 0 || box[i].sse > box[bi].sse))
                bi = i;
        if (bi < 0)
            break;
        b = &box[bi];
        sort_axis = b->axis;
        qsort(idx + b->start, b->end - b->start, sizeof(*idx), cmp_idx);
        for (int i = b->start; i < b->end; i++)
            half += pt[idx[i]].pw;
        half /= 2;
        for (split = b->start; split < b->end - 1; split++) {
            acc += pt[idx[split]].pw;
            if (acc >= half)
                break;
        }
        split = av_clip(split + 1, b->start + 1, b->end - 1);
        box[nb_box] = (Box){ split, b->end };
        b->end = split;
        box_stats(pt, idx, b);
        box_stats(pt, idx, &box[nb_box]);
        nb_box++;
    }

    for (int bi = 0; bi < nb_box; bi++) {
        double w = 0, m[3] = { 0 };
        for (int i = box[bi].start; i < box[bi].end; i++) {
            const CellPt *c = &pt[idx[i]];
            w += c->pw;
            for (int a = 0; a < 3; a++)
                m[a] += c->pw * c->m[a];
        }
        for (int a = 0; a < 3; a++)
            ctr[bi][a] = m[a] / w;
    }

    for (int it = 0; it <= LLOYD_ITERS; it++) {
        double (*sum)[4] = av_calloc(nb_box, sizeof(*sum));
        if (!sum) {
            av_free(idx); av_free(assign); av_free(box); av_free(ctr);
            return AVERROR(ENOMEM);
        }
        for (int i = 0; i < nb_pt; i++) {
            float bd = FLT_MAX;
            for (int c = 0; c < nb_box; c++) {
                const float d = dist_sq(pt[i].m, ctr[c]);
                if (d < bd) {
                    bd = d;
                    assign[i] = c;
                }
            }
            for (int a = 0; a < 3; a++)
                sum[assign[i]][a] += pt[i].pw * pt[i].m[a];
            sum[assign[i]][3] += pt[i].pw;
        }
        if (it < LLOYD_ITERS)
            for (int c = 0; c < nb_box; c++)
                if (sum[c][3] > 0)
                    for (int a = 0; a < 3; a++)
                        ctr[c][a] = sum[c][a] / sum[c][3];
        av_free(sum);
    }

    p->nb_t = nb_box;
    for (int c = 0; c < nb_box; c++) {
        float rgb[3];
        memcpy(p->t[c].m, ctr[c], sizeof(ctr[c]));
        ff_stdither_metric_to_rgb(&p->metric, ctr[c], rgb);
        for (int a = 0; a < 3; a++)
            p->t[c].rgb[a] = rgb[a] * 255.0f;
    }
    for (int i = 0; i < nb_pt; i++)
        p->t[assign[i]].alpha += pt[i].count / total;

    av_free(idx); av_free(assign); av_free(box); av_free(ctr);
    return 0;
}

/* Initial pens: farthest-point hull seeds, greedy weighted fill, Lloyd. */

static uint16_t snap_unused(Opt *p, const float m[3], int upto)
{
    float rgb[3], best_d = FLT_MAX;
    uint16_t ste, best = 0;

    ff_stdither_metric_to_rgb(&p->metric, m, rgb);
    ste = ff_stdither_rgb_to_ste(rgb);
    for (int k = 0; k < upto; k++)
        if (p->pens[k] == ste)
            goto search;
    return ste;
search:
    for (unsigned c = 0; c < 4096; c++) {
        float cm[3], d;
        int used = 0;
        for (int k = 0; k < upto; k++)
            used |= p->pens[k] == c;
        if (used)
            continue;
        ff_stdither_metric_ste(&p->metric, c, cm);
        d = dist_sq(m, cm);
        if (d < best_d) {
            best_d = d;
            best   = c;
        }
    }
    return best;
}

static void init_pens(Opt *p)
{
    float ctr[STD_NB_PENS][3], mean[3] = { 0 };
    float *mind = av_malloc_array(p->nb_t, sizeof(*mind));
    int nb = 0;

    if (!mind)
        return;
    for (int i = 0; i < p->nb_t; i++)
        for (int a = 0; a < 3; a++)
            mean[a] += p->t[i].alpha * p->t[i].m[a];
    for (int i = 0; i < p->nb_t; i++)
        mind[i] = dist_sq(p->t[i].m, mean);

    while (nb < STD_NB_PENS - 1 && nb < p->nb_t) {
        int best = -1;
        double score = -1;
        for (int i = 0; i < p->nb_t; i++) {
            const double s = nb < NB_HULL_SEEDS ? mind[i] : p->t[i].alpha * mind[i];
            if (s > score) {
                score = s;
                best  = i;
            }
        }
        if (score <= 0 && nb)
            break;
        memcpy(ctr[nb++], p->t[best].m, sizeof(ctr[0]));
        for (int i = 0; i < p->nb_t; i++) {
            const float d = dist_sq(p->t[i].m, ctr[nb - 1]);
            mind[i] = nb == 1 ? d : FFMIN(mind[i], d);
        }
    }

    for (int it = 0; it < LLOYD_ITERS && nb > NB_HULL_SEEDS; it++) {
        double sum[STD_NB_PENS][4] = { { 0 } };
        for (int i = 0; i < p->nb_t; i++) {
            int bc = 0;
            for (int c = 1; c < nb; c++)
                if (dist_sq(p->t[i].m, ctr[c]) < dist_sq(p->t[i].m, ctr[bc]))
                    bc = c;
            for (int a = 0; a < 3; a++)
                sum[bc][a] += p->t[i].alpha * p->t[i].m[a];
            sum[bc][3] += p->t[i].alpha;
        }
        for (int c = NB_HULL_SEEDS; c < nb; c++)
            if (sum[c][3] > 0)
                for (int a = 0; a < 3; a++)
                    ctr[c][a] = sum[c][a] / sum[c][3];
    }
    av_free(mind);

    set_pen(p, 0, 0);
    for (int k = 1; k < STD_NB_PENS; k++) {
        float gray[3];
        if (k - 1 >= nb) {
            const float v = powf(k / 15.0f, p->metric.gamma);
            gray[0] = p->metric.y_scale * v;
            gray[1] = gray[2] = 0;
        }
        set_pen(p, k, snap_unused(p, k - 1 < nb ? ctr[k - 1] : gray, k));
    }
}

static void usage(void)
{
    fprintf(stderr,
        "usage: stv-palopt [options] -i scene.sth -o scene.stp\n"
        "\n"
        "  -i FILE                histogram written by the sthist filter\n"
        "  -o FILE                solution for the stdither filter\n"
        "  --continue FILE        start from the pens (and targets) of a solution\n"
        "  --weights-only         keep the pens of --continue, only re-solve weights\n"
        "  --lambda F             blend of per-pixel noise and mix error (0.6)\n"
        "  --gamma F              metric gamma (from the histogram, 1.6)\n"
        "  --y-scale F            metric luma scale (from the histogram, 2)\n"
        "  --targets N            target colors, 0 = every cell (256)\n"
        "  --target-weight-exp F  target placement weight exponent (1)\n"
        "  --pattern 2x2|4x4      final dither pattern (from the histogram)\n"
        "  --sa-pattern 2x2|4x4   pattern used while annealing (2x2)\n"
        "  --nearest N            pens considered per color, 4..16 (8)\n"
        "  --effort fast|normal|thorough\n"
        "                         sa-t0 1.5e-5, 1e-4 or auto (normal)\n"
        "  --sa-t0 F|auto         initial temperature (1e-4)\n"
        "  --sa-cool F            cooling factor (0.9995)\n"
        "  --sa-tmin F            stop temperature (1e-5)\n"
        "  --sa-iter N            maximum iterations (25000)\n"
        "  --seed N               random seed (1)\n"
        "  -v, -q                 more or less logging\n");
    exit(1);
}

static void parse_args(Options *o, int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i], *val = NULL, *eq;
        char name[64];

        if (!strcmp(arg, "-v")) {
            av_log_set_level(AV_LOG_VERBOSE);
            continue;
        }
        if (!strcmp(arg, "-q")) {
            av_log_set_level(AV_LOG_ERROR);
            continue;
        }
        if (!strcmp(arg, "--weights-only")) {
            o->weights_only = 1;
            continue;
        }
        if (!strcmp(arg, "-h") || !strcmp(arg, "--help"))
            usage();
        eq = strchr(arg, '=');
        if (arg[0] == '-' && arg[1] == '-' && eq) {
            snprintf(name, sizeof(name), "%.*s", (int)(eq - arg), arg);
            val = eq + 1;
        } else {
            snprintf(name, sizeof(name), "%s", arg);
            if (i + 1 >= argc)
                usage();
            val = argv[++i];
        }

        if      (!strcmp(name, "-i"))         o->input = val;
        else if (!strcmp(name, "-o"))         o->output = val;
        else if (!strcmp(name, "--continue")) o->cont = val;
        else if (!strcmp(name, "--lambda"))   { o->lambda  = atof(val); o->set_lambda  = 1; }
        else if (!strcmp(name, "--gamma"))    { o->gamma   = atof(val); o->set_gamma   = 1; }
        else if (!strcmp(name, "--y-scale"))  { o->y_scale = atof(val); o->set_y_scale = 1; }
        else if (!strcmp(name, "--targets"))  { o->targets = atoi(val); o->set_targets = 1; }
        else if (!strcmp(name, "--target-weight-exp")) { o->target_weight_exp = atof(val); o->set_twe = 1; }
        else if (!strcmp(name, "--nearest"))  { o->nearest = atoi(val); o->set_nearest = 1; }
        else if (!strcmp(name, "--pattern") || !strcmp(name, "--sa-pattern")) {
            const int pat = ff_stdither_pattern_parse(val);
            if (pat < 0)
                usage();
            if (!strcmp(name, "--pattern")) {
                o->pattern = pat;
                o->set_pattern = 1;
            } else {
                o->sa_pattern = pat;
            }
        } else if (!strcmp(name, "--effort")) {
            o->sa_t0_auto = 0;
            if      (!strcmp(val, "fast"))     o->sa_t0 = 1.5e-5;
            else if (!strcmp(val, "normal"))   o->sa_t0 = 1e-4;
            else if (!strcmp(val, "thorough")) o->sa_t0_auto = 1;
            else usage();
        } else if (!strcmp(name, "--sa-t0")) {
            o->sa_t0_auto = !strcmp(val, "auto");
            o->sa_t0 = atof(val);
        }
        else if (!strcmp(name, "--sa-cool")) o->sa_cool = atof(val);
        else if (!strcmp(name, "--sa-tmin")) o->sa_tmin = atof(val);
        else if (!strcmp(name, "--sa-iter")) o->sa_iter = atoi(val);
        else if (!strcmp(name, "--seed"))    o->seed    = strtoul(val, NULL, 10);
        else usage();
    }
    if (!o->input || !o->output || (o->weights_only && !o->cont))
        usage();
    if (o->sa_cool <= 0 || o->sa_cool >= 1 || o->lambda < 0 || o->lambda > 1 ||
        o->gamma <= 0 || o->y_scale <= 0 || o->nearest < 4 || o->nearest > 16) {
        fprintf(stderr, "stv-palopt: parameter out of range\n");
        exit(1);
    }
}

int main(int argc, char **argv)
{
    Options o = {
        .lambda = STD_DEFAULT_LAMBDA, .gamma = STD_DEFAULT_GAMMA, .y_scale = STD_DEFAULT_Y_SCALE,
        .target_weight_exp = 1.0f, .targets = 256, .nearest = STD_DEFAULT_NEAREST,
        .pattern = STD_PATTERN_2X2, .sa_pattern = STD_PATTERN_2X2,
        .sa_t0 = 1e-4f, .sa_cool = 0.9995f, .sa_tmin = 1e-5f, .sa_iter = 25000, .seed = 1,
    };
    STDHist h;
    STDSolution prev = { 0 }, sol = { 0 };
    STDCellMap map = { 0 };
    CellPt *pt = NULL;
    Opt p = { 0 };
    double e1 = 0, e2 = 0, cost = 0;
    float cell;
    int nb_pt = 0, iterations = 0, reuse_targets = 0, ret = 1;

    av_log_set_level(AV_LOG_INFO);
    parse_args(&o, argc, argv);

    if (ff_stdither_hist_read(o.input, &h, NULL) < 0)
        return 1;
    if (!o.set_gamma)   o.gamma   = h.gamma;
    if (!o.set_y_scale) o.y_scale = h.y_scale;
    if (!o.set_pattern) o.pattern = h.pattern;

    if (o.cont) {
        if (ff_stdither_solution_read(o.cont, &prev, NULL) < 0)
            goto end;
        if (!o.set_lambda)  o.lambda  = prev.lambda;
        if (!o.set_gamma)   o.gamma   = prev.gamma;
        if (!o.set_y_scale) o.y_scale = prev.y_scale;
        if (!o.set_pattern) o.pattern = prev.pattern;
        if (!o.set_nearest) o.nearest = prev.nearest;
        if (!o.set_targets) o.targets = prev.targets_param;
        if (!o.set_twe)     o.target_weight_exp = prev.target_weight_exp;
        reuse_targets = prev.nb_targets && o.targets == prev.targets_param &&
                        o.target_weight_exp == prev.target_weight_exp &&
                        o.gamma == prev.gamma && o.y_scale == prev.y_scale;
    }
    if (o.pattern == STD_PATTERN_4X4 && h.pattern == STD_PATTERN_2X2)
        av_log(NULL, AV_LOG_WARNING, "4x4 pattern on a histogram with 2x2-sized cells: "
               "re-run sthist with pattern=4x4 to use all levels\n");

    p.o = &o;
    ff_stdither_metric_init(&p.metric, o.gamma, o.y_scale);
    p.solver.lambda  = o.lambda;
    p.solver.nearest = o.nearest;
    p.solver.pattern = o.sa_pattern;
    p.rng = o.seed ? o.seed : 1;
    cell = h.cell * o.y_scale / h.y_scale;

    /* Re-map cell centroids into the (possibly changed) metric and merge. */
    pt = av_calloc(FFMAX(h.nb_cells, 1), sizeof(*pt));
    if (!pt || ff_stdither_map_init(&map, h.nb_cells) < 0)
        goto end;
    sol.cell_keys = av_malloc_array(FFMAX(h.nb_cells, 1), sizeof(*sol.cell_keys));
    if (!sol.cell_keys)
        goto end;
    for (int n = 0; n < h.nb_cells; n++) {
        const STDHistCell *c = &h.cells[n];
        float m[3];
        uint32_t key;
        int idx;

        ff_stdither_metric_rgbf(&p.metric, c->rgb, m);
        key = ff_stdither_cell_key(m, cell);
        idx = ff_stdither_map_find(&map, key);
        if (idx < 0) {
            idx = nb_pt++;
            sol.cell_keys[idx] = key;
            if (ff_stdither_map_insert(&map, key, idx) < 0)
                goto end;
        }
        for (int a = 0; a < 3; a++) {
            pt[idx].m[a]   += c->count * m[a];
            pt[idx].rgb[a] += c->count * c->rgb[a];
        }
        pt[idx].count += c->count;
    }
    if (!nb_pt) {
        av_log(NULL, AV_LOG_ERROR, "%s has no cells\n", o.input);
        goto end;
    }
    for (int n = 0; n < nb_pt; n++) {
        for (int a = 0; a < 3; a++) {
            pt[n].m[a]   /= pt[n].count;
            pt[n].rgb[a] /= pt[n].count;
        }
        pt[n].pw = pow(pt[n].count, o.target_weight_exp);
    }

    if (reuse_targets) {
        p.t = av_calloc(prev.nb_targets, sizeof(*p.t));
        if (!p.t)
            goto end;
        p.nb_t = prev.nb_targets;
        for (int i = 0; i < p.nb_t; i++) {
            memcpy(p.t[i].rgb, prev.targets[i].rgb, sizeof(p.t[i].rgb));
            ff_stdither_metric_rgbf(&p.metric, p.t[i].rgb, p.t[i].m);
            p.t[i].alpha = prev.targets[i].alpha;
        }
    } else if (build_targets(&p, pt, nb_pt, o.targets) < 0) {
        goto end;
    }
    p.st       = av_calloc(p.nb_t, sizeof(*p.st));
    p.trial    = av_calloc(p.nb_t, sizeof(*p.trial));
    p.affected = av_calloc(p.nb_t, sizeof(*p.affected));
    if (!p.st || !p.trial || !p.affected)
        goto end;
    av_log(NULL, AV_LOG_INFO, "%s: %d cells, %d targets%s\n", o.input, nb_pt, p.nb_t,
           reuse_targets ? " (from --continue)" : "");

    if (o.cont) {
        for (int k = 0; k < STD_NB_PENS; k++)
            set_pen(&p, k, prev.pens[k]);
        iterations = prev.iterations;
    } else {
        init_pens(&p);
    }
    pin_black(&p);
    if (!o.weights_only) {
        int it;
        anneal(&p, &it);
        iterations += it;
    }
    order_pens(&p);

    /* Final weights at the output pattern. Pens are already ordered. */
    p.solver.pattern = o.pattern;
    sol.targets    = av_calloc(p.nb_t, sizeof(*sol.targets));
    sol.cell_ranks = av_malloc_array(nb_pt, sizeof(*sol.cell_ranks));
    if (!sol.targets || !sol.cell_ranks)
        goto end;
    for (int i = 0; i < p.nb_t; i++) {
        STDTarget *t = &sol.targets[i];
        float te1, te2;
        const float c = ff_stdither_solve(&p.solver, p.t[i].m, t->w, &te1, &te2);
        memcpy(t->rgb, p.t[i].rgb, sizeof(t->rgb));
        t->alpha = p.t[i].alpha;
        cost += t->alpha * c;
        e1   += t->alpha * te1;
        e2   += t->alpha * te2;
    }
    for (int n = 0; n < nb_pt; n++) {
        uint8_t w[STD_NB_PENS];
        float m[3];
        ff_stdither_cell_center(sol.cell_keys[n], cell, m);
        ff_stdither_solve(&p.solver, m, w, NULL, NULL);
        ff_stdither_weights_to_ranks(w, sol.cell_ranks[n]);
    }

    sol.gamma             = o.gamma;
    sol.y_scale           = o.y_scale;
    sol.cell              = cell;
    sol.pattern           = o.pattern;
    sol.lambda            = o.lambda;
    sol.nearest           = o.nearest;
    sol.targets_param     = o.targets;
    sol.target_weight_exp = o.target_weight_exp;
    sol.seed              = o.seed;
    sol.iterations        = iterations;
    sol.cost              = cost;
    sol.e1                = e1;
    sol.e2                = e2;
    memcpy(sol.pens, p.pens, sizeof(sol.pens));
    sol.nb_targets = p.nb_t;
    sol.nb_cells   = nb_pt;
    if (ff_stdither_solution_write(o.output, &sol, NULL) < 0)
        goto end;
    av_log(NULL, AV_LOG_INFO, "%s: cost %.8g (e1 %.6g, e2 %.6g), %s pattern\n",
           o.output, cost, e1, e2, ff_stdither_pattern_name(o.pattern));
    ret = 0;

end:
    ff_stdither_hist_free(&h);
    ff_stdither_solution_free(&prev);
    ff_stdither_solution_free(&sol);
    ff_stdither_map_free(&map);
    av_free(pt);
    av_free(p.t);
    av_free(p.st);
    av_free(p.trial);
    av_free(p.affected);
    return ret;
}
