#!/bin/sh
# SPDX-License-Identifier: MIT
# Seamless mode test on 64-bit Renku (x86_64, r5run), run in a VM with
# R5_ROOT installed, build.sh and x64/build.sh done and build/seamlessprobe
# built (g++ -o build/seamlessprobe tests/seamlessprobe.cpp -lbe).
# Part 1 starts the world in a window, opens StyledEdit and Terminal and
# switches to seamless mode with R5 frames at run time ('r5sl' to r5host);
# part 2 switches on again and changes to Renku frames at run time; part 3
# starts the world in seamless mode with the automatic frame choice, which
# picks Renku frames without a compositor. Checks:
#   R5's screen size equals Renku's; one r5host window per visible R5
#   window, at its frame including the tab (R5 frames) or around R5's
#   content frame (Renku frames); each shows the frame buffer's pixels
#   there; an R5 drag of Terminal's tab (R5 frames) or a move of its Renku
#   window (Renku frames) moves both; switching back gives one window,
#   R5's previous mode and every R5 window on R5's screen (Terminal was
#   moved where the windowed mode doesn't reach); no crash reports.
# Other Renku windows must not overlap the R5 windows (top left of the
# screen, where R5 opens them): they may cover them, and the pixel check
# then fails (seen with a Tracker window of Renku's own).
# Stops a running R5 world first, and the world at the end. r5host's
# settings file is put back as it was. One PASS/FAIL line per check;
# exits 1 on any failure.
# usage: sh tests/seamless64.sh
ROOT=$(cd "$(dirname "$0")/.." && pwd)
R5_ROOT=${R5_ROOT:-/boot/r5}
LOG=${LOG:-/tmp/r5}
PROBE=$ROOT/build/seamlessprobe
HOST=application/x-vnd.idumych-r5host
SETTINGS=$(finddir B_USER_SETTINGS_DIRECTORY)/r5host_settings
export R5_ROOT LOG
mkdir -p "$LOG"
failed=0

check() {	# check NAME COMMAND...
	name=$1; shift
	if "$@"; then echo "PASS $name"; else echo "FAIL $name"; failed=1; fi
}

wait_until() {	# wait_until SECONDS COMMAND...
	n=$1; shift
	while [ "$n" -gt 0 ]; do
		"$@" > /dev/null 2>&1 && return 0
		sleep 1; n=$((n - 1))
	done
	"$@"	# once more, with its output
}

r5_team_running() {
	ps | awk -v p="$R5_ROOT/$1" '$1 ~ /r5run$/ && $2 == p { f = 1 } END { exit !f }'
}

world_up() { r5_team_running beos/system/Deskbar && r5_team_running beos/system/Tracker; }

# seamless on|off: r5host's run-time switch.
seamless() {
	[ "$1" = on ] && on=true || on=false
	hey "$HOST" r5sl with on=$on > /dev/null 2>&1
}

# frame r5|renku: r5host's frame style, changed at run time.
frame() { hey "$HOST" r5sl with frame=$1 > /dev/null 2>&1; }

start_world() {
	sh "$ROOT/stop-r5.sh"; sleep 1
	sh "$ROOT/run-r5.sh" > "$LOG/seamless-run.log" 2>&1
	wait_until 60 world_up > /dev/null
	sleep 5
}

open_apps() {
	sh "$ROOT/run-r5.sh" beos/apps/StyledEdit > /dev/null 2>&1
	sh "$ROOT/run-r5.sh" beos/apps/Terminal > /dev/null 2>&1
	sleep 4
}

# The R5 screen size now: "W H".
r5_size() { "$PROBE" list | awk '/^R5 screen/ { split($3, s, "x"); print s[1], s[2] }'; }

# Drags R5's Terminal window (the front one) by its tab, in R5 as a user would, towards
# the bottom right of Renku's screen, beyond a smaller windowed mode.
move_dragged() {
	set -- $(r5_size)
	at=$(dragged_at)
	[ -n "$at" ] || return 1
	set -- $1 $2 $at
	"$PROBE" drag $(($3 + 30)) $(($4 + 8)) $(($1 - 60)) $(($2 - 30))
}

# Moves Terminal's Renku window (Renku frames) so that its content starts
# near the bottom right corner, as a user dragging Renku's tab would.
move_renku_window() {
	set -- $(r5_size)
	hey "$HOST" set Frame of Window '"Terminal 1"' to \
		"BRect($(($1 - 100)),$(($2 - 40)),$(($1 + 488)),$(($2 + 358)))" > /dev/null 2>&1
}

# r5host's log says it uses Renku frames since the last switch.
renku_frames_logged() {
	tail -n 20 "$LOG/r5host.log" | grep "r5host: seamless mode on\|r5host: .* frames" \
		| tail -1 | grep -q "Renku frames"
}

# "left top" of Terminal's footprint in R5.
dragged_at() {
	"$PROBE" list | sed -n 's/^  R5 .*footprint \(-*[0-9]*\),\(-*[0-9]*\)-.* "Terminal 1"$/\1 \2/p' | head -1
}

# Terminal's footprint starts right of and below the middle of the screen.
dragged_moved() {
	set -- $(r5_size) $(dragged_at)
	echo "  Terminal at $3,$4"
	[ -n "$4" ] && [ "$3" -gt $(($1 / 2)) ] && [ "$4" -gt $(($2 / 2)) ]
}

# Renku's screen saver covers every window: the pixel check can't pass
# while it runs (nothing in the test counts as Renku input).
screen_saver_note() {
	ps | grep -q "[s]creen_blanker" &&
		echo "  note: Renku's screen saver is running (screen_blanker); the pixel check sees it"
}

seamless_checks() {	# seamless_checks PART r5|renku
	check "$1: R5 screen size equals Renku's" wait_until 25 "$PROBE" size
	check "$1: one r5host window per R5 window, $2 frames" wait_until 10 "$PROBE" windows $2
	sleep 1
	screen_saver_note
	check "$1: r5host windows show the frame buffer" wait_until 5 "$PROBE" pixels 97 $2
}

[ -x "$PROBE" ] || { echo "seamless: build $PROBE first"; exit 1; }
saved_settings=
[ -f "$SETTINGS" ] && saved_settings=$(cat "$SETTINGS")
rm -f "$LOG"/crash-*.log

# Part 1: windowed start, seamless with R5 frames at run time, back.
echo "seamless 0" > "$SETTINGS"
unset R5HOST_SEAMLESS
export R5HOST_SEAMLESS_FRAME=r5
start_world
check "part 1: world started in a window" world_up
windowed=$(r5_size)
echo "  windowed mode: $windowed"
open_apps
seamless on
seamless_checks "part 1" r5
move_dragged
sleep 2
check "part 1: Terminal dragged in R5, its r5host window follows" wait_until 5 "$PROBE" windows r5
check "part 1: Terminal is where it was dragged" dragged_moved
seamless off
check "part 1: back to one window, R5 mode $windowed, windows on screen" \
	wait_until 25 "$PROBE" single $windowed

# Part 2: seamless again, then Renku frames at run time, back.
seamless on
check "part 2: seamless again, R5 frames" wait_until 25 "$PROBE" windows r5
frame renku
check "part 2: r5host logs Renku frames" wait_until 10 renku_frames_logged
seamless_checks "part 2" renku
move_renku_window
sleep 2
check "part 2: Terminal's Renku window moved, R5 follows" wait_until 5 "$PROBE" windows renku
check "part 2: Terminal is where it was moved" dragged_moved
seamless off
check "part 2: back to one window, R5 mode $windowed, windows on screen" \
	wait_until 25 "$PROBE" single $windowed

# Part 3: start in seamless mode, frames chosen automatically.
export R5HOST_SEAMLESS=1 R5HOST_SEAMLESS_FRAME=auto
start_world
check "part 3: world started in seamless mode" world_up
check "part 3: auto picks Renku frames (no compositor)" wait_until 25 renku_frames_logged
open_apps
seamless_checks "part 3" renku

sh "$ROOT/stop-r5.sh"
if [ -n "$saved_settings" ]; then
	echo "$saved_settings" > "$SETTINGS"
else
	rm -f "$SETTINGS"
fi
ls "$LOG"/crash-audio_server-*.log > /dev/null 2>&1 &&
	echo "note: audio_server crashed (known, see NOTES.md Sound)"
check "no crash reports" [ -z "$(ls "$LOG"/crash-*.log 2>/dev/null \
	| grep -v /crash-audio_server-)" ]

[ $failed = 0 ] && echo "seamless: all passed" || echo "seamless: FAILED"
exit $failed
