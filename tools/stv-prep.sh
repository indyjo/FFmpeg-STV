#!/bin/sh
#
# Convert any video into an Atari ST video (.stv, FORM STVQ) file.
#
# The picture is scaled to fit ST low resolution and split into scenes at
# cuts. Each scene is analyzed (sthist), optimized (stv-palopt: 16 STe pens
# and Bayer weights) and dithered (stdither). Palette changes therefore only
# happen at cuts. Audio is resampled to the STE DMA rate (12517 Hz, 8-bit
# mono).
#
# Subcommands share a work directory of cuts, .sth histograms and .stp
# solutions so analysis and optimization can be rerun independently:
#
#   stv-prep.sh analyze  [opts] input WORKDIR
#   stv-prep.sh optimize [opts] WORKDIR
#   stv-prep.sh encode   [opts] input WORKDIR output.stv
#
# A plain call still runs all three:
#
#   stv-prep.sh [opts] input output.stv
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
PALOPT=${PALOPT:-stv-palopt}

quality=high
enc_effort=thorough
pal_effort=normal
width=320
height=auto
max_height=200
par=5/6
fps=15
thresh=10
min_scene=1.0
lambda=0.6
pattern=2x2
targets=256
gamma=1.6
y_scale=2
denoise=0
keepdir=""
continue_opt=0
weights_only=0
cmd=all
cli_quality=""
cli_enc_effort=""
cli_pal_effort=""
cli_lambda=""
cli_pattern=""
cli_targets=""
cli_gamma=""
cli_y_scale=""

usage() {
    cat <<EOF
Usage:
  $0 [options] input output.stv [-- extra ffmpeg output options]
  $0 analyze  [options] input WORKDIR
  $0 optimize [options] WORKDIR [-- extra stv-palopt options]
  $0 encode   [options] input WORKDIR output.stv [-- extra ffmpeg output options]

  -q low|medium|high         encoder quality preset (default $quality)
  -e fast|normal|thorough    encoder effort preset (default $enc_effort)
  -E fast|normal|thorough    palette optimizer effort (default $pal_effort)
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
  -l LAMBDA                  mix vs noise blend, 0..1 (default $lambda)
  -P 2x2|4x4                 Bayer pattern; also sets histogram cell size
                             (default $pattern). Must be chosen at analyze time.
  -K N                       optimizer targets, 0 = every cell (default $targets)
  -g GAMMA                   metric gamma (default $gamma)
  -y SCALE                   metric luma scale (default $y_scale)
  -n                         light hqdn3d temporal denoise before analysis
  -k WORKDIR                 keep intermediate files (one-shot mode)
  -C                         optimize: resume from existing .stp pens
  -W                         optimize: keep pens, only re-solve weights

Environment: FFMPEG, FFPROBE and PALOPT select the binaries to run.
EOF
    exit 1
}

die() {
    echo "$0: $*" >&2
    exit 1
}

quote() {
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

filt_quote() {
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

case $1 in
analyze|optimize|encode)
    cmd=$1
    shift
    ;;
esac

while getopts "q:e:E:w:H:p:r:t:m:l:P:K:g:y:k:nCWh" opt; do
    case $opt in
    q) quality=$OPTARG; cli_quality=$OPTARG ;;
    e) enc_effort=$OPTARG; cli_enc_effort=$OPTARG ;;
    E) pal_effort=$OPTARG; cli_pal_effort=$OPTARG ;;
    w) width=$OPTARG ;;
    H) height=$OPTARG ;;
    p) par=$OPTARG ;;
    r) fps=$OPTARG ;;
    t) thresh=$OPTARG ;;
    m) min_scene=$OPTARG ;;
    l) lambda=$OPTARG; cli_lambda=$OPTARG ;;
    P) pattern=$OPTARG; cli_pattern=$OPTARG ;;
    K) targets=$OPTARG; cli_targets=$OPTARG ;;
    g) gamma=$OPTARG; cli_gamma=$OPTARG ;;
    y) y_scale=$OPTARG; cli_y_scale=$OPTARG ;;
    k) keepdir=$OPTARG ;;
    n) denoise=1 ;;
    C) continue_opt=1 ;;
    W) weights_only=1; continue_opt=1 ;;
    *) usage ;;
    esac
done
shift $((OPTIND - 1))

[ "$pattern" = 2x2 ] || [ "$pattern" = 4x4 ] || die "pattern must be 2x2 or 4x4"

write_params() {
    {
        echo "width=$(quote "$width")"
        echo "height=$(quote "$height")"
        echo "fps=$(quote "$fps")"
        echo "par=$(quote "$par")"
        echo "pattern=$(quote "$pattern")"
        echo "gamma=$(quote "$gamma")"
        echo "y_scale=$(quote "$y_scale")"
        echo "lambda=$(quote "$lambda")"
        echo "pal_effort=$(quote "$pal_effort")"
        echo "targets=$(quote "$targets")"
        echo "denoise=$(quote "$denoise")"
        echo "nseg=$(quote "$nseg")"
        echo "cuts=$(quote "$cuts")"
        echo "vchain=$(quote "$vchain")"
    } > "$1/params"
}

load_params() {
    [ -f "$1/params" ] || die "no params in $1 (run analyze first)"
    # shellcheck disable=SC1090
    . "$1/params"
    [ -n "$cli_quality" ] && quality=$cli_quality
    [ -n "$cli_enc_effort" ] && enc_effort=$cli_enc_effort
    [ -n "$cli_pal_effort" ] && pal_effort=$cli_pal_effort
    [ -n "$cli_lambda" ] && lambda=$cli_lambda
    [ -n "$cli_pattern" ] && pattern=$cli_pattern
    [ -n "$cli_targets" ] && targets=$cli_targets
    [ -n "$cli_gamma" ] && gamma=$cli_gamma
    [ -n "$cli_y_scale" ] && y_scale=$cli_y_scale
}

probe_dims() {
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
}

build_vchain() {
    vchain="fps=$fps,scale=$width:$height:flags=lanczos,setsar=1"
    if [ "$denoise" = 1 ]; then
        vchain="$vchain,hqdn3d=2:1.5:3:2.25"
    fi
    vchain="$vchain,format=gbrp"
}

detect_cuts() {
    "$FFMPEG" -nostdin -hide_banner -v error -i "$input" -an -sn -dn \
        -vf "$vchain,scdet=t=$thresh,metadata=mode=print:key=lavfi.scd.time:file=$work/scd.txt" \
        -f null - || die "scene detection failed"
    cuts=$(awk -v min="$(awk -v m="$min_scene" -v f="$fps" 'BEGIN { print int(m * f + 0.5) }')" '
        /^frame:/ { split($1, a, ":"); f = a[2] + 0
                    if (f > 0 && f >= last + min) { printf "%s%d", sep, f; sep = "|"; last = f } }
        BEGIN { last = 0 }' "$work/scd.txt" 2>/dev/null)
    nseg=1
    [ -n "$cuts" ] && nseg=$(($(echo "$cuts" | tr -cd '|' | wc -c) + 2))
    echo "$nseg scene(s)${cuts:+, cuts at frames $(echo "$cuts" | tr '|' ' ')}" >&2
}

split_graph() {
    if [ "$nseg" -gt 1 ]; then
        printf '[0:v]%s,segment=frames=%s' "$vchain" "$cuts"
        i=0; while [ $i -lt "$nseg" ]; do printf '[s%d]' $i; i=$((i + 1)); done
        printf ';\n'
    else
        printf '[0:v]%s[s0];\n' "$vchain"
    fi
}

run_analyze() {
    [ -f "$input" ] || die "no such file: $input"
    mkdir -p "$work" || die "cannot create $work"
    probe_dims
    build_vchain
    detect_cuts
    write_params "$work"

    {
        split_graph
        i=0
        while [ $i -lt "$nseg" ]; do
            printf '[s%d]sthist=file=%s:pattern=%s:gamma=%s:y_scale=%s[h%d];\n' \
                $i "$(filt_quote "$work/scene_$i.sth")" "$pattern" "$gamma" "$y_scale" $i
            i=$((i + 1))
        done
    } > "$work/analyze.graph"
    maps=""
    i=0
    while [ $i -lt "$nseg" ]; do
        maps="$maps -map '[h$i]'"
        i=$((i + 1))
    done
    eval "\"\$FFMPEG\" -nostdin -hide_banner -v error -y -i \"\$input\" \
        -/filter_complex \"\$work/analyze.graph\" $maps -f null -" \
        || die "histogram collection failed"
}

run_optimize() {
    load_params "$work"
    i=0
    while [ $i -lt "$nseg" ]; do
        sth="$work/scene_$i.sth"
        stp="$work/scene_$i.stp"
        [ -f "$sth" ] || die "missing $sth (run analyze first)"
        reopt=0
        [ -n "$cli_lambda$cli_pal_effort$cli_pattern$cli_targets$cli_gamma$cli_y_scale$palopt_extra" ] && reopt=1
        [ "$continue_opt" -eq 1 ] && reopt=1
        if [ "$reopt" -eq 0 ] && [ -f "$stp" ] && ! [ "$sth" -nt "$stp" ]; then
            echo "keep $stp" >&2
            i=$((i + 1))
            continue
        fi
        extra=""
        [ "$continue_opt" -eq 1 ] && [ -f "$stp" ] && extra="$extra --continue $(quote "$stp")"
        [ "$weights_only" -eq 1 ] && extra="$extra --weights-only"
        echo "optimizing scene $i..." >&2
        eval "\"\$PALOPT\" -i $(quote "$sth") -o $(quote "$stp") \
            --effort \"\$pal_effort\" --lambda \"\$lambda\" --pattern \"\$pattern\" \
            --targets \"\$targets\" --gamma \"\$gamma\" --y-scale \"\$y_scale\" \
            --seed 1 $extra $palopt_extra" || die "stv-palopt failed for scene $i"
        i=$((i + 1))
    done
}

run_encode() {
    [ -f "$input" ] || die "no such file: $input"
    load_params "$work"
    i=0
    while [ $i -lt "$nseg" ]; do
        [ -f "$work/scene_$i.stp" ] || die "missing $work/scene_$i.stp (run optimize first)"
        i=$((i + 1))
    done

    {
        split_graph
        i=0
        while [ $i -lt "$nseg" ]; do
            printf '[s%d]setpts=PTS-STARTPTS,stdither=file=%s[o%d];\n' \
                $i "$(filt_quote "$work/scene_$i.stp")" $i
            i=$((i + 1))
        done
        i=0; while [ $i -lt "$nseg" ]; do printf '[o%d]' $i; i=$((i + 1)); done
        printf 'concat=n=%d:v=1:a=0[v]\n' "$nseg"
    } > "$work/encode.graph"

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
        -/filter_complex \"\$work/encode.graph\" -map '[v]' \
        -c:v stvq -quality \"\$quality\" -effort \"\$enc_effort\" $audio_opts $ffmpeg_extra \
        -f stv \"\$output\""
}

ffmpeg_extra=""
palopt_extra=""

case $cmd in
analyze)
    [ $# -ge 2 ] || usage
    input=$1
    work=$2
    run_analyze
    ;;
optimize)
    [ $# -ge 1 ] || usage
    work=$1
    shift
    [ "$1" = "--" ] && shift
    for arg; do palopt_extra="$palopt_extra $(quote "$arg")"; done
    run_optimize
    ;;
encode)
    [ $# -ge 3 ] || usage
    input=$1
    work=$2
    output=$3
    shift 3
    [ "$1" = "--" ] && shift
    for arg; do ffmpeg_extra="$ffmpeg_extra $(quote "$arg")"; done
    run_encode
    ;;
all)
    [ $# -ge 2 ] || usage
    input=$1
    output=$2
    shift 2
    [ "$1" = "--" ] && shift
    for arg; do ffmpeg_extra="$ffmpeg_extra $(quote "$arg")"; done
    if [ -n "$keepdir" ]; then
        work=$keepdir
        mkdir -p "$work" || die "cannot create $work"
    else
        work=$(mktemp -d "${TMPDIR:-/tmp}/stv-prep.XXXXXX") || die "cannot create temp dir"
        trap 'rm -rf "$work"' EXIT INT TERM
    fi
    run_analyze
    run_optimize
    run_encode
    ;;
esac
