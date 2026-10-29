/*
 * Atari ST video (STVQ) encoder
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
 * STVQ encoder. Input is PAL8 with at most 16 distinct colors, already
 * dithered. Each frame is cut into 8x8 planar tiles; a persistent codebook is
 * patched by up to cb_per_frame STCR replaces chosen over a lookahead window,
 * and every tile either repeats frame N-2 or references a codebook entry.
 * A change of the color set starts a new palette segment (STPL, full frame).
 */

#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"
#include "libavutil/opt.h"

#include "avcodec.h"
#include "bytestream.h"
#include "codec_internal.h"
#include "encode.h"
#include "stvq.h"
#include "stvqenc.h"

enum { QUALITY_LOW, QUALITY_MEDIUM, QUALITY_HIGH };
enum { EFFORT_FAST, EFFORT_NORMAL, EFFORT_THOROUGH };

static const int quality_cb_per_frame[] = { 32, 64, 128 };
static const int effort_lookahead[]     = { 1, 3, 7 };
/* Zig-zag counts that complete the diagonals u+v <= 4, 5, 6. */
static const int effort_dct_coeffs[]    = { 15, 21, 28 };

typedef struct STVQEncFrame {
    uint8_t    *tiles;
    int         seg;
    STVQPalette pal;
    int64_t     pts, duration;
} STVQEncFrame;

typedef struct STVQEncContext {
    const AVClass *class;

    int   quality, effort;
    int   cb_size, cb_per_frame, cb_random_pct, cb_lookahead;
    int   dct_coeffs, dct_chroma_coeffs, shortlist_all;
    float gamma, dct_alpha, dct_chroma_weight;

    STVQMetric   metric;
    STVQCodebook cb;
    unsigned     tiles_x, tiles_y, tiles_n;

    STVQEncFrame *queue;
    int           nb_queued, queue_size;
    AVFrame      *in;
    int           eof;

    uint32_t    last_pal8[AVPALETTE_COUNT];
    int         have_pal8;
    uint8_t     pen_map[AVPALETTE_COUNT];
    STVQPalette seg_pal;
    int         seg;
    int         last_seg;

    uint8_t     *recon[2];   ///< [0] = frame N-1, [1] = frame N-2
    uint8_t     *recon_work;
    unsigned    *cb_nearest, *cb_dist;
    STVQReplace *reps;
    uint8_t     *stvd;
    int64_t      frame_num;
} STVQEncContext;

static int frame_rate(AVCodecContext *avctx)
{
    AVRational r = avctx->framerate;

    if (r.num <= 0 || r.den <= 0)
        r = av_inv_q(avctx->time_base);
    if (r.num <= 0 || r.den <= 0 || r.num % r.den)
        return 0;
    return r.num / r.den;
}

static av_cold int stvq_encode_init(AVCodecContext *avctx)
{
    STVQEncContext *s = avctx->priv_data;
    int fps = frame_rate(avctx), ret;
    uint8_t *h;

    s->tiles_x = (avctx->width  + 7) / 8;
    s->tiles_y = (avctx->height + 7) / 8;
    s->tiles_n = s->tiles_x * s->tiles_y;
    if (s->tiles_y > STVQ_MAX_TILES_Y) {
        av_log(avctx, AV_LOG_ERROR, "height must not exceed %d\n",
               STVQ_MAX_TILES_Y * 8);
        return AVERROR(EINVAL);
    }
    if (avctx->width > 0xFFFF) {
        av_log(avctx, AV_LOG_ERROR, "width must not exceed 65535\n");
        return AVERROR(EINVAL);
    }
    if (fps < 1 || fps > 255) {
        av_log(avctx, AV_LOG_ERROR,
               "frame rate must be an integer between 1 and 255\n");
        return AVERROR(EINVAL);
    }
    avctx->time_base = (AVRational){ 1, fps };

    if (s->cb_per_frame < 0)
        s->cb_per_frame = quality_cb_per_frame[s->quality];
    if (s->cb_lookahead < 0)
        s->cb_lookahead = effort_lookahead[s->effort];
    if (s->dct_coeffs < 0)
        s->dct_coeffs = effort_dct_coeffs[s->effort];
    if (s->dct_chroma_coeffs < 0)
        s->dct_chroma_coeffs = effort_dct_coeffs[s->effort];
    s->cb_per_frame = FFMIN(s->cb_per_frame, s->cb_size);
    av_log(avctx, AV_LOG_VERBOSE,
           "cb_size=%d cb_per_frame=%d lookahead=%d dct=%d+%d+%d\n",
           s->cb_size, s->cb_per_frame, s->cb_lookahead, s->dct_coeffs,
           s->dct_chroma_coeffs, s->dct_chroma_coeffs);

    ff_stvq_metric_init(&s->metric, s->dct_alpha, s->dct_coeffs,
                        s->dct_chroma_coeffs, s->dct_chroma_weight, s->gamma);
    if ((ret = ff_stvq_codebook_alloc(&s->cb, s->cb_size, s->metric.feat_len)) < 0)
        return ret;

    s->queue_size = s->cb_lookahead + 1;
    s->queue      = av_calloc(s->queue_size, sizeof(*s->queue));
    s->in         = av_frame_alloc();
    s->recon[0]   = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    s->recon[1]   = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    s->recon_work = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    s->cb_nearest = av_calloc(s->tiles_n, sizeof(*s->cb_nearest));
    s->cb_dist    = av_calloc(s->tiles_n, sizeof(*s->cb_dist));
    s->reps       = av_calloc(FFMAX(s->cb_per_frame, 1), sizeof(*s->reps));
    s->stvd       = av_malloc(s->tiles_x * (4 + 2 * s->tiles_y));
    if (!s->queue || !s->in || !s->recon[0] || !s->recon[1] || !s->recon_work ||
        !s->cb_nearest || !s->cb_dist || !s->reps || !s->stvd)
        return AVERROR(ENOMEM);
    for (int i = 0; i < s->queue_size; i++) {
        s->queue[i].tiles = av_malloc(s->tiles_n * STVQ_TILE_SIZE);
        if (!s->queue[i].tiles)
            return AVERROR(ENOMEM);
    }

    avctx->extradata = av_mallocz(STVQ_STHD_SIZE + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!avctx->extradata)
        return AVERROR(ENOMEM);
    avctx->extradata_size = STVQ_STHD_SIZE;
    h = avctx->extradata;
    AV_WB16(h + STVQ_STHD_VERSION,     STVQ_VERSION);
    AV_WB16(h + STVQ_STHD_WIDTH,       avctx->width);
    AV_WB16(h + STVQ_STHD_HEIGHT,      avctx->height);
    h[STVQ_STHD_BLOCK_W] = 8;
    h[STVQ_STHD_BLOCK_H] = 8;
    h[STVQ_STHD_FPS]     = fps;
    AV_WB16(h + STVQ_STHD_CB_ENTRIES,  s->cb_size);
    AV_WB16(h + STVQ_STHD_SAMPLE_RATE, STVQ_SAMPLE_RATE);
    h[STVQ_STHD_CHANNELS] = 1;
    h[STVQ_STHD_BITS]     = 8;

    s->seg      = -1;
    s->last_seg = -1;
    avctx->max_b_frames = 0;
    return 0;
}

/* Map palette indices to pens: the distinct colors in index order. */
static int update_palette(AVCodecContext *avctx, const uint32_t *pal8)
{
    STVQEncContext *s = avctx->priv_data;
    STVQPalette pal = { 0 };

    if (s->have_pal8 && !memcmp(pal8, s->last_pal8, AVPALETTE_SIZE))
        return 0;
    for (int i = 0; i < AVPALETTE_COUNT; i++) {
        uint32_t rgb = pal8[i] & 0xFFFFFF;
        int pen;
        for (pen = 0; pen < pal.nb_colors; pen++)
            if (pal.rgb[pen] == rgb)
                break;
        if (pen == pal.nb_colors) {
            if (pal.nb_colors == 16) {
                av_log(avctx, AV_LOG_ERROR,
                       "frame palette has more than 16 distinct colors\n");
                return AVERROR(EINVAL);
            }
            pal.rgb[pal.nb_colors++] = rgb;
        }
        s->pen_map[i] = pen;
    }
    memcpy(s->last_pal8, pal8, AVPALETTE_SIZE);
    s->have_pal8 = 1;

    if (s->seg >= 0 && pal.nb_colors == s->seg_pal.nb_colors &&
        !memcmp(pal.rgb, s->seg_pal.rgb, sizeof(pal.rgb)))
        return 0;
    for (int i = 0; i < 16; i++)
        pal.ste[i] = ff_stvq_rgb_to_ste(pal.rgb[i]);
    ff_stvq_metric_palette_yuv(&s->metric, &pal);
    s->seg_pal = pal;
    s->seg++;
    return 0;
}

static int queue_frame(AVCodecContext *avctx, const AVFrame *frame)
{
    STVQEncContext *s = avctx->priv_data;
    STVQEncFrame *q = &s->queue[s->nb_queued];
    int w = avctx->width, h = avctx->height, ret;

    if ((ret = update_palette(avctx, (const uint32_t *)frame->data[1])) < 0)
        return ret;

    for (unsigned col = 0; col < s->tiles_x; col++)
        for (unsigned row = 0; row < s->tiles_y; row++) {
            uint8_t pens[64];
            for (int ly = 0; ly < 8; ly++) {
                /* Pad samples extend the nearest covered pixel. */
                int y = FFMIN(row * 8 + ly, h - 1);
                const uint8_t *src = frame->data[0] + y * frame->linesize[0];
                for (int lx = 0; lx < 8; lx++)
                    pens[ly * 8 + lx] = s->pen_map[src[FFMIN(col * 8 + lx, w - 1)]];
            }
            ff_stvq_pack_tile(pens, q->tiles + (col * s->tiles_y + row) * STVQ_TILE_SIZE);
        }
    q->seg      = s->seg;
    q->pal      = s->seg_pal;
    q->pts      = frame->pts;
    q->duration = frame->duration ? frame->duration : 1;
    s->nb_queued++;
    return 0;
}

/*
 * Repeat frame N-2 only if a codebook entry would not be closer to the
 * source, and only if N-2 equals N-1 there; otherwise the even and odd
 * chains diverge and the block flickers at fps/2.
 */
static int tile_can_skip(const STVQEncContext *s, const STVQPalette *pal,
                         const uint8_t *tile, const uint8_t *n2,
                         const uint8_t *n1, unsigned dist_cb)
{
    if (!n2 || (n1 && memcmp(n2, n1, STVQ_TILE_SIZE)))
        return 0;
    return ff_stvq_metric_tile_error(&s->metric, pal, tile, n2) <= dist_cb;
}

static int write_stvd(STVQEncContext *s, const STVQEncFrame *fr,
                      const uint8_t *n2, const uint8_t *n1)
{
    uint8_t *p = s->stvd;

    for (unsigned col = 0; col < s->tiles_x; col++) {
        uint8_t *mask_pos = p;
        uint32_t mask = 0;

        p += 4;
        for (unsigned row = 0; row < s->tiles_y; row++) {
            unsigned ti = col * s->tiles_y + row;
            size_t off = (size_t)ti * STVQ_TILE_SIZE;
            uint8_t *dst = s->recon_work + off;

            if (tile_can_skip(s, &fr->pal, fr->tiles + off, n2 ? n2 + off : NULL,
                              n1 ? n1 + off : NULL, s->cb_dist[ti])) {
                mask |= 1U << (31 - row);
                memcpy(dst, n2 + off, STVQ_TILE_SIZE);
            } else {
                unsigned idx = s->cb_nearest[ti];
                AV_WB16(p, idx);
                p += 2;
                memcpy(dst, s->cb.tiles + idx * STVQ_TILE_SIZE, STVQ_TILE_SIZE);
            }
        }
        AV_WB32(mask_pos, mask);
    }
    return p - s->stvd;
}

static int encode_one(AVCodecContext *avctx, AVPacket *pkt)
{
    STVQEncContext *s = avctx->priv_data;
    STVQEncFrame *fr = &s->queue[0];
    const uint8_t *tiles[256];
    const STVQPalette *pals[256];
    int segs[256];
    const uint8_t *n2 = s->frame_num >= 2 ? s->recon[1] : NULL;
    const uint8_t *n1 = s->frame_num >= 1 ? s->recon[0] : NULL;
    int emit_stpl = 0, nrep = 0, stvd_size, size, ret;
    int win_n = FFMIN(s->nb_queued, s->cb_lookahead + 1);
    uint8_t *p, *tmp;

    if (s->frame_num > 0xFFFF) {
        av_log(avctx, AV_LOG_ERROR, "more than 65535 frames\n");
        return AVERROR(EINVAL);
    }

    if (fr->seg != s->last_seg) {
        emit_stpl = 1;
        if (s->frame_num > 0)
            ff_stvq_codebook_on_palette_change(&s->cb);
        ff_stvq_codebook_recompute_feats(&s->cb, &s->metric, &fr->pal);
        n2 = n1 = NULL;
        s->last_seg = fr->seg;
    }

    for (int i = 0; i < win_n; i++) {
        tiles[i] = s->queue[i].tiles;
        pals[i]  = &s->queue[i].pal;
        segs[i]  = s->queue[i].seg;
    }
    if (s->cb_per_frame) {
        nrep = ff_stvq_codebook_select(&s->cb, &s->metric, tiles, segs, pals,
                                       win_n, s->frame_num, s->tiles_n,
                                       s->cb_per_frame, s->cb_random_pct,
                                       win_n - 1, n2, n1, s->shortlist_all,
                                       s->reps, s->cb_nearest, s->cb_dist);
        if (nrep < 0)
            return nrep;
    } else {
        for (unsigned t = 0; t < s->tiles_n; t++)
            s->cb_nearest[t] = ff_stvq_codebook_nearest(&s->cb, &s->metric, &fr->pal,
                                                        fr->tiles + t * STVQ_TILE_SIZE,
                                                        &s->cb_dist[t]);
    }

    stvd_size = write_stvd(s, fr, n2, n1);
    size = (emit_stpl ? 8 + STVQ_STPL_SIZE : 0) +
           (nrep ? 8 + nrep * STVQ_STCR_ENTRY_SIZE : 0) + 8 + stvd_size;
    if ((ret = ff_get_encode_buffer(avctx, pkt, size, 0)) < 0)
        return ret;
    p = pkt->data;
    if (emit_stpl) {
        bytestream_put_be32(&p, STVQ_TAG_STPL);
        bytestream_put_be32(&p, STVQ_STPL_SIZE);
        for (int i = 0; i < 16; i++)
            bytestream_put_be16(&p, fr->pal.ste[i]);
    }
    if (nrep) {
        bytestream_put_be32(&p, STVQ_TAG_STCR);
        bytestream_put_be32(&p, nrep * STVQ_STCR_ENTRY_SIZE);
        for (int i = 0; i < nrep; i++) {
            bytestream_put_be16(&p, s->reps[i].index);
            bytestream_put_buffer(&p, s->reps[i].tile, STVQ_TILE_SIZE);
        }
    }
    bytestream_put_be32(&p, STVQ_TAG_STVD);
    bytestream_put_be32(&p, stvd_size);
    bytestream_put_buffer(&p, s->stvd, stvd_size);

    pkt->pts = pkt->dts = fr->pts;
    pkt->duration = fr->duration;
    if (!s->frame_num)
        pkt->flags |= AV_PKT_FLAG_KEY;

    tmp           = s->recon[1];
    s->recon[1]   = s->recon[0];
    s->recon[0]   = s->recon_work;
    s->recon_work = tmp;

    tmp = fr->tiles;
    memmove(&s->queue[0], &s->queue[1], (s->nb_queued - 1) * sizeof(*s->queue));
    s->queue[--s->nb_queued].tiles = tmp;
    s->frame_num++;
    return 0;
}

static int stvq_receive_packet(AVCodecContext *avctx, AVPacket *pkt)
{
    STVQEncContext *s = avctx->priv_data;
    int ret;

    while (!s->eof && s->nb_queued < s->queue_size) {
        ret = ff_encode_get_frame(avctx, s->in);
        if (ret == AVERROR_EOF) {
            s->eof = 1;
            break;
        }
        if (ret < 0)
            return ret;
        ret = queue_frame(avctx, s->in);
        av_frame_unref(s->in);
        if (ret < 0)
            return ret;
    }
    if (!s->nb_queued)
        return AVERROR_EOF;
    return encode_one(avctx, pkt);
}

static av_cold int stvq_encode_end(AVCodecContext *avctx)
{
    STVQEncContext *s = avctx->priv_data;

    ff_stvq_codebook_free(&s->cb);
    if (s->queue)
        for (int i = 0; i < s->queue_size; i++)
            av_freep(&s->queue[i].tiles);
    av_freep(&s->queue);
    av_frame_free(&s->in);
    av_freep(&s->recon[0]);
    av_freep(&s->recon[1]);
    av_freep(&s->recon_work);
    av_freep(&s->cb_nearest);
    av_freep(&s->cb_dist);
    av_freep(&s->reps);
    av_freep(&s->stvd);
    return 0;
}

#define OFFSET(x) offsetof(STVQEncContext, x)
#define VE AV_OPT_FLAG_VIDEO_PARAM | AV_OPT_FLAG_ENCODING_PARAM
static const AVOption options[] = {
    { "quality", "Codebook replaces per frame preset", OFFSET(quality), AV_OPT_TYPE_INT, { .i64 = QUALITY_HIGH }, QUALITY_LOW, QUALITY_HIGH, VE, .unit = "quality" },
        { "low",    "32 replaces (suited to 8 MHz machines)", 0, AV_OPT_TYPE_CONST, { .i64 = QUALITY_LOW },    0, 0, VE, .unit = "quality" },
        { "medium", "64 replaces",  0, AV_OPT_TYPE_CONST, { .i64 = QUALITY_MEDIUM }, 0, 0, VE, .unit = "quality" },
        { "high",   "128 replaces", 0, AV_OPT_TYPE_CONST, { .i64 = QUALITY_HIGH },   0, 0, VE, .unit = "quality" },
    { "effort", "Lookahead and metric precision preset", OFFSET(effort), AV_OPT_TYPE_INT, { .i64 = EFFORT_THOROUGH }, EFFORT_FAST, EFFORT_THOROUGH, VE, .unit = "effort" },
        { "fast",     "lookahead 1, 15 DCT coefficients", 0, AV_OPT_TYPE_CONST, { .i64 = EFFORT_FAST },     0, 0, VE, .unit = "effort" },
        { "normal",   "lookahead 3, 21 DCT coefficients", 0, AV_OPT_TYPE_CONST, { .i64 = EFFORT_NORMAL },   0, 0, VE, .unit = "effort" },
        { "thorough", "lookahead 7, 28 DCT coefficients", 0, AV_OPT_TYPE_CONST, { .i64 = EFFORT_THOROUGH }, 0, 0, VE, .unit = "effort" },
    { "cb_size",           "Codebook entries",                         OFFSET(cb_size),           AV_OPT_TYPE_INT,   { .i64 = 2048 }, 1, 65535, VE },
    { "cb_per_frame",      "Codebook replaces per frame (-1 = quality preset)", OFFSET(cb_per_frame), AV_OPT_TYPE_INT, { .i64 = -1 }, -1, 65535, VE },
    { "cb_random_pct",     "Random shortlist candidates, percent of replaces", OFFSET(cb_random_pct), AV_OPT_TYPE_INT, { .i64 = 25 }, 0, 100, VE },
    { "cb_lookahead",      "Lookahead frames (-1 = effort preset)",    OFFSET(cb_lookahead),      AV_OPT_TYPE_INT,   { .i64 = -1 }, -1, 255, VE },
    { "cb_shortlist_all",  "Consider every window block as a candidate", OFFSET(shortlist_all),   AV_OPT_TYPE_BOOL,  { .i64 = 0 }, 0, 1, VE },
    { "dct_coeffs",        "Luma DCT coefficients (-1 = effort preset)", OFFSET(dct_coeffs),      AV_OPT_TYPE_INT,   { .i64 = -1 }, -1, 64, VE },
    { "dct_chroma_coeffs", "Chroma DCT coefficients per plane (-1 = effort preset)", OFFSET(dct_chroma_coeffs), AV_OPT_TYPE_INT, { .i64 = -1 }, -1, 64, VE },
    { "dct_alpha",         "DCT frequency weight falloff",             OFFSET(dct_alpha),         AV_OPT_TYPE_FLOAT, { .dbl = 0.2 }, 0, 100, VE },
    { "dct_chroma_weight", "Chroma error weight (0 = luma only)",      OFFSET(dct_chroma_weight), AV_OPT_TYPE_FLOAT, { .dbl = 0.25 }, 0, 100, VE },
    { "gamma",             "Metric color gamma",                       OFFSET(gamma),             AV_OPT_TYPE_FLOAT, { .dbl = 0.77 }, 0.01, 10, VE },
    { NULL },
};

static const AVClass stvq_class = {
    .class_name = "stvq",
    .item_name  = av_default_item_name,
    .option     = options,
    .version    = LIBAVUTIL_VERSION_INT,
};

const FFCodec ff_stvq_encoder = {
    .p.name         = "stvq",
    CODEC_LONG_NAME("Atari ST video (STVQ)"),
    .p.type         = AVMEDIA_TYPE_VIDEO,
    .p.id           = AV_CODEC_ID_STVQ,
    .p.capabilities = AV_CODEC_CAP_DR1 | AV_CODEC_CAP_DELAY,
    .priv_data_size = sizeof(STVQEncContext),
    .p.priv_class   = &stvq_class,
    .init           = stvq_encode_init,
    FF_CODEC_RECEIVE_PACKET_CB(stvq_receive_packet),
    .close          = stvq_encode_end,
    CODEC_PIXFMTS(AV_PIX_FMT_PAL8),
    .caps_internal  = FF_CODEC_CAP_INIT_CLEANUP,
};
