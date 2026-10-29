/*
 * Atari ST video (STVQ) decoder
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
 * STVQ decoder: 8x8 planar tiles from a codebook patched by STCR chunks,
 * with per-column skip masks referencing frame N-2.
 */

#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"

#include "avcodec.h"
#include "bytestream.h"
#include "codec_internal.h"
#include "decode.h"
#include "stvq.h"

typedef struct STVQDecContext {
    unsigned cb_entries;
    unsigned tiles_x, tiles_y, tiles_n;
    uint8_t *codebook;
    uint8_t *tiles[2];  ///< [0] = frame N-1, [1] = frame N-2
    uint8_t *work;
    uint32_t pal[16];
} STVQDecContext;

static av_cold int stvq_decode_init(AVCodecContext *avctx)
{
    STVQDecContext *s = avctx->priv_data;

    avctx->pix_fmt = AV_PIX_FMT_PAL8;
    if (!avctx->width || !avctx->height)
        return AVERROR_INVALIDDATA;

    s->tiles_x = (avctx->width  + 7) / 8;
    s->tiles_y = (avctx->height + 7) / 8;
    if (s->tiles_y > STVQ_MAX_TILES_Y) {
        av_log(avctx, AV_LOG_ERROR, "height %d exceeds %d\n",
               avctx->height, STVQ_MAX_TILES_Y * 8);
        return AVERROR_INVALIDDATA;
    }
    s->tiles_n = s->tiles_x * s->tiles_y;

    if (avctx->extradata_size >= STVQ_STHD_SIZE)
        s->cb_entries = AV_RB16(avctx->extradata + STVQ_STHD_CB_ENTRIES);
    else
        s->cb_entries = 65536;
    if (!s->cb_entries)
        return AVERROR_INVALIDDATA;

    s->codebook = av_calloc(s->cb_entries, STVQ_TILE_SIZE);
    s->tiles[0] = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    s->tiles[1] = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    s->work     = av_calloc(s->tiles_n, STVQ_TILE_SIZE);
    if (!s->codebook || !s->tiles[0] || !s->tiles[1] || !s->work)
        return AVERROR(ENOMEM);

    for (int i = 0; i < 16; i++)
        s->pal[i] = 0xFFU << 24;
    return 0;
}

static int decode_stpl(STVQDecContext *s, GetByteContext *gb, unsigned size)
{
    if (size != STVQ_STPL_SIZE)
        return AVERROR_INVALIDDATA;
    for (int i = 0; i < 16; i++)
        s->pal[i] = ff_stvq_ste_to_argb(bytestream2_get_be16u(gb));
    return 0;
}

static int decode_stcr(STVQDecContext *s, GetByteContext *gb, unsigned size)
{
    if (size % STVQ_STCR_ENTRY_SIZE)
        return AVERROR_INVALIDDATA;
    for (unsigned i = 0; i < size / STVQ_STCR_ENTRY_SIZE; i++) {
        unsigned idx = bytestream2_get_be16u(gb);
        if (idx >= s->cb_entries)
            return AVERROR_INVALIDDATA;
        bytestream2_get_bufferu(gb, s->codebook + idx * STVQ_TILE_SIZE,
                                STVQ_TILE_SIZE);
    }
    return 0;
}

static int decode_stvd(STVQDecContext *s, GetByteContext *gb, unsigned size)
{
    GetByteContext g;

    bytestream2_init(&g, gb->buffer, size);
    for (unsigned col = 0; col < s->tiles_x; col++) {
        size_t off = (size_t)col * s->tiles_y * STVQ_TILE_SIZE;
        uint8_t *dst = s->work + off;
        const uint8_t *n2 = s->tiles[1] + off;
        uint32_t mask;

        if (bytestream2_get_bytes_left(&g) < 4)
            return AVERROR_INVALIDDATA;
        mask = bytestream2_get_be32u(&g);
        for (unsigned row = 0; row < s->tiles_y; row++, mask <<= 1) {
            uint8_t *t = dst + row * STVQ_TILE_SIZE;
            if (mask & 0x80000000U) {
                memcpy(t, n2 + row * STVQ_TILE_SIZE, STVQ_TILE_SIZE);
            } else {
                unsigned idx;
                if (bytestream2_get_bytes_left(&g) < 2)
                    return AVERROR_INVALIDDATA;
                idx = bytestream2_get_be16u(&g);
                if (idx >= s->cb_entries)
                    return AVERROR_INVALIDDATA;
                memcpy(t, s->codebook + idx * STVQ_TILE_SIZE, STVQ_TILE_SIZE);
            }
        }
    }
    bytestream2_skipu(gb, size);
    return 0;
}

static int stvq_decode_frame(AVCodecContext *avctx, AVFrame *frame,
                             int *got_frame, AVPacket *avpkt)
{
    STVQDecContext *s = avctx->priv_data;
    GetByteContext gb;
    int got_stvd = 0, ret;
    uint8_t *tmp;

    bytestream2_init(&gb, avpkt->data, avpkt->size);
    while (bytestream2_get_bytes_left(&gb) >= 8) {
        uint32_t tag  = bytestream2_get_be32u(&gb);
        uint32_t size = bytestream2_get_be32u(&gb);

        if (size > bytestream2_get_bytes_left(&gb))
            return AVERROR_INVALIDDATA;
        switch (tag) {
        case STVQ_TAG_STPL: ret = decode_stpl(s, &gb, size); break;
        case STVQ_TAG_STCR: ret = decode_stcr(s, &gb, size); break;
        case STVQ_TAG_STVD:
            if (got_stvd)
                return AVERROR_INVALIDDATA;
            ret = decode_stvd(s, &gb, size);
            got_stvd = 1;
            break;
        default:
            bytestream2_skipu(&gb, size);
            ret = 0;
        }
        if (ret < 0)
            return ret;
        if (size & 1)
            bytestream2_skip(&gb, 1);
    }
    if (!got_stvd) {
        av_log(avctx, AV_LOG_ERROR, "packet without STVD\n");
        return AVERROR_INVALIDDATA;
    }

    tmp         = s->tiles[1];
    s->tiles[1] = s->tiles[0];
    s->tiles[0] = s->work;
    s->work     = tmp;

    if ((ret = ff_get_buffer(avctx, frame, 0)) < 0)
        return ret;

    for (unsigned col = 0; col < s->tiles_x; col++) {
        for (unsigned row = 0; row < s->tiles_y; row++) {
            const uint8_t *tile = s->tiles[0] +
                ((size_t)col * s->tiles_y + row) * STVQ_TILE_SIZE;
            int w = FFMIN(8, avctx->width  - (int)col * 8);
            int h = FFMIN(8, avctx->height - (int)row * 8);
            uint8_t pens[64];

            ff_stvq_unpack_tile(tile, pens);
            for (int y = 0; y < h; y++)
                memcpy(frame->data[0] + (row * 8 + y) * frame->linesize[0] + col * 8,
                       pens + y * 8, w);
        }
    }
    memset(frame->data[1], 0, AVPALETTE_SIZE);
    memcpy(frame->data[1], s->pal, sizeof(s->pal));

    frame->pict_type = avpkt->flags & AV_PKT_FLAG_KEY ? AV_PICTURE_TYPE_I
                                                      : AV_PICTURE_TYPE_P;
    if (avpkt->flags & AV_PKT_FLAG_KEY)
        frame->flags |= AV_FRAME_FLAG_KEY;
    *got_frame = 1;
    return avpkt->size;
}

static void stvq_decode_flush(AVCodecContext *avctx)
{
    STVQDecContext *s = avctx->priv_data;

    memset(s->codebook, 0, (size_t)s->cb_entries * STVQ_TILE_SIZE);
    memset(s->tiles[0], 0, (size_t)s->tiles_n * STVQ_TILE_SIZE);
    memset(s->tiles[1], 0, (size_t)s->tiles_n * STVQ_TILE_SIZE);
}

static av_cold int stvq_decode_end(AVCodecContext *avctx)
{
    STVQDecContext *s = avctx->priv_data;

    av_freep(&s->codebook);
    av_freep(&s->tiles[0]);
    av_freep(&s->tiles[1]);
    av_freep(&s->work);
    return 0;
}

const FFCodec ff_stvq_decoder = {
    .p.name         = "stvq",
    CODEC_LONG_NAME("Atari ST video (STVQ)"),
    .p.type         = AVMEDIA_TYPE_VIDEO,
    .p.id           = AV_CODEC_ID_STVQ,
    .priv_data_size = sizeof(STVQDecContext),
    .init           = stvq_decode_init,
    FF_CODEC_DECODE_CB(stvq_decode_frame),
    .flush          = stvq_decode_flush,
    .close          = stvq_decode_end,
    .p.capabilities = AV_CODEC_CAP_DR1,
    .caps_internal  = FF_CODEC_CAP_INIT_CLEANUP,
};
