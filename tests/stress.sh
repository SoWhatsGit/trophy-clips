#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# What recording costs and how good "Efficient" clips of it look, with whatever is on the
# screen: start a game, find something with much detail and motion, and keep playing.
#
#   tests/stress.sh [SECONDS]       records that long (30), then compares ways to save it
#   tests/stress.sh CLIP            only compares, with a recording made earlier
#
# FPS=120, ENCODER=nvenc|vaapi|software and BUILD=folder change what is used. It leaves
# recording.mp4 and the clips in ~/Videos/trophy-stress to look at.
set -u
cd "$(dirname "$0")/.." || exit
build=$(realpath "${BUILD:-build-rel}") out=${OUT:-$HOME/Videos/trophy-stress} fps=${FPS:-60}
kms=/usr/lib/trophy-clips/trophy-clips-kms
[ -x "$build/squeeze" ] || { echo "build it first, see CLAUDE.md"; exit 1; }
mkdir -p "$out"

record() # SECONDS
{
    if [ -z "${ENCODER:-}" ] && compgen -G "/sys/class/power_supply/BAT*" >/dev/null; then
        echo "This is a laptop: say which encoder with ENCODER=nvenc or software. Trying them"
        echo "all may hang a GPU that drives the screen."
        exit 1
    fi
    if "$build/trophy-clips" status >/dev/null 2>&1; then
        echo "Trophy is recording already and would be measured too: stop it with \"trophy-clips stop\"."
        exit 1
    fi
    [ -x $kms ] && export TROPHY_KMS_HELPER=${TROPHY_KMS_HELPER:-$kms}
    tmp=$(mktemp -d); export TROPHY_SOCKET=$tmp/socket
    trap 'kill $pid 2>/dev/null; wait 2>/dev/null; rm -r "$tmp"' EXIT
    # single: only what you hear. The bitrate is as high as the encoder goes, up to 200 Mb/s.
    printf '%s\n' "dir = $tmp" "name = recording" "game_folders = off" "shortcut = none" "audio = single" \
        "seconds = $(($1 + 2))" "fps = $fps" "bitrate = 200000" "codec = hevc" "encoder = ${ENCODER:-auto}" \
        "save_codec = copy" >"$tmp/config"
    "$build/trophy-clips" run --config "$tmp/config" >"$tmp/log" 2>&1 &
    pid=$!
    for _ in $(seq 50); do
        "$build/trophy-clips" status 2>/dev/null | grep -q '^size=[1-9]' && break
        sleep .2
    done
    grep '^recording' "$tmp/log" || { cat "$tmp/log"; exit 1; }
    echo "Starting in 5 seconds: go back to the game."
    sleep 5
    ticks() { for p in $pid $(pgrep -P $pid); do cat /proc/"$p"/stat; done | sed 's/.*) //' | awk '{n += $12 + $13} END {print n}'; }
    lost() { "$build/trophy-clips" status | sed -n 's/^dropped=//p'; }
    local a b gpu=0 enc=0 l
    l=$(lost) a=$(ticks)
    for _ in $(seq "$1"); do
        sleep 1
        # the busiest one: the graphics card
        gpu=$((gpu + $(cat /sys/class/drm/card*/device/gpu_busy_percent 2>/dev/null | sort -n | tail -1)))
        enc=$((enc + $(cat /sys/class/drm/card*/device/vcn_busy_percent 2>/dev/null | sort -n | tail -1)))
    done
    b=$(ticks)
    echo "Recording took $(((b - a) * 100 / $1 / $(getconf CLK_TCK)))% of one core (of $(nproc)); $(($(lost) - l)) pictures lost."
    [ $gpu -gt 0 ] && echo "AMD GPU, all programs together: $((gpu / $1))% busy, its video encoder $((enc / $1))%."
    "$build/trophy-clips" save "$1" || exit 1
    "$build/trophy-clips" stop
    wait $pid
    if [ -e "$out/recording.mp4" ]; then # keep the one from before
        out=$out-$(date +%H%M%S)
        mkdir -p "$out"
    fi
    mv "$tmp"/recording*.mp4 "$out/recording.mp4"
}

if [ -f "${1:-}" ]; then
    ref=$(realpath "$1")
else
    record "${1:-30}"
    ref=$out/recording.mp4
fi

# An encoder can go wrong without a word, and then all the numbers mean nothing.
bad=$(nice -n 10 ffmpeg -v error -hwaccel none -i "$ref" -map 0:v -f null - 2>&1 | wc -l)
if [ "$bad" != 0 ]; then
    echo "$ref is DAMAGED: the decoder complains $bad times. Look at it; nothing here counts."
    exit 1
fi

# Nor does the recorder know if it takes the same picture again and again. In a menu many
# are alike, but not in a game.
read -r new all < <(nice -n 10 ffmpeg -v error -hwaccel none -i "$ref" -map 0:v -vf scale=640:-2,mpdecimate \
    -fps_mode passthrough -f framehash - | grep -vc '^#' | tr '\n' ' '
    ffprobe -v error -select_streams v:0 -count_packets -show_entries stream=nb_read_packets -of csv=p=0 "$ref")
echo "$new of $all pictures differ from the one before: in a game that should be nearly all."

IFS=, read -r w h secs < <(ffprobe -v error -select_streams v:0 -show_entries stream=width,height,duration -of csv=p=0 "$ref")
echo
echo "$ref: ${w}x$h, ${secs%.*} s, $(($(stat -c %s "$ref") / 1000000)) MB"
echo "VMAF compares each clip with that recording: 100 is the same, above 95 hard to tell apart."
echo "\"Worst\" is the picture that only 1 in 100 are worse than. PSNR, in dB,"
echo "is the plain error, in case the two disagree."
printf '%-24s %8s %8s %6s %6s %6s\n' "" MB "took s" VMAF worst PSNR
model=version=vmaf_v0.6.1; [ "$h" -gt 1440 ] && model=version=vmaf_4k_v0.6.1
# as big as 250 MB for two minutes
mb=$(awk "BEGIN {printf \"%.0f\", $secs * 250 / 120}")
for how in "high normal 0" "balanced normal 0" "small normal 0" "high normal $mb" "high fast $mb" "high normal $((mb / 2))"; do
    read -r quality effort limit <<<"$how"
    name="$quality $effort"; [ "$limit" != 0 ] && name+=" $limit MB"
    clip="$out/${name// /-}.mp4"
    r=$("$build/squeeze" "$ref" "$clip" "${CODEC:-hevc}" "$quality" "$effort" "$limit") || exit 1
    log=$(mktemp)
    nice -n 10 ffmpeg -v error -i "$clip" -i "$ref" -lavfi "[0:v]setpts=PTS-STARTPTS,format=yuv420p[a];[1:v]setpts=PTS-STARTPTS,format=yuv420p[b];[a][b]libvmaf=model=$model:n_subsample=5:n_threads=$((($(nproc) + 1) / 2)):feature=name=psnr:log_fmt=csv:log_path=$log" -f null - || exit 1
    v=$(awk -F, 'NR == 1 {for (i = 1; i <= NF; i++) {if ($i == "vmaf") c = i; if ($i == "psnr_y") p = i}; next} $c != "" {print $c, $p}' "$log" | sort -n |
        awk '{v[NR] = $1; n += $1; p += $2} END {i = int(NR / 100) + 1; printf "%.1f %.1f %.1f", n / NR, v[i], p / NR}')
    rm "$log"
    # shellcheck disable=SC2086
    printf '%-24s %8s %8s %6s %6s %6s\n' "$name" $r $v
done
echo "The clips are in $out."
