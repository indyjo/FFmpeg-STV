#!/bin/sh
#
# Convert any video into an Atari ST video (.stv, FORM STVQ) file.
#
# The picture is scaled to fit ST low resolution, split into scenes at cuts,
# and each scene gets its own 16-color palette snapped to STE levels and is
# Bayer-dithered against it. Palette changes therefore only happen at cuts.
# Audio is resampled to the STE DMA rate (12517 Hz, 8-bit mono).
#
# This file is part of FFmpeg.
#
# FFmpeg is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# FFmpeg is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with FFmpeg; if not, write to the Free Software
# Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

FFMPEG=${FFMPEG:-ffmpeg}
FFPROBE=${FFPROBE:-ffprobe}

quality=high
effort=thorough
width=320
height=auto
max_height=200
par=5/6
fps=15
thresh=10
min_scene=1.0
bayer=2

usage() {
    cat <<EOF
Usage: $0 [options] input output.stv [-- extra ffmpeg output options]

  -q low|medium|high         encoder quality preset (default $quality)
  -e fast|normal|thorough    encoder effort preset (default $effort)
  -w WIDTH                   picture width, multiple of 8 (default $width)
  -H HEIGHT|auto             picture height (default auto: keep the display
                             aspect, round down to a multiple of 8, at most
                             $max_height lines)
  -p PAR                     pixel aspect ratio of the target display
                             (default $par = ST low resolution on 4:3)
  -r FPS                     integer frame rate (default $fps)
  -t THRESHOLD               scdet cut threshold, 0..100 (default $thresh)
  -m SECONDS                 minimum scene length; closer cuts are merged so
                             fades and flashes keep one palette (default $min_scene)
  -b SCALE                   paletteuse bayer_scale 0..5 (default $bayer)

Environment: FFMPEG and FFPROBE select the binaries to run.
EOF
    exit 1
}

die() {
    echo "$0: $*" >&2
    exit 1
}

while getopts "q:e:w:H:p:r:t:m:b:h" opt; do
    case $opt in
    q) quality=$OPTARG ;;
    e) effort=$OPTARG ;;
    w) width=$OPTARG ;;
    H) height=$OPTARG ;;
    p) par=$OPTARG ;;
    r) fps=$OPTARG ;;
    t) thresh=$OPTARG ;;
    m) min_scene=$OPTARG ;;
    b) bayer=$OPTARG ;;
    *) usage ;;
    esac
done
shift $((OPTIND - 1))
[ $# -ge 2 ] || usage
input=$1
output=$2
shift 2
[ "$1" = "--" ] && shift

# Keep extra output options as one shell-quoted string for eval.
quote() {
    printf "'%s' " "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}
extra=""
for arg; do
    extra="$extra$(quote "$arg")"
done

[ -f "$input" ] || die "no such file: $input"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/stv-prep.XXXXXX") || die "cannot create temp dir"
trap 'rm -rf "$tmp"' EXIT INT TERM

# Fit the picture into width x max_height, keeping the display aspect.
if [ "$height" = auto ]; then
    info=$("$FFPROBE" -v error -select_streams v:0 \
           -show_entries stream=width,height,sample_aspect_ratio \
           -of default=noprint_wrappers=1 "$input") || die "cannot probe $input"
    dims=$(echo "$info" | awk -F= -v W="$width" -v MAXH="$max_height" -v PAR="$par" '
        $1 == "width"  { iw = $2 }
        $1 == "height" { ih = $2 }
        $1 == "sample_aspect_ratio" { split($2, s, ":"); if (s[1] > 0 && s[2] > 0) sar = s[1] / s[2] }
        END {
            if (!sar) sar = 1
            split(PAR, p, "/"); par = p[2] ? p[1] / p[2] : p[1]
            dar = iw * sar / ih
            w = W; h = int(w * par / dar / 8) * 8
            if (h > MAXH) { h = MAXH; w = int(h * dar / par / 8) * 8 }
            print w, h
        }')
    width=${dims% *}
    height=${dims#* }
fi
[ "$height" -gt 0 ] 2>/dev/null && [ "$height" -le 256 ] || die "bad height $height"
echo "picture ${width}x${height} at $fps fps" >&2

vchain="fps=$fps,scale=$width:$height:flags=lanczos,setsar=1"

# Pass 1: scene cuts, as frame numbers after the fps filter.
"$FFMPEG" -nostdin -hide_banner -v error -i "$input" -an -sn -dn \
    -vf "$vchain,scdet=t=$thresh,metadata=mode=print:key=lavfi.scd.time:file=$tmp/scd.txt" \
    -f null - || die "scene detection failed"
cuts=$(awk -v min="$(awk -v m="$min_scene" -v f="$fps" 'BEGIN { print int(m * f + 0.5) }')" '
    /^frame:/ { split($1, a, ":"); f = a[2] + 0
                if (f > 0 && f >= last + min) { printf "%s%d", sep, f; sep = "|"; last = f } }
    BEGIN { last = 0 }' "$tmp/scd.txt" 2>/dev/null)
nseg=1
[ -n "$cuts" ] && nseg=$(($(echo "$cuts" | tr -cd '|' | wc -c) + 2))
echo "$nseg scene(s)${cuts:+, cuts at frames $(echo "$cuts" | tr '|' ' ')}" >&2

split_graph() {
    if [ "$nseg" -gt 1 ]; then
        printf '[0:v]%s,segment=frames=%s' "$vchain" "$cuts"
        i=0; while [ $i -lt "$nseg" ]; do printf '[s%d]' $i; i=$((i + 1)); done
        printf ';\n'
    else
        printf '[0:v]%s[s0];\n' "$vchain"
    fi
}

# Pass 2: one 16-color palette per scene, snapped to the STE's 16 levels/gun.
snap="17*round(val/17)"
{
    split_graph
    i=0
    while [ $i -lt "$nseg" ]; do
        printf '[s%d]palettegen=max_colors=16:reserve_transparent=0:stats_mode=full,' $i
        printf 'lutrgb=r=%s:g=%s:b=%s[p%d];\n' "$snap" "$snap" "$snap" $i
        i=$((i + 1))
    done
} > "$tmp/palettes.graph"
pal_outputs=""
i=0
while [ $i -lt "$nseg" ]; do
    pal_outputs="$pal_outputs -map '[p$i]' -frames:v 1 -update 1 $(quote "$tmp/pal_$i.png")"
    i=$((i + 1))
done
eval "\"\$FFMPEG\" -nostdin -hide_banner -v error -y -i \"\$input\" \
    -/filter_complex \"\$tmp/palettes.graph\" $pal_outputs" || die "palette generation failed"

# Pass 3: dither each scene with its palette and encode.
{
    split_graph
    i=0
    while [ $i -lt "$nseg" ]; do
        printf "movie='%s'[q%d];\n" "$tmp/pal_$i.png" $i
        printf '[s%d]setpts=PTS-STARTPTS[r%d];\n' $i $i
        printf '[r%d][q%d]paletteuse=dither=bayer:bayer_scale=%s[o%d];\n' $i $i "$bayer" $i
        i=$((i + 1))
    done
    i=0; while [ $i -lt "$nseg" ]; do printf '[o%d]' $i; i=$((i + 1)); done
    printf 'concat=n=%d:v=1:a=0[v]\n' "$nseg"
} > "$tmp/encode.graph"

if "$FFMPEG" -hide_banner -buildconf 2>/dev/null | grep -q -- --enable-libsoxr; then
    resample="aresample=12517:resampler=soxr:precision=28"
else
    resample="aresample=12517:filter_size=256:phase_shift=12:cutoff=0.97"
fi
resample="$resample:dither_method=triangular_hp,aformat=channel_layouts=mono"

has_audio=$("$FFPROBE" -v error -select_streams a:0 -show_entries stream=index \
            -of csv=p=0 "$input")
audio_opts=""
[ -n "$has_audio" ] && audio_opts="-map 0:a:0 -af $(quote "$resample") -c:a pcm_s8"
eval "\"\$FFMPEG\" -nostdin -hide_banner -y -i \"\$input\" \
    -/filter_complex \"\$tmp/encode.graph\" -map '[v]' \
    -c:v stvq -quality \"\$quality\" -effort \"\$effort\" $audio_opts $extra \
    -f stv \"\$output\""
