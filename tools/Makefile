TOOLS = enc_recon_frame_test enum_options qt-faststart scale_slice_test stv-palopt trasher uncoded_frame
TOOLS-$(CONFIG_LIBMYSOFA) += sofa2wavs
TOOLS-$(CONFIG_ZLIB) += cws2fws

tools/target_dec_%_fuzzer.o: tools/target_dec_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DFFMPEG_DECODER=$*

tools/target_enc_%_fuzzer.o: tools/target_enc_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DFFMPEG_ENCODER=$*

tools/target_bsf_%_fuzzer.o: tools/target_bsf_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DFFMPEG_BSF=$*

tools/target_dem_%_fuzzer.o: tools/target_dem_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DFFMPEG_DEMUXER=$* -DIO_FLAT=0

tools/target_dem_fuzzer.o: tools/target_dem_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DIO_FLAT=1

tools/target_io_dem_fuzzer.o: tools/target_dem_fuzzer.c | $(MSCL)
	$(COMPILE_C) -DIO_FLAT=0

tools/target_sws_fuzzer.o: tools/target_sws_fuzzer.c | $(MSCL)
	$(COMPILE_C)

tools/target_swr_fuzzer.o: tools/target_swr_fuzzer.c | $(MSCL)
	$(COMPILE_C)

tools/enc_recon_frame_test$(EXESUF): tools/decode_simple.o
tools/venc_data_dump$(EXESUF): tools/decode_simple.o
tools/scale_slice_test$(EXESUF): tools/decode_simple.o

tools/decode_simple.o: | tools

OUTDIRS += tools

install: install-stv-tools

install-stv-tools: tools/stv-palopt$(EXESUF)
	$(Q)mkdir -p "$(BINDIR)"
	$(call INSTALL_FILES,-c -m 755,tools/stv-palopt$(EXESUF) $(SRC_PATH)/tools/stv-prep.sh,$(BINDIR))

uninstall: uninstall-stv-tools

uninstall-stv-tools:
	$(RM) "$(BINDIR)/stv-palopt$(EXESUF)" "$(BINDIR)/stv-prep.sh"

clean::
	$(RM) $(CLEANSUFFIXES:%=tools/%)

-include $(wildcard tools/*.d)
