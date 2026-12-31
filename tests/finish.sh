#!/bin/sh
# finish.sh DRAWN DIR: what becomes of saved clips when the recorder stops, is told to end, or
# is killed, with real programs. DRAWN is the recorder with drawn frames.
T=$1 D=$2
rm -rf "$D"
mkdir -p "$D/run" "$D/config/trophy-clips" "$D/clips"
chmod 700 "$D/run"
export XDG_RUNTIME_DIR="$D/run" XDG_CONFIG_HOME="$D/config" XDG_STATE_HOME="$D/state" XDG_CACHE_HOME="$D/cache"
export DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent PIPEWIRE_REMOTE=none DISPLAY= WAYLAND_DISPLAY=
unset TROPHY_SOCKET
cat > "$D/config/trophy-clips/config" <<C
dir = $D/clips
seconds = 20
encoder = software
codec = h264
light = 1
shortcut = none
sounds = 0
save_codec = h264
save_effort = slow
save_quality = high
C

die()
{
    echo "FAILED: $*"
    tail -n 40 "$D/state/trophy-clips/diary.log"
    kill -9 $A $B $C 2> /dev/null
    exit 1
}
# until TENTHS COMMAND...: whether that works within the time
until_ok()
{
    n=$1
    shift
    while ! "$@" > /dev/null 2>&1
    do
        n=$((n - 1))
        [ $n -gt 0 ] || return 1
        sleep 0.1
    done
}
gone() { ! kill -0 "$1" 2> /dev/null; }
clips() { find "$D/clips" -name '*.mp4' | wc -l; }
waiting() { find "$D/clips" "$D/cache" -name '.waiting-*' | wc -l; }
tries() { for f in "$D"/clips/.trophy-queue/.waiting-*; do od -An -tu1 -j8 -N1 "$f"; done | tr -d ' \n'; }
finishing() { "$T" status 2> /dev/null | grep -q "^left=[1-9]"; }
recording() { "$T" status 2> /dev/null | grep -q "^buffered_seconds=[3-9]"; }

echo "- stopped with two clips: another recorder can start at once"
"$T" run 2> "$D/a.log" & A=$!
until_ok 100 recording || die "it does not record"
sleep 7
"$T" save --no-wait || die "no clip 1"
sleep 5
"$T" save --no-wait || die "no clip 2"
"$T" stop || die "not stopped"
until_ok 30 finishing || die "nobody finishes the clips"
grep -q '^stopped$' "$D/a.log" || die "it does not say that it stopped"
"$T" run 2> "$D/b.log" & B=$!
until_ok 80 recording || die "no second recorder"
gone $A && die "the first one was done too early for this test"

echo "- the computer goes off: the second one ends at once, its clip waits for the next time"
"$T" save --no-wait || die "no clip 3"
kill -TERM $B
until_ok 30 gone $B || die "it did not end"
[ "$(waiting)" -ge 1 ] || die "the clip is not on the drive"
[ "$(find "$D/cache" -name '.waiting-*' | wc -l)" = 0 ] || die "the queue is not next to the clips"

echo "- the terminal closes: the first one goes on"
kill -HUP $A
sleep 1
gone $A && die "it ended"
until_ok 2400 gone $A || die "it never ends"
[ "$(clips) $(waiting) $(tries)" = "2 1 0" ] || die "clips, waiting, tries: $(clips) $(waiting) $(tries), not 2 1 0"

echo "- finishing the rest, told to leave it, which does not count as a try"
"$T" finish & C=$!
until_ok 50 finishing || die "it does not finish the rest"
sleep 1
kill -TERM $C
until_ok 30 gone $C || die "it did not end"
[ "$(clips) $(waiting) $(tries)" = "2 1 0" ] || die "clips, waiting, tries: $(clips) $(waiting) $(tries), not 2 1 0"

echo "- killed, and then until it is done"
"$T" finish & C=$!
until_ok 50 finishing || die "it does not finish the rest"
sleep 1
kill -9 $C
until_ok 30 gone $C
[ "$(tries)" = 1 ] || die "a try that ended by force does not count"
sed -i "s/^save_codec.*/save_codec = copy/; s|^dir = .*|dir = $D/clips/new|" "$D/config/trophy-clips/config" # that is for new clips
"$T" finish || die "it could not be finished"
[ "$(clips) $(waiting)" = "3 0" ] || die "clips, waiting: $(clips) $(waiting), not 3 0"
[ -e "$D/clips/.trophy-queue" ] && die "the empty queue is still there"
grep "it is saved as was set then" "$D/state/trophy-clips/diary.log" | tail -n 1 | grep -q "h264, high, slow" || die "it was saved in another way"
sed -i "s/^save_codec.*/save_codec = h264/; s|^dir = .*|dir = $D/clips|" "$D/config/trophy-clips/config"
find "$D/clips" -name '*.part' | grep -q . && die "something is left behind"
grep -q "error\|crashed" "$D/state/trophy-clips/diary.log" && die "errors in the diary"

echo "- 16 clips can wait, while another program has its turn"
"$T" run 2> "$D/c.log" & A=$!
until_ok 100 recording || die "it does not record"
exec 9> "$D/cache/trophy-clips/.compressing"
flock -n 9 || die "somebody else has the turn"
n=0
while [ $n -lt 16 ]
do
    sleep 0.5
    "$T" save --no-wait || die "only $n clips can wait"
    n=$((n + 1))
done
sleep 0.5
"$T" save --no-wait 2> /dev/null && die "17 clips can wait"
grep -q "16 saves are already waiting" "$D/state/trophy-clips/diary.log" || die "it does not say why not"
kill -9 $A
until_ok 30 gone $A
rm -rf "$D"
echo "all fine"
