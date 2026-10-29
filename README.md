# FFmpeg-STV

Fork of FFmpeg that encodes video for the Atari STE. The `stvq` encoder writes 8×8 bitplane tiles with a persistent codebook; the `stv` muxer packs them into an IFF `FORM STVQ` file, with optional 12517 Hz 8-bit mono sound. Upstream FFmpeg's own readme is [README-ffmpeg.md](README-ffmpeg.md).

The encoder only accepts `pal8` with at most 16 colors. `tools/stv-prep.sh` does that reduction: it cuts the video into scenes, picks 16 STe pens and Bayer weights per scene (`sthist`, `stv-palopt`), dithers with `stdither`, and encodes. Pen 0 is black and the other pens are ordered by brightness.

## Build

x264 is not detected automatically. Install it (`brew install x264`), then configure from a separate build directory:

```sh
mkdir build && cd build
../configure --prefix=$HOME/opt/ffmpeg \
    --disable-doc --disable-debug --enable-gpl --disable-autodetect \
    --enable-zlib --enable-audiotoolbox --enable-videotoolbox \
    --enable-sdl2 --enable-ffplay --enable-libx264
make -j$(sysctl -n hw.ncpu)
make install
```

`--enable-gpl` is required for libx264. `--enable-libx264` builds both `libx264` and `libx264rgb`. `make install` also installs `stv-palopt` and `stv-prep.sh` next to `ffmpeg`.

## Encode

```sh
stv-prep.sh input.mkv output.stv
```

Analysis, optimization, and encoding can be rerun separately. `-k work` keeps the `.sth` histograms and `.stp` palette files:

```sh
stv-prep.sh -k work -E thorough input.mkv output.stv
stv-prep.sh analyze  -P 2x2 input.mkv work
stv-prep.sh optimize -E normal work
stv-prep.sh encode   input.mkv work output.stv
```

`-P 4x4` is for gradients and must be chosen at analyze time. `-l` sets the noise/mix blend (default 0.6), `-E` the palette search (`fast`, `normal`, `thorough`), `-q` and `-e` the STVQ encoder. `stv-prep.sh -h` lists the rest.
