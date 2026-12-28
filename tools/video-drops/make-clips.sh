#!/usr/bin/env bash
#
# The clips drops.ps1 plays, all from one source, so that only the codec
# differs: H.264, HEVC, VP9 and AV1, each 1080p30, 1080p60 and 2160p30, each
# with and without sound (the same video stream, copied). No clip is kept in
# the repository.
#
#   make-clips.sh [-t SECONDS] [-o DIR] [-m REGEX] [SOURCE]
#
#   SOURCE   a film of at least SECONDS, 2160p60 at best. Without one, Big
#            Buck Bunny 2160p60 is fetched from the Blender Foundation
#            (640 MB; (c) copyright 2008, Blender Foundation,
#            www.bigbuckbunny.org, CC BY 3.0)
#   -t       length, 300 by default
#   -o       where to, ./clips by default
#   -m       only clips whose name matches, such as 'av1|1080p60'
#
# Needs ffmpeg with libx264, libx265, libvpx-vp9 and libsvtav1 or libaom,
# unzip and curl for the source. A key picture every two seconds, two B
# pictures at most, 4:2:0 8 bit, BT.709. 2160p in software takes hours for
# five minutes: run it once, overnight, not on the board.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only
#
set -euo pipefail

seconds=300 out=clips match=. source=
url=https://download.blender.org/demo/movies/BBB/bbb_sunflower_2160p_60fps_normal.mp4.zip
while getopts t:o:m:h o; do
    case $o in
    t) seconds=$OPTARG ;;
    o) out=$OPTARG ;;
    m) match=$OPTARG ;;
    *) sed -n '3,28p' "$0"; exit 1 ;;
    esac
done
shift $((OPTIND - 1))
source=${1:-}
mkdir -p "$out"

if [ -z "$source" ]; then
    source=$out/source-bbb.mp4
    if [ ! -f "$source" ]; then
        curl -fL --retry 3 -o "$out/source-bbb.zip" "$url"
        unzip -p "$out/source-bbb.zip" '*.mp4' > "$source.part"
        mv "$source.part" "$source"
        rm -f "$out/source-bbb.zip"
    fi
fi

have=$(ffmpeg -hide_banner -v error -encoders)
has() { grep -qw "$1" <<<"$have"; }
probe() { ffprobe -v error -select_streams "$1" -show_entries "$2" -of csv=p=0 "$source" | head -1; }
sound=0
[ -n "$(probe a:0 stream=codec_name)" ] && sound=1
long=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$source")
if ! awk -v l="$long" -v s="$seconds" 'BEGIN { exit !(l >= s) }'; then
    echo "$source is $long s long, $seconds wanted: a clip must not be looped" >&2
    exit 1
fi

# the video of one clip: codec, height, frames a second, bit rate in kbit/s
video() {
    local codec=$1 h=$2 fps=$3 rate=$4 to=$5 gop=$(($3 * 2)) enc
    case $codec in
    h264) enc=(-c:v libx264 -preset medium -profile:v high -bf 2 -sc_threshold 0) ;;
    hevc) enc=(-c:v libx265 -preset fast -tag:v hvc1 -x265-params "bframes=2:scenecut=0:log-level=error") ;;
    vp9) enc=(-c:v libvpx-vp9 -deadline good -cpu-used 5 -row-mt 1 -tile-columns 2) ;;
    av1)
        if has libsvtav1; then enc=(-c:v libsvtav1 -preset 9)
        else enc=(-c:v libaom-av1 -cpu-used 8 -row-mt 1 -tiles 2x1); fi ;;
    esac
    ffmpeg -hide_banner -v error -stats -y -t "$seconds" -i "$source" -map 0:v:0 -an \
        -vf "fps=$fps,scale=-2:$h:flags=lanczos,setsar=1" -pix_fmt yuv420p \
        -color_primaries bt709 -color_trc bt709 -colorspace bt709 \
        "${enc[@]}" -b:v "${rate}k" -g "$gop" -movflags +faststart "$to"
}

for size in 1080p30 1080p60 2160p30; do
    h=${size%p*} fps=${size#*p}
    case $size in 1080p30) rate=6000 ;; 1080p60) rate=9000 ;; *) rate=18000 ;; esac
    for codec in h264 hevc vp9 av1; do
        quiet=$codec-$size-quiet.mp4 loud=$codec-$size-sound.mp4
        [[ $quiet =~ $match || $loud =~ $match ]] || continue
        if [ ! -s "$out/$quiet" ]; then
            echo "== $quiet"
            video "$codec" "$h" "$fps" "$rate" "$out/part-$quiet"
            mv "$out/part-$quiet" "$out/$quiet"
        fi
        if [ "$sound" = 1 ] && [ ! -s "$out/$loud" ]; then
            echo "== $loud"
            ffmpeg -hide_banner -v error -y -i "$out/$quiet" -t "$seconds" -i "$source" -map 0:v -map 1:a:0 -c:v copy \
                -c:a aac -b:a 160k -ac 2 -ar 48000 -t "$seconds" -movflags +faststart "$out/part-$loud"
            mv "$out/part-$loud" "$out/$loud"
        fi
    done
done

# what there is, for the script and for the record
{
    echo "["
    first=1
    for f in "$out"/*-quiet.mp4 "$out"/*-sound.mp4; do
        [ -f "$f" ] || continue
        [ "$first" = 1 ] || echo ","
        first=0
        name=$(basename "$f" .mp4)
        IFS=- read -r codec size track <<<"$name"
        frames=$(ffprobe -v error -select_streams v:0 -show_entries stream=nb_frames -of csv=p=0 "$f" | head -1)
        printf '  {"name": "%s", "file": "%s", "codec": "%s", "height": %s, "fps": %s, "sound": %s, "frames": %s, "sha256": "%s"}' \
            "$name" "$(basename "$f")" "$codec" "${size%p*}" "${size#*p}" "$([ "$track" = sound ] && echo true || echo false)" \
            "${frames:-0}" "$(sha256sum "$f" | cut -d' ' -f1)"
    done
    echo
    echo "]"
} > "$out/clips.json"
echo "$(grep -c '"name"' "$out/clips.json") clips in $out"
