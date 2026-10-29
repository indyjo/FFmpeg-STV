/*
 * Atari ST video (FORM STVQ) demuxer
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

#include "libavutil/channel_layout.h"
#include "libavutil/intreadwrite.h"
#include "libavutil/mem.h"
#include "libavcodec/stvq.h"
#include "avformat.h"
#include "avio_internal.h"
#include "demux.h"
#include "internal.h"

typedef struct STVDemuxContext {
    uint8_t  stpl[STVQ_STPL_SIZE];
    int      have_stpl;
    uint8_t *stcb;          ///< legacy codebook, converted to STCR in packet 0
    unsigned stcb_size;
    unsigned cb_entries;
    int64_t  first_frame_pos;
    int64_t  frame_index;
    int64_t  audio_pts;
    int      video_index, audio_index;
    AVPacket *audio_pkt;
    int      audio_pending;
} STVDemuxContext;

static int stv_probe(const AVProbeData *p)
{
    if (p->buf_size < 20 ||
        AV_RB32(p->buf)     != STVQ_TAG_FORM ||
        AV_RB32(p->buf + 8) != STVQ_TAG_STVQ)
        return 0;
    if (AV_RB32(p->buf + 12) == STVQ_TAG_STHD &&
        AV_RB32(p->buf + 16) == STVQ_STHD_SIZE)
        return AVPROBE_SCORE_MAX;
    return AVPROBE_SCORE_EXTENSION;
}

static int stv_read_header(AVFormatContext *s)
{
    STVDemuxContext *c = s->priv_data;
    AVIOContext *pb = s->pb;
    uint8_t hdr[STVQ_STHD_SIZE];
    int have_sthd = 0, ret;
    unsigned width, height, fps, sample_rate, flags, frames;
    AVStream *st;

    avio_skip(pb, 12);
    for (;;) {
        int64_t pos = avio_tell(pb);
        uint32_t tag  = avio_rb32(pb);
        uint32_t size = avio_rb32(pb);

        if (avio_feof(pb))
            return AVERROR_INVALIDDATA;
        if (tag == STVQ_TAG_STFR || tag == STVQ_TAG_STEN) {
            c->first_frame_pos = pos;
            avio_seek(pb, pos, SEEK_SET);
            break;
        }
        switch (tag) {
        case STVQ_TAG_STHD:
            if (size != STVQ_STHD_SIZE)
                return AVERROR_INVALIDDATA;
            if ((ret = ffio_read_size(pb, hdr, STVQ_STHD_SIZE)) < 0)
                return ret;
            have_sthd = 1;
            break;
        case STVQ_TAG_STPL:
            if (size != STVQ_STPL_SIZE)
                return AVERROR_INVALIDDATA;
            if ((ret = ffio_read_size(pb, c->stpl, STVQ_STPL_SIZE)) < 0)
                return ret;
            c->have_stpl = 1;
            break;
        case STVQ_TAG_STCB:
            if (!size || size % STVQ_TILE_SIZE || size / STVQ_TILE_SIZE > 65536)
                return AVERROR_INVALIDDATA;
            av_freep(&c->stcb);
            c->stcb = av_malloc(size);
            if (!c->stcb)
                return AVERROR(ENOMEM);
            if ((ret = ffio_read_size(pb, c->stcb, size)) < 0)
                return ret;
            c->stcb_size = size;
            break;
        case STVQ_TAG_NAME:
            if (size && size < 4096) {
                char *name = av_malloc(size + 1);
                if (!name)
                    return AVERROR(ENOMEM);
                if ((ret = ffio_read_size(pb, name, size)) < 0) {
                    av_free(name);
                    return ret;
                }
                name[size] = 0;
                av_dict_set(&s->metadata, "encoder", name, AV_DICT_DONT_STRDUP_VAL);
            } else {
                avio_skip(pb, size);
            }
            break;
        default:
            avio_skip(pb, size);
        }
        if (size & 1)
            avio_skip(pb, 1);
    }
    if (!have_sthd || !c->have_stpl) {
        av_log(s, AV_LOG_ERROR, "missing STHD or STPL\n");
        return AVERROR_INVALIDDATA;
    }

    flags       = AV_RB16(hdr + STVQ_STHD_FLAGS);
    frames      = AV_RB16(hdr + STVQ_STHD_FRAMES);
    width       = AV_RB16(hdr + STVQ_STHD_WIDTH);
    height      = AV_RB16(hdr + STVQ_STHD_HEIGHT);
    fps         = hdr[STVQ_STHD_FPS];
    c->cb_entries = AV_RB16(hdr + STVQ_STHD_CB_ENTRIES);
    sample_rate = AV_RB16(hdr + STVQ_STHD_SAMPLE_RATE);
    if (!fps)
        fps = 15;
    if (!sample_rate)
        sample_rate = STVQ_SAMPLE_RATE;
    if (c->stcb && c->stcb_size != c->cb_entries * STVQ_TILE_SIZE) {
        av_log(s, AV_LOG_WARNING, "ignoring STCB of unexpected size\n");
        av_freep(&c->stcb);
    }

    st = avformat_new_stream(s, NULL);
    if (!st)
        return AVERROR(ENOMEM);
    c->video_index = st->index;
    st->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    st->codecpar->codec_id   = AV_CODEC_ID_STVQ;
    st->codecpar->width      = width;
    st->codecpar->height     = height;
    st->nb_frames            = frames;
    st->duration             = frames;
    if ((ret = ff_alloc_extradata(st->codecpar, STVQ_STHD_SIZE)) < 0)
        return ret;
    memcpy(st->codecpar->extradata, hdr, STVQ_STHD_SIZE);
    avpriv_set_pts_info(st, 64, 1, fps);

    c->audio_index = -1;
    if (flags & STVQ_FLAG_SOUND) {
        st = avformat_new_stream(s, NULL);
        if (!st)
            return AVERROR(ENOMEM);
        c->audio_index = st->index;
        st->codecpar->codec_type            = AVMEDIA_TYPE_AUDIO;
        st->codecpar->codec_id              = AV_CODEC_ID_PCM_S8;
        st->codecpar->sample_rate           = sample_rate;
        st->codecpar->bits_per_coded_sample = 8;
        st->codecpar->block_align           = 1;
        st->codecpar->bit_rate              = sample_rate * 8;
        st->codecpar->ch_layout             = (AVChannelLayout)AV_CHANNEL_LAYOUT_MONO;
        avpriv_set_pts_info(st, 64, 1, sample_rate);
    }

    c->audio_pkt = av_packet_alloc();
    if (!c->audio_pkt)
        return AVERROR(ENOMEM);
    return 0;
}

static int stv_read_packet(AVFormatContext *s, AVPacket *pkt)
{
    STVDemuxContext *c = s->priv_data;
    AVIOContext *pb = s->pb;
    uint8_t *buf, *p, *end, *dst;
    uint32_t tag, size, vsize = 0;
    const uint8_t *snd = NULL;
    uint32_t snd_size = 0;
    int64_t pos;
    int ret, first = c->frame_index == 0;

    if (c->audio_pending) {
        c->audio_pending = 0;
        av_packet_move_ref(pkt, c->audio_pkt);
        return 0;
    }

    pos  = avio_tell(pb);
    tag  = avio_rb32(pb);
    size = avio_rb32(pb);
    if (avio_feof(pb) || tag == STVQ_TAG_STEN)
        return AVERROR_EOF;
    if (tag != STVQ_TAG_STFR) {
        av_log(s, AV_LOG_ERROR, "expected STFR at %"PRId64"\n", pos);
        return AVERROR_INVALIDDATA;
    }

    buf = av_malloc(size + 1);
    if (!buf)
        return AVERROR(ENOMEM);
    if ((ret = ffio_read_size(pb, buf, size)) < 0)
        goto fail;
    if (size & 1)
        avio_skip(pb, 1);

    /* First pass: size of the video part. */
    end = buf + size;
    for (p = buf; end - p >= 8;) {
        uint32_t ctag  = AV_RB32(p);
        uint32_t csize = AV_RB32(p + 4);
        uint32_t span;
        if (csize > end - p - 8) {
            ret = AVERROR_INVALIDDATA;
            goto fail;
        }
        span = 8 + csize + ((csize & 1) && end - p - 8 > csize);
        if (ctag == STVQ_TAG_SND0) {
            snd      = p + 8;
            snd_size = csize;
        } else {
            vsize += span;
        }
        p += span;
    }
    if (first)
        vsize += 8 + STVQ_STPL_SIZE +
                 (c->stcb ? 8 + c->cb_entries * STVQ_STCR_ENTRY_SIZE : 0);

    if ((ret = av_new_packet(pkt, vsize)) < 0)
        goto fail;
    dst = pkt->data;
    if (first) {
        AV_WB32(dst, STVQ_TAG_STPL);
        AV_WB32(dst + 4, STVQ_STPL_SIZE);
        memcpy(dst + 8, c->stpl, STVQ_STPL_SIZE);
        dst += 8 + STVQ_STPL_SIZE;
        if (c->stcb) {
            AV_WB32(dst, STVQ_TAG_STCR);
            AV_WB32(dst + 4, c->cb_entries * STVQ_STCR_ENTRY_SIZE);
            dst += 8;
            for (unsigned i = 0; i < c->cb_entries; i++) {
                AV_WB16(dst, i);
                memcpy(dst + 2, c->stcb + i * STVQ_TILE_SIZE, STVQ_TILE_SIZE);
                dst += STVQ_STCR_ENTRY_SIZE;
            }
        }
    }
    for (p = buf; end - p >= 8;) {
        uint32_t ctag  = AV_RB32(p);
        uint32_t csize = AV_RB32(p + 4);
        uint32_t span  = 8 + csize + ((csize & 1) && end - p - 8 > csize);
        if (ctag != STVQ_TAG_SND0) {
            memcpy(dst, p, span);
            dst += span;
        }
        p += span;
    }
    pkt->stream_index = c->video_index;
    pkt->pts          = c->frame_index++;
    pkt->duration     = 1;
    pkt->pos          = pos;
    if (first)
        pkt->flags |= AV_PKT_FLAG_KEY;

    if (c->audio_index >= 0 && snd) {
        if ((ret = av_new_packet(c->audio_pkt, snd_size)) < 0)
            goto fail;
        memcpy(c->audio_pkt->data, snd, snd_size);
        c->audio_pkt->stream_index = c->audio_index;
        c->audio_pkt->pts          = c->audio_pts;
        c->audio_pkt->duration     = snd_size;
        c->audio_pkt->pos          = pos;
        c->audio_pkt->flags       |= AV_PKT_FLAG_KEY;
        c->audio_pts              += snd_size;
        c->audio_pending           = 1;
    }
    av_free(buf);
    return 0;

fail:
    av_free(buf);
    av_packet_unref(pkt);
    return ret;
}

static int stv_read_seek(AVFormatContext *s, int stream_index,
                         int64_t timestamp, int flags)
{
    STVDemuxContext *c = s->priv_data;
    int64_t ret;

    /* Codebook and skip state make frame 0 the only random access point. */
    if (timestamp > 0 && !(flags & AVSEEK_FLAG_BACKWARD))
        return AVERROR(ENOSYS);
    if ((ret = avio_seek(s->pb, c->first_frame_pos, SEEK_SET)) < 0)
        return ret;
    c->frame_index   = 0;
    c->audio_pts     = 0;
    c->audio_pending = 0;
    av_packet_unref(c->audio_pkt);
    return 0;
}

static int stv_read_close(AVFormatContext *s)
{
    STVDemuxContext *c = s->priv_data;

    av_freep(&c->stcb);
    av_packet_free(&c->audio_pkt);
    return 0;
}

const FFInputFormat ff_stv_demuxer = {
    .p.name         = "stv",
    .p.long_name    = NULL_IF_CONFIG_SMALL("Atari ST video (FORM STVQ)"),
    .p.extensions   = "stv",
    .priv_data_size = sizeof(STVDemuxContext),
    .flags_internal = FF_INFMT_FLAG_INIT_CLEANUP,
    .read_probe     = stv_probe,
    .read_header    = stv_read_header,
    .read_packet    = stv_read_packet,
    .read_seek      = stv_read_seek,
    .read_close     = stv_read_close,
};
