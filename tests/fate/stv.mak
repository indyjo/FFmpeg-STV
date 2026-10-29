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

# Histogram -> stv-palopt (fixed seed, fast) -> stdither, plus a load/save
# round trip of the solution file.
FATE_STV-$(call FILTERFRAMECRC, STHIST STDITHER FORMAT TESTSRC, LAVFI_INDEV FILE_PROTOCOL NULL_MUXER) += fate-stv-dither
fate-stv-dither: tools/stv-palopt$(EXESUF)
fate-stv-dither: CMD = \
    cleanfiles="$${cleanfiles} $${outfile}.sth $${outfile}.stp $${outfile}.stp2 $${outfile}.stp.strip $${outfile}.stp2.strip"; \
    sth="$$(target_path "$${outfile}.sth")"; \
    stp="$$(target_path "$${outfile}.stp")"; \
    stp2="$$(target_path "$${outfile}.stp2")"; \
    ffmpeg -f lavfi -i "testsrc=s=32x24:r=5:d=1,format=gbrp" -vf sthist=file=$$sth -f null - && \
    run tools/stv-palopt$(EXESUF) --effort fast --seed 1 --sa-iter 80 -i $$sth -o $$stp && \
    framecrc -f lavfi -i "testsrc=s=32x24:r=5:d=1,format=gbrp" -vf stdither=file=$$stp && \
    run tools/stv-palopt$(EXESUF) --weights-only --continue $$stp --seed 1 -i $$sth -o $$stp2 && \
    grep -ve ^cost -e ^e1 -e ^e2 $$stp  > $${outfile}.stp.strip && \
    grep -ve ^cost -e ^e1 -e ^e2 $$stp2 > $${outfile}.stp2.strip && \
    cmp $${outfile}.stp.strip $${outfile}.stp2.strip && echo stp-roundtrip-ok

FATE_STV += $(FATE_STV-yes)
fate-stv: $(FATE_STV-yes)

FATE_FFMPEG += $(FATE_STV)
