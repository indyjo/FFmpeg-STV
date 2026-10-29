/*
 * Atari STe dithering histogram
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
 * Accumulate a metric-space color histogram for stv-palopt, passing frames
 * through unchanged.
 */

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "avfilter.h"
#include "filters.h"
#include "stdither.h"
#include "video.h"

typedef struct CellAcc {
    uint32_t key;
    uint64_t count;
    uint64_t sum[3];
} CellAcc;

typedef struct STHistContext {
    const AVClass *class;
    char  *file;
    int    pattern;
    float  cell;
    float  gamma;
    float  y_scale;

    STDMetric  metric;
    STDCellMap map;
    CellAcc   *acc;
    int        nb_acc;
    int64_t    frames;
    int64_t    pixels;
} STHistContext;

#define OFFSET(x) offsetof(STHistContext, x)
#define FLAGS AV_OPT_FLAG_FILTERING_PARAM | AV_OPT_FLAG_VIDEO_PARAM
static const AVOption sthist_options[] = {
    { "file",    "histogram file to write", OFFSET(file), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { "pattern", "dither pattern the cell size is matched to", OFFSET(pattern), AV_OPT_TYPE_INT, { .i64 = STD_PATTERN_2X2 }, 0, 1, FLAGS, .unit = "pattern" },
        { "2x2", "2x2 Bayer", 0, AV_OPT_TYPE_CONST, { .i64 = STD_PATTERN_2X2 }, 0, 0, FLAGS, .unit = "pattern" },
        { "4x4", "4x4 Bayer", 0, AV_OPT_TYPE_CONST, { .i64 = STD_PATTERN_4X4 }, 0, 0, FLAGS, .unit = "pattern" },
    { "cell",    "cell size in metric units (0 = derive from pattern)", OFFSET(cell), AV_OPT_TYPE_FLOAT, { .dbl = 0 }, 0, 1, FLAGS },
    { "gamma",   "metric gamma", OFFSET(gamma), AV_OPT_TYPE_FLOAT, { .dbl = STD_DEFAULT_GAMMA }, 0.1, 10, FLAGS },
    { "y_scale", "metric luma scale", OFFSET(y_scale), AV_OPT_TYPE_FLOAT, { .dbl = STD_DEFAULT_Y_SCALE }, 0.01, 100, FLAGS },
    { NULL }
};

AVFILTER_DEFINE_CLASS(sthist);

static av_cold int init(AVFilterContext *ctx)
{
    STHistContext *s = ctx->priv;

    if (!s->file || !*s->file) {
        av_log(ctx, AV_LOG_ERROR, "the file option is required\n");
        return AVERROR(EINVAL);
    }
    if (!s->cell)
        s->cell = ff_stdither_default_cell(s->y_scale, s->pattern);
    ff_stdither_metric_init(&s->metric, s->gamma, s->y_scale);
    return ff_stdither_map_init(&s->map, 4096);
}

static int add_pixel(STHistContext *s, int r, int g, int b)
{
    float m[3];
    uint32_t key;
    int idx;

    ff_stdither_metric_rgb8(&s->metric, r, g, b, m);
    key = ff_stdither_cell_key(m, s->cell);
    idx = ff_stdither_map_find(&s->map, key);
    if (idx < 0) {
        int ret;
        if (!av_dynarray2_add((void **)&s->acc, &s->nb_acc, sizeof(*s->acc), NULL))
            return AVERROR(ENOMEM);
        idx = s->nb_acc - 1;
        memset(&s->acc[idx], 0, sizeof(*s->acc));
        s->acc[idx].key = key;
        if ((ret = ff_stdither_map_insert(&s->map, key, idx)) < 0)
            return ret;
    }
    s->acc[idx].count++;
    s->acc[idx].sum[0] += r;
    s->acc[idx].sum[1] += g;
    s->acc[idx].sum[2] += b;
    return 0;
}

static int filter_frame(AVFilterLink *inlink, AVFrame *in)
{
    AVFilterContext *ctx = inlink->dst;
    STHistContext *s = ctx->priv;

    for (int y = 0; y < in->height; y++) {
        const uint8_t *gp = in->data[0] + y * in->linesize[0];
        const uint8_t *bp = in->data[1] + y * in->linesize[1];
        const uint8_t *rp = in->data[2] + y * in->linesize[2];
        for (int x = 0; x < in->width; x++) {
            int ret = add_pixel(s, rp[x], gp[x], bp[x]);
            if (ret < 0) {
                av_frame_free(&in);
                return ret;
            }
        }
    }
    s->frames++;
    s->pixels += (int64_t)in->width * in->height;
    return ff_filter_frame(ctx->outputs[0], in);
}

static int cmp_acc(const void *a, const void *b)
{
    const CellAcc *x = a, *y = b;
    return (x->key > y->key) - (x->key < y->key);
}

static av_cold void uninit(AVFilterContext *ctx)
{
    STHistContext *s = ctx->priv;

    if (s->frames) {
        STDHist h = {
            .gamma   = s->gamma,
            .y_scale = s->y_scale,
            .cell    = s->cell,
            .pattern = s->pattern,
            .frames  = s->frames,
            .pixels  = s->pixels,
        };

        qsort(s->acc, s->nb_acc, sizeof(*s->acc), cmp_acc);
        h.cells = av_calloc(s->nb_acc, sizeof(*h.cells));
        if (h.cells) {
            h.nb_cells = s->nb_acc;
            for (int n = 0; n < s->nb_acc; n++) {
                const CellAcc *a = &s->acc[n];
                h.cells[n].key   = a->key;
                h.cells[n].count = a->count;
                for (int c = 0; c < 3; c++)
                    h.cells[n].rgb[c] = (double)a->sum[c] / a->count;
            }
            if (ff_stdither_hist_write(s->file, &h, ctx) >= 0)
                av_log(ctx, AV_LOG_VERBOSE, "%d cells from %"PRId64" frames written to %s\n",
                       h.nb_cells, s->frames, s->file);
            ff_stdither_hist_free(&h);
        } else {
            av_log(ctx, AV_LOG_ERROR, "out of memory writing %s\n", s->file);
        }
    }
    ff_stdither_map_free(&s->map);
    av_freep(&s->acc);
}

static const AVFilterPad sthist_inputs[] = {
    {
        .name         = "default",
        .type         = AVMEDIA_TYPE_VIDEO,
        .filter_frame = filter_frame,
    },
};

const FFFilter ff_vf_sthist = {
    .p.name        = "sthist",
    .p.description = NULL_IF_CONFIG_SMALL("Collect an Atari STe dithering histogram."),
    .p.priv_class  = &sthist_class,
    .p.flags       = AVFILTER_FLAG_METADATA_ONLY,
    .priv_size     = sizeof(STHistContext),
    .init          = init,
    .uninit        = uninit,
    FILTER_INPUTS(sthist_inputs),
    FILTER_OUTPUTS(ff_video_default_filterpad),
    FILTER_PIXFMTS(AV_PIX_FMT_GBRP),
};
