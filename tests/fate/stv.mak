# Atari ST video (STVQ) encode -> STV mux -> demux -> decode round trip.
#
# The source is two one-second testsrc scenes, each reduced to its own
# 16-color palette, so the file contains a palette change and the encoder's
# palette epoch handling is exercised. A 12517 Hz sine covers the SND0 audio
# slicing in the muxer and demuxer.
STV_SRC = "testsrc=s=128x96:r=15:d=1,scale,format=bgra,split[a][b];[a]palettegen=max_colors=16:reserve_transparent=0[p];[b][p]paletteuse=dither=bayer[x];testsrc2=s=128x96:r=15:d=1,scale,format=bgra,split[c][d];[c]palettegen=max_colors=16:reserve_transparent=0[q];[d][q]paletteuse=dither=bayer[y];[x][y]concat[out0];sine=f=440:r=12517:d=2,aresample,aformat=sample_fmts=u8[out1]"

FATE_STV-$(call TRANSCODE, STVQ PCM_S8, STV, LAVFI_INDEV TESTSRC_FILTER TESTSRC2_FILTER \
                SCALE_FILTER FORMAT_FILTER SPLIT_FILTER PALETTEGEN_FILTER PALETTEUSE_FILTER \
                CONCAT_FILTER SINE_FILTER ARESAMPLE_FILTER AFORMAT_FILTER \
                PCM_S8_ENCODER PCM_U8_ENCODER) += fate-stv-roundtrip
fate-stv-roundtrip: CMD = transcode lavfi $(STV_SRC) stv \
    "-c:v stvq -effort fast -quality low -c:a pcm_s8" "-c:v rawvideo -c:a pcm_u8"

FATE_STV += $(FATE_STV-yes)
fate-stv: $(FATE_STV-yes)

FATE_FFMPEG += $(FATE_STV)
