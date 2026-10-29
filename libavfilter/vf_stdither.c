/*
 * Atari STe Bayer pattern dithering with an optimized palette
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
 * Map gbrp to 16-color pal8 using the pens and per-cell weight rows of an
 * stv-palopt solution file.
 */

#include <string.h>

#include "libavutil/mem.h"
#include "libavutil/opt.h"
#include "avfilter.h"
#include "filters.h"
#include "formats.h"
#include "stdither.h"
#include "video.h"

typedef struct STDitherContext {
    const AVClass *class;
    char *file;

    STDSolution sol;
    STDMetric   metric;
    STDSolver   solver;
    STDCellMap  map;
    uint8_t   (*ranks)[STD_WEIGHT_SUM];
    int         nb_ranks;
    uint32_t    pal[AVPALETTE_COUNT];
} STDitherContext;

#define OFFSET(x) offsetof(STDitherContext, x)
#define FLAGS AV_OPT_FLAG_FILTERING_PARAM | AV_OPT_FLAG_VIDEO_PARAM
static const AVOption stdither_options[] = {
    { "file", "solution file written by stv-palopt", OFFSET(file), AV_OPT_TYPE_STRING, { .str = NULL }, 0, 0, FLAGS },
    { NULL }
};

AVFILTER_DEFINE_CLASS(stdither);

static av_cold int init(AVFilterContext *ctx)
{
    STDitherContext *s = ctx->priv;
    int ret;

    if (!s->file || !*s->file) {
        av_log(ctx, AV_LOG_ERROR, "the file option is required\n");
        return AVERROR(EINVAL);
    }
    if ((ret = ff_stdither_solution_read(s->file, &s->sol, ctx)) < 0)
        return ret;

    ff_stdither_metric_init(&s->metric, s->sol.gamma, s->sol.y_scale);
    s->solver.pattern = s->sol.pattern;
    s->solver.lambda  = s->sol.lambda;
    s->solver.nearest = s->sol.nearest;
    for (int k = 0; k < STD_NB_PENS; k++)
        ff_stdither_metric_ste(&s->metric, s->sol.pens[k], s->solver.pen[k]);
    for (int i = 0; i < AVPALETTE_COUNT; i++)
        s->pal[i] = ff_stdither_ste_to_rgb32(s->sol.pens[i < STD_NB_PENS ? i : 0]);

    s->ranks = av_malloc_array(FFMAX(s->sol.nb_cells, 1), sizeof(*s->ranks));
    if (!s->ranks)
        return AVERROR(ENOMEM);
    memcpy(s->ranks, s->sol.cell_ranks, s->sol.nb_cells * sizeof(*s->ranks));
    s->nb_ranks = s->sol.nb_cells;
    if ((ret = ff_stdither_map_init(&s->map, s->sol.nb_cells)) < 0)
        return ret;
    for (int n = 0; n < s->sol.nb_cells; n++)
        if ((ret = ff_stdither_map_insert(&s->map, s->sol.cell_keys[n], n)) < 0)
            return ret;
    return 0;
}

static int query_formats(const AVFilterContext *ctx,
                         AVFilterFormatsConfig **cfg_in,
                         AVFilterFormatsConfig **cfg_out)
{
    static const enum AVPixelFormat in_fmts[]  = { AV_PIX_FMT_GBRP, AV_PIX_FMT_NONE };
    static const enum AVPixelFormat out_fmts[] = { AV_PIX_FMT_PAL8, AV_PIX_FMT_NONE };
    int ret = ff_formats_ref(ff_make_pixel_format_list(in_fmts), &cfg_in[0]->formats);

    if (ret < 0)
        return ret;
    return ff_formats_ref(ff_make_pixel_format_list(out_fmts), &cfg_out[0]->formats);
}

/* Cells the optimizer never saw are solved at their center, as it does. */
static int lookup(AVFilterContext *ctx, uint32_t key)
{
    STDitherContext *s = ctx->priv;
    int idx = ff_stdither_map_find(&s->map, key);
    uint8_t w[STD_NB_PENS];
    float t[3];
    void *tmp;
    int ret;

    if (idx >= 0)
        return idx;
    tmp = av_realloc_array(s->ranks, s->nb_ranks + 1, sizeof(*s->ranks));
    if (!tmp)
        return AVERROR(ENOMEM);
    s->ranks = tmp;
    idx = s->nb_ranks++;
    ff_stdither_cell_center(key, s->sol.cell, t);
    ff_stdither_solve(&s->solver, t, w, NULL, NULL);
    ff_stdither_weights_to_ranks(w, s->ranks[idx]);
    if ((ret = ff_stdither_map_insert(&s->map, key, idx)) < 0)
        return ret;
    return idx;
}

static int filter_frame(AVFilterLink *inlink, AVFrame *in)
{
    AVFilterContext *ctx = inlink->dst;
    STDitherContext *s = ctx->priv;
    AVFilterLink *outlink = ctx->outputs[0];
    const int nb_before = s->nb_ranks;
    AVFrame *out = ff_get_video_buffer(outlink, outlink->w, outlink->h);
    int ret = 0;

    if (!out) {
        av_frame_free(&in);
        return AVERROR(ENOMEM);
    }
    av_frame_copy_props(out, in);

    for (int y = 0; y < in->height; y++) {
        const uint8_t *gp = in->data[0] + y * in->linesize[0];
        const uint8_t *bp = in->data[1] + y * in->linesize[1];
        const uint8_t *rp = in->data[2] + y * in->linesize[2];
        uint8_t *dst = out->data[0] + y * out->linesize[0];
        for (int x = 0; x < in->width; x++) {
            float m[3];
            int idx;

            ff_stdither_metric_rgb8(&s->metric, rp[x], gp[x], bp[x], m);
            idx = lookup(ctx, ff_stdither_cell_key(m, s->sol.cell));
            if (idx < 0) {
                ret = idx;
                goto end;
            }
            dst[x] = s->ranks[idx][ff_stdither_rank(s->sol.pattern, x, y)];
        }
    }
    memcpy(out->data[1], s->pal, AVPALETTE_SIZE);
    if (s->nb_ranks > nb_before)
        av_log(ctx, AV_LOG_DEBUG, "solved %d cells missing from %s\n",
               s->nb_ranks - nb_before, s->file);

end:
    av_frame_free(&in);
    if (ret < 0) {
        av_frame_free(&out);
        return ret;
    }
    return ff_filter_frame(outlink, out);
}

static av_cold void uninit(AVFilterContext *ctx)
{
    STDitherContext *s = ctx->priv;

    if (s->nb_ranks > s->sol.nb_cells)
        av_log(ctx, AV_LOG_VERBOSE, "%d cells were not in %s and were solved on the fly\n",
               s->nb_ranks - s->sol.nb_cells, s->file);
    ff_stdither_solution_free(&s->sol);
    ff_stdither_map_free(&s->map);
    av_freep(&s->ranks);
}

static const AVFilterPad stdither_inputs[] = {
    {
        .name         = "default",
        .type         = AVMEDIA_TYPE_VIDEO,
        .filter_frame = filter_frame,
    },
};

const FFFilter ff_vf_stdither = {
    .p.name        = "stdither",
    .p.description = NULL_IF_CONFIG_SMALL("Dither to an optimized Atari STe palette."),
    .p.priv_class  = &stdither_class,
    .priv_size     = sizeof(STDitherContext),
    .init          = init,
    .uninit        = uninit,
    FILTER_INPUTS(stdither_inputs),
    FILTER_OUTPUTS(ff_video_default_filterpad),
    FILTER_QUERY_FUNC2(query_formats),
};
