#!/bin/sh
# Build ffmpeg, ffprobe, and stv-palopt into one wasm module.
# The ffmpeg CLI requires pthreads. itch.io serves that when SharedArrayBuffer
# support is enabled on the project. The tools still run one job at a time.
# The result is copied to studio/public/studio.js and studio/public/studio.wasm.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
WASM="$ROOT/wasm"
SRC="$ROOT"
BUILD="$WASM/ffmpeg-build"
X264_SRC="$WASM/third_party/x264"
X264_PREFIX="$WASM/third_party/x264-install"
DAV1D_SRC="$WASM/third_party/dav1d"
DAV1D_PREFIX="$WASM/third_party/dav1d-install"
OUT="$ROOT/studio/public"
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)

if [ -f "$HOME/emsdk/emsdk_env.sh" ]; then
    # shellcheck disable=SC1091
    . "$HOME/emsdk/emsdk_env.sh"
fi
command -v emcc >/dev/null
command -v emconfigure >/dev/null

if [ ! -x "$X264_SRC/configure" ]; then
    mkdir -p "$WASM/third_party"
    git clone --depth 1 https://code.videolan.org/videolan/x264.git "$X264_SRC"
fi

if [ ! -f "$X264_PREFIX/lib/libx264.a" ]; then
    cd "$X264_SRC"
    emmake make distclean >/dev/null 2>&1 || true
    # x264's config.sub does not know emscripten. Cross-compile as a generic
    # Linux target with emcc so the sources still build to wasm.
    CC=emcc AR=emar RANLIB=emranlib CFLAGS="-O3" ./configure \
        --prefix="$X264_PREFIX" \
        --host=aarch64-unknown-linux-gnu \
        --enable-static \
        --disable-cli \
        --disable-asm \
        --disable-thread \
        --disable-opencl \
        --disable-avs \
        --disable-swscale \
        --disable-lavf \
        --disable-ffms \
        --disable-gpac \
        --disable-lsmash \
        --extra-cflags="-O3"
    emmake make -j"$JOBS"
    emmake make install
fi

if [ ! -f "$DAV1D_SRC/meson.build" ]; then
    mkdir -p "$WASM/third_party"
    git clone --depth 1 --branch 1.5.1 https://code.videolan.org/videolan/dav1d.git "$DAV1D_SRC"
fi

if [ ! -f "$DAV1D_PREFIX/lib/libdav1d.a" ]; then
    meson setup "$DAV1D_SRC/build" "$DAV1D_SRC" \
        --cross-file "$WASM/meson-cross.txt" \
        --prefix="$DAV1D_PREFIX" \
        --buildtype=release \
        -Denable_asm=false \
        -Denable_tools=false \
        -Denable_examples=false \
        -Denable_tests=false \
        -Denable_docs=false
    ninja -C "$DAV1D_SRC/build"
    ninja -C "$DAV1D_SRC/build" install
fi

export PKG_CONFIG_PATH="$DAV1D_PREFIX/lib/pkgconfig:$X264_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export EM_PKG_CONFIG_PATH="$PKG_CONFIG_PATH"

mkdir -p "$BUILD"
cd "$BUILD"
if [ ! -f ffbuild/config.mak ]; then
    emconfigure "$SRC/configure" \
        --cc=emcc \
        --cxx=em++ \
        --ar=emar \
        --ranlib=emranlib \
        --nm=llvm-nm \
        --host-cc=clang \
        --target-os=none \
        --arch=wasm32 \
        --cpu=generic \
        --enable-cross-compile \
        --disable-stripping \
        --disable-doc \
        --disable-debug \
        --disable-runtime-cpudetect \
        --disable-autodetect \
        --disable-network \
        --enable-pthreads \
        --disable-w32threads \
        --disable-os2threads \
        --disable-asm \
        --disable-inline-asm \
        --disable-x86asm \
        --disable-avdevice \
        --enable-static \
        --disable-shared \
        --disable-everything \
        --enable-gpl \
        --enable-zlib \
        --enable-libx264 \
        --enable-libdav1d \
        --enable-ffmpeg \
        --enable-ffprobe \
        --enable-protocol=file,pipe \
        --enable-avcodec \
        --enable-avformat \
        --enable-avfilter \
        --enable-swscale \
        --enable-swresample \
        --enable-avutil \
        --enable-demuxer=mov,matroska,avi,stv,flv,mpegps,mpegts,mpegvideo,asf,ogg,gif,flic,smacker,bink,binka,dv,rm \
        --enable-muxer=stv,mp4,null \
        --enable-decoder=h264,hevc,vp8,vp9,libdav1d,mpeg4,mjpeg,aac,mp3,opus,vorbis,flac,pcm_s16le,pcm_s8,pcm_u8,stvq,flv,vp6f,vp6a,nellymoser,mpeg1video,mpeg2video,mp2,ac3,eac3,vc1,wmv1,wmv2,wmv3,wmav1,wmav2,theora,gif,flic,smacker,smackaud,bink,binkaudio_rdft,binkaudio_dct,png,cinepak,prores,qtrle,rpza,smc,svq1,svq3,qdm2,qdmc,adpcm_ima_qt,msmpeg4v1,msmpeg4v2,msmpeg4v3,mp1,indeo2,indeo3,indeo4,indeo5,msvideo1,msrle,dvvideo,rv10,rv20,rv30,rv40,cook,sipr,ra_144,ra_288,atrac3 \
        --enable-encoder=libx264,aac,stvq,wrapped_avframe,pcm_s8 \
        --enable-parser=h264,hevc,vp8,vp9,av1,mpeg4video,mjpeg,aac,opus,mpegaudio,vorbis,mpegvideo,vc1,ac3 \
        --enable-bsf=aac_adtstoasc,h264_mp4toannexb,hevc_mp4toannexb,null \
        --enable-filter=scale,fps,scdet,hqdn3d,format,setsar,segment,setpts,concat,aresample,aformat,atrim,asetpts,metadata,sthist,stdither,anull,anullsrc \
        --extra-cflags="-I$X264_PREFIX/include -pthread" \
        --extra-ldflags="-L$X264_PREFIX/lib -pthread" \
        --pkg-config-flags="--static"
fi

exesuf=$(sed -n 's/^EXESUF=//p' ffbuild/config.mak)

# The objects are already built, so ask make for the recipe it would use
# rather than the "up to date" line, which contains a backtick.
recipe() {
    emmake make -B -n "$1" 2>/dev/null | tail -n 1
}

# The combined module renames main. Keep the ordinary objects intact so
# the CLI targets still link, and compile a second copy for the module.
for obj in fftools/ffmpeg.o fftools/ffprobe.o tools/stv-palopt.o; do
    printf '%s\n' "$(recipe "$obj")" | sh
done
emmake make -j"$JOBS" "ffmpeg${exesuf}" "ffprobe${exesuf}" "tools/stv-palopt${exesuf}"

# Rename the three mains so dispatch.c can call them, and rename ffprobe's
# copies of the symbols it shares with ffmpeg.
recompile() {
    src=$1
    dst=$2
    shift 2
    cmd=$(recipe "$src")
    # shellcheck disable=SC2086
    printf '%s\n' "$cmd" | sed "s| -c | $* -c |; s| -o $src| -o $dst|" | sh
}

recompile fftools/ffmpeg.o fftools/ffmpeg-studio.o \
    -include "$WASM/mains.h" -Dmain=ffmpeg_main
recompile fftools/ffprobe.o fftools/ffprobe-studio.o \
    -include "$WASM/mains.h" \
    -Dmain=ffprobe_main \
    -Dprogram_name=ffprobe_program_name \
    -Dprogram_birth_year=ffprobe_program_birth_year \
    -Dshow_help_default=ffprobe_show_help_default
recompile tools/stv-palopt.o tools/stv-palopt-studio.o \
    -include "$WASM/mains.h" -Dmain=palopt_main

emcc -c "$WASM/dispatch.c" -o "$BUILD/dispatch.o" -O3 -pthread

# One module shares the memory filesystem, so the three programs' objects
# are linked once. stdither.o already lives in libavfilter and is not listed.
objs=$( {
    recipe "ffmpeg_g${exesuf}"
    recipe "ffprobe_g${exesuf}"
    recipe "tools/stv-palopt${exesuf}"
} | tr ' ' '\n' | grep '\.o$' | grep -v '/stdither\.o$' | awk '!seen[$0]++' \
    | sed -e 's|^fftools/ffmpeg\.o$|fftools/ffmpeg-studio.o|' \
          -e 's|^fftools/ffprobe\.o$|fftools/ffprobe-studio.o|' \
          -e 's|^tools/stv-palopt\.o$|tools/stv-palopt-studio.o|')
libs=$(recipe "ffmpeg_g${exesuf}" | tr ' ' '\n' | grep -E '^-(L|l|pthread|Wl,|Qunused)')

mkdir -p "$OUT"
# shellcheck disable=SC2086
emcc -O3 -pthread \
    -o "$OUT/studio.js" \
    $objs \
    "$BUILD/dispatch.o" \
    $libs \
    -sMODULARIZE=1 \
    -sEXPORT_ES6=1 \
    -sEXPORT_NAME=createStudioModule \
    -sINVOKE_RUN=0 \
    -sEXIT_RUNTIME=0 \
    -sALLOW_MEMORY_GROWTH=1 \
    -sINITIAL_MEMORY=67108864 \
    -sMAXIMUM_MEMORY=1073741824 \
    -sSTACK_SIZE=8388608 \
    -sFORCE_FILESYSTEM=1 \
    -sENVIRONMENT=web,worker \
    -sPTHREAD_POOL_SIZE=8 \
    -sEXPORTED_RUNTIME_METHODS=callMain,FS \
    -sINCOMING_MODULE_JS_API=print,printErr,locateFile,noInitialRun,arguments \
    -sNO_EXIT_RUNTIME=1

# emcc leaves run()'s default parameter pointing at arguments_ even when that
# binding was removed. The module never auto-runs, so the default is unused.
sed -i '' 's/function run(args=arguments_)/function run(args)/' "$OUT/studio.js"

echo "wrote $OUT/studio.js"
