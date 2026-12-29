#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Stand-in for hicar-view in the tests (there is no VPU here): reads --file F or stdin to the end,
# keeps a copy in $FAKE_VIEW_OUT if that is set, and logs a RESULT line with the byte count the
# way hicar-view does, so that the probe and start.sh can be tested around it.
# (12) With --audio it stands in for the audio player: the input goes to $FAKE_AUDIO_OUT and the
# RESULT line says PLAYED, as hicar-view --audio does.
log=; file=; audio=; args="$*"
while [ $# -gt 0 ]; do
    case "$1" in
        --log) log=$2; shift ;;
        --file) file=$2; shift ;;
        --audio) audio=$2; shift ;;
        --seconds) secs=$2; shift ;;
    esac
    shift
done
# (14.1) as hicar-view: "--seconds 0" ends it at the first data (it is a limit, not "no limit")
if [ "${secs:-}" = 0 ]; then
    head -c 1 > /dev/null
    [ -n "$log" ] && { echo "[   0.000] view: args: $args" >> "$log"; echo "[   0.000] view: RESULT SHOWN: fake viewer, ended at once (--seconds 0)" >> "$log"; }
    exit 0
fi
input() { if [ -n "$file" ]; then cat "$file"; else cat; fi; }
out=${FAKE_VIEW_OUT:-}; [ -n "$audio" ] && out=${FAKE_AUDIO_OUT:-}
if [ -n "$out" ] && [ -n "$audio" ]; then
    case "$log" in *.nav) out=$out.nav ;; *.voice) out=$out.voice ;; esac
fi
# (12.2) players follow one another in a run: each one's input is added to the file
if [ -n "$out" ] && [ -n "$audio" ]; then n=$(input | tee -a "$out" | wc -c)
elif [ -n "$out" ]; then input > "$out"; n=$(wc -c < "$out"); else n=$(input | wc -c); fi
n=$(echo "$n" | tr -cd '0-9')
if [ -n "$audio" ]; then
    [ -n "$log" ] && { echo "[   0.000] view: args: $args" >> "$log"; echo "[   0.000] view: RESULT PLAYED: fake player, $n bytes; focus fake" >> "$log"; }
else
    [ -n "$log" ] && { echo "[   0.000] view: args: $args" >> "$log"; echo "[   0.000] view: RESULT SHOWN: fake viewer, $n bytes" >> "$log"; }
fi
exit "${FAKE_VIEW_EXIT:-0}"
