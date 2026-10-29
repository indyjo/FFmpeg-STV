/*
 * Atari ST video (FORM STVQ) muxer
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
 * Each STFR carries one video packet and the audio of one picture tick at
 * 12517 Hz: t(i) = (i * 12517 + fps / 2) / fps, delta rounded up to even.
 * Audio is the playback clock on the ST, so the muxer slices the PCM stream
 * by these ticks rather than by packet timestamps.
 */

#include "libavutil/fifo.h"
#include "libavutil/intreadwrite.h"
#include "libavcodec/stvq.h"
#include "avformat.h"
#include "avio_internal.h"
#include "internal.h"
#include "mux.h"
#include "packet_internal.h"

typedef struct STVMuxContext {
    int        fps;
    int        video_index, audio_index;
    PacketList video;
    AVPacket  *pkt;
    AVFifo    *audio;
    int64_t    frames;
    unsigned   max_frame_bytes;
} STVMuxContext;

static av_cold int stv_init(AVFormatContext *s)
{
    STVMuxContext *c = s->priv_data;

    c->video_index = c->audio_index = -1;
    for (int i = 0; i < s->nb_streams; i++) {
        AVCodecParameters *par = s->streams[i]->codecpar;
        if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
            c->video_index = i;
        } else {
            if (par->sample_rate != STVQ_SAMPLE_RATE || par->ch_layout.nb_channels != 1) {
                av_log(s, AV_LOG_ERROR, "audio must be mono pcm_s8 at %d Hz\n",
                       STVQ_SAMPLE_RATE);
                return AVERROR(EINVAL);
            }
            c->audio_index = i;
        }
    }
    if (c->video_index < 0) {
        av_log(s, AV_LOG_ERROR, "a video stream is required\n");
        return AVERROR(EINVAL);
    }
    {
        AVCodecParameters *par = s->streams[c->video_index]->codecpar;
        if (par->extradata_size < STVQ_STHD_SIZE) {
            av_log(s, AV_LOG_ERROR, "video stream lacks STHD extradata\n");
            return AVERROR(EINVAL);
        }
        c->fps = par->extradata[STVQ_STHD_FPS];
        if (!c->fps)
            return AVERROR_INVALIDDATA;
    }
    avpriv_set_pts_info(s->streams[c->video_index], 64, 1, c->fps);
    if (c->audio_index >= 0) {
        avpriv_set_pts_info(s->streams[c->audio_index], 64, 1, STVQ_SAMPLE_RATE);
        c->audio = av_fifo_alloc2(STVQ_SAMPLE_RATE, 1, AV_FIFO_FLAG_AUTO_GROW);
        if (!c->audio)
            return AVERROR(ENOMEM);
    }
    c->pkt = av_packet_alloc();
    if (!c->pkt)
        return AVERROR(ENOMEM);
    return 0;
}

static int stv_write_header(AVFormatContext *s)
{
    STVMuxContext *c = s->priv_data;
    AVIOContext *pb = s->pb;
    uint8_t hdr[STVQ_STHD_SIZE];

    memcpy(hdr, s->streams[c->video_index]->codecpar->extradata, STVQ_STHD_SIZE);
    AV_WB16(hdr + STVQ_STHD_VERSION, STVQ_VERSION);
    AV_WB16(hdr + STVQ_STHD_FLAGS, c->audio_index >= 0 ? STVQ_FLAG_SOUND : 0);
    AV_WB16(hdr + STVQ_STHD_FRAMES, 0);
    AV_WB16(hdr + STVQ_STHD_SAMPLE_RATE, STVQ_SAMPLE_RATE);
    hdr[STVQ_STHD_CHANNELS] = 1;
    hdr[STVQ_STHD_BITS]     = 8;
    AV_WB16(hdr + STVQ_STHD_MAX_FRAME_BYTES, 0);

    avio_wb32(pb, STVQ_TAG_FORM);
    avio_wb32(pb, 0);
    avio_wb32(pb, STVQ_TAG_STVQ);
    avio_wb32(pb, STVQ_TAG_STHD);
    avio_wb32(pb, STVQ_STHD_SIZE);
    avio_write(pb, hdr, STVQ_STHD_SIZE);
    return 0;
}

static unsigned tick_samples(int fps, int64_t i)
{
    int64_t t0 = (i       * STVQ_SAMPLE_RATE + fps / 2) / fps;
    int64_t t1 = ((i + 1) * STVQ_SAMPLE_RATE + fps / 2) / fps;
    return (t1 - t0 + 1) & ~1;
}

static int write_frame(AVFormatContext *s)
{
    STVMuxContext *c = s->priv_data;
    AVIOContext *pb = s->pb;
    AVPacket *pkt = c->pkt;
    const uint8_t *data;
    unsigned vsize, nsnd = 0, size;
    int ret;

    if ((ret = ff_packet_list_get(&c->video, pkt)) < 0)
        return ret;
    data  = pkt->data;
    vsize = pkt->size;

    if (!c->frames) {
        /* The initial palette lives at the top level, before the first STFR. */
        if (vsize < 8 + STVQ_STPL_SIZE || AV_RB32(data) != STVQ_TAG_STPL ||
            AV_RB32(data + 4) != STVQ_STPL_SIZE) {
            av_log(s, AV_LOG_ERROR, "first packet does not start with STPL\n");
            av_packet_unref(pkt);
            return AVERROR_INVALIDDATA;
        }
        avio_write(pb, data, 8 + STVQ_STPL_SIZE);
        data  += 8 + STVQ_STPL_SIZE;
        vsize -= 8 + STVQ_STPL_SIZE;
    }

    if (c->audio_index >= 0)
        nsnd = tick_samples(c->fps, c->frames);
    size = vsize + (vsize & 1) + (nsnd ? 8 + nsnd : 0);

    avio_wb32(pb, STVQ_TAG_STFR);
    avio_wb32(pb, size);
    avio_write(pb, data, vsize);
    if (vsize & 1)
        avio_w8(pb, 0);
    if (nsnd) {
        size_t have = FFMIN(av_fifo_can_read(c->audio), nsnd);
        uint8_t buf[1024];

        avio_wb32(pb, STVQ_TAG_SND0);
        avio_wb32(pb, nsnd);
        for (size_t done = 0; done < nsnd;) {
            size_t n = FFMIN(sizeof(buf), nsnd - done);
            size_t from_fifo = done < have ? FFMIN(n, have - done) : 0;
            if (from_fifo)
                av_fifo_read(c->audio, buf, from_fifo);
            memset(buf + from_fifo, 0, n - from_fifo);
            avio_write(pb, buf, n);
            done += n;
        }
    }
    av_packet_unref(pkt);

    c->max_frame_bytes = FFMAX(c->max_frame_bytes, 4 + size);
    c->frames++;
    return 0;
}

static int flush_frames(AVFormatContext *s, int eof)
{
    STVMuxContext *c = s->priv_data;
    int ret;

    while (c->video.head) {
        if (!eof && c->audio_index >= 0 &&
            av_fifo_can_read(c->audio) < tick_samples(c->fps, c->frames))
            break;
        if ((ret = write_frame(s)) < 0)
            return ret;
    }
    return 0;
}

static int stv_write_packet(AVFormatContext *s, AVPacket *pkt)
{
    STVMuxContext *c = s->priv_data;
    int ret;

    if (pkt->stream_index == c->video_index) {
        if (c->frames + (c->video.head != NULL) >= 0xFFFF) {
            av_log(s, AV_LOG_ERROR, "more than 65535 frames\n");
            return AVERROR(EINVAL);
        }
        ret = ff_packet_list_put(&c->video, pkt, av_packet_ref, 0);
    } else {
        ret = av_fifo_write(c->audio, pkt->data, pkt->size);
    }
    if (ret < 0)
        return ret;
    return flush_frames(s, 0);
}

static int stv_write_trailer(AVFormatContext *s)
{
    STVMuxContext *c = s->priv_data;
    AVIOContext *pb = s->pb;
    int64_t end;
    int ret;

    if ((ret = flush_frames(s, 1)) < 0)
        return ret;
    avio_wb32(pb, STVQ_TAG_STEN);
    avio_wb32(pb, 0);

    if (!(pb->seekable & AVIO_SEEKABLE_NORMAL)) {
        av_log(s, AV_LOG_WARNING, "output not seekable, header left incomplete\n");
        return 0;
    }
    end = avio_tell(pb);
    avio_seek(pb, 4, SEEK_SET);
    avio_wb32(pb, end - 8);
    avio_seek(pb, 20 + STVQ_STHD_FRAMES, SEEK_SET);
    avio_wb16(pb, c->frames);
    avio_seek(pb, 20 + STVQ_STHD_MAX_FRAME_BYTES, SEEK_SET);
    avio_wb16(pb, FFMIN(c->max_frame_bytes, 0xFFFF));
    avio_seek(pb, end, SEEK_SET);
    return 0;
}

static void stv_deinit(AVFormatContext *s)
{
    STVMuxContext *c = s->priv_data;

    ff_packet_list_free(&c->video);
    av_packet_free(&c->pkt);
    av_fifo_freep2(&c->audio);
}

const FFOutputFormat ff_stv_muxer = {
    .p.name           = "stv",
    .p.long_name      = NULL_IF_CONFIG_SMALL("Atari ST video (FORM STVQ)"),
    .p.extensions     = "stv",
    .priv_data_size   = sizeof(STVMuxContext),
    .p.audio_codec    = AV_CODEC_ID_PCM_S8,
    .p.video_codec    = AV_CODEC_ID_STVQ,
    .p.subtitle_codec = AV_CODEC_ID_NONE,
    .init             = stv_init,
    .write_header     = stv_write_header,
    .write_packet     = stv_write_packet,
    .write_trailer    = stv_write_trailer,
    .deinit           = stv_deinit,
    .flags_internal   = FF_OFMT_FLAG_MAX_ONE_OF_EACH |
                        FF_OFMT_FLAG_ONLY_DEFAULT_CODECS,
};
