/*
 * Atari ST video (STVQ) common definitions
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

#ifndef AVCODEC_STVQ_H
#define AVCODEC_STVQ_H

#include <stdint.h>
#include <string.h>

#include "libavutil/macros.h"

#define STVQ_TAG_FORM MKBETAG('F','O','R','M')
#define STVQ_TAG_STVQ MKBETAG('S','T','V','Q')
#define STVQ_TAG_STHD MKBETAG('S','T','H','D')
#define STVQ_TAG_NAME MKBETAG('N','A','M','E')
#define STVQ_TAG_STPL MKBETAG('S','T','P','L')
#define STVQ_TAG_STCB MKBETAG('S','T','C','B')
#define STVQ_TAG_STCR MKBETAG('S','T','C','R')
#define STVQ_TAG_STFI MKBETAG('S','T','F','I')
#define STVQ_TAG_STFR MKBETAG('S','T','F','R')
#define STVQ_TAG_STVD MKBETAG('S','T','V','D')
#define STVQ_TAG_SND0 MKBETAG('S','N','D','0')
#define STVQ_TAG_STEN MKBETAG('S','T','E','N')

#define STVQ_STHD_SIZE        32
#define STVQ_STPL_SIZE        32
#define STVQ_TILE_SIZE        32
#define STVQ_STCR_ENTRY_SIZE  34
#define STVQ_VERSION          1
#define STVQ_SAMPLE_RATE      12517
#define STVQ_MAX_TILES_Y      32
#define STVQ_FLAG_SOUND       1

/* Byte offsets of STHD fields. */
#define STVQ_STHD_VERSION          0
#define STVQ_STHD_FLAGS            2
#define STVQ_STHD_FRAMES           4
#define STVQ_STHD_WIDTH            6
#define STVQ_STHD_HEIGHT           8
#define STVQ_STHD_BLOCK_W         10
#define STVQ_STHD_BLOCK_H         11
#define STVQ_STHD_FPS             12
#define STVQ_STHD_CB_ENTRIES      14
#define STVQ_STHD_SAMPLE_RATE     16
#define STVQ_STHD_CHANNELS        18
#define STVQ_STHD_BITS            19
#define STVQ_STHD_MAX_FRAME_BYTES 20

/**
 * Pack 8x8 chunky pens (0..15) into a 32-byte tile: per scanline, one byte
 * per bitplane (plane 0 first), MSB = leftmost pixel.
 */
static inline void ff_stvq_pack_tile(const uint8_t pens[64], uint8_t tile[32])
{
    for (int y = 0; y < 8; y++) {
        uint8_t p[4] = { 0 };
        for (int x = 0; x < 8; x++) {
            int c = pens[y * 8 + x];
            int bit = 0x80 >> x;
            for (int k = 0; k < 4; k++)
                if (c & (1 << k))
                    p[k] |= bit;
        }
        memcpy(tile + y * 4, p, 4);
    }
}

static inline void ff_stvq_unpack_tile(const uint8_t tile[32], uint8_t pens[64])
{
    for (int y = 0; y < 8; y++) {
        const uint8_t *p = tile + y * 4;
        for (int x = 0; x < 8; x++) {
            int bit = 0x80 >> x;
            pens[y * 8 + x] = !!(p[0] & bit)       | (!!(p[1] & bit) << 1) |
                              (!!(p[2] & bit) << 2) | (!!(p[3] & bit) << 3);
        }
    }
}

/* STE gun nibbles store the 4-bit level with its LSB in bit 3. */
static inline unsigned ff_stvq_ste_nibble(unsigned c8)
{
    unsigned c4 = (c8 * 15 + 127) / 255;
    return ((c4 >> 1) & 7) | ((c4 & 1) << 3);
}

static inline unsigned ff_stvq_nibble_to_8bit(unsigned nib)
{
    unsigned c4 = ((nib & 7) << 1) | ((nib >> 3) & 1);
    return c4 * 17;
}

static inline uint16_t ff_stvq_rgb_to_ste(uint32_t rgb)
{
    return ff_stvq_ste_nibble((rgb >> 16) & 0xff) << 8 |
           ff_stvq_ste_nibble((rgb >>  8) & 0xff) << 4 |
           ff_stvq_ste_nibble( rgb        & 0xff);
}

/** STE color word to opaque 0xAARRGGBB. */
static inline uint32_t ff_stvq_ste_to_argb(unsigned ste)
{
    return 0xFFU << 24 |
           ff_stvq_nibble_to_8bit(ste >> 8) << 16 |
           ff_stvq_nibble_to_8bit(ste >> 4) <<  8 |
           ff_stvq_nibble_to_8bit(ste);
}

#endif /* AVCODEC_STVQ_H */
