#!/bin/sh
# SPDX-License-Identifier: MIT
# Smoke test of the R5 world, run in a Renku VM with R5_ROOT installed and
# build.sh done: starts the world, checks that the five R5 teams run, that
# the R5 screen isn't blank and that Renku's own servers are untouched, then
# shuts the world down with R5's shutdown and checks that only R5 teams went.
# Stops a running R5 world first. One PASS/FAIL line per check; exits 1 on
# any failure.
# usage: sh tests/smoke.sh
ROOT=$(cd "$(dirname "$0")/.." && pwd)
R5_ROOT=${R5_ROOT:-/boot/r5}
LOG=${LOG:-/tmp/r5}
export R5_ROOT LOG
failed=0

check() {	# check NAME COMMAND...
	name=$1; shift
	if "$@"; then echo "PASS $name"; else echo "FAIL $name"; failed=1; fi
}

# "id path" of Renku's long-running teams.
renku_teams() {
	ps | awk -v r="$R5_ROOT/" '
		index($0, r) || /build\/r5(host|audio)/ { next }
		/^\/boot\/system\/(servers\/|Tracker|Deskbar)|sshd -D/ { print $(NF - 3), $1 }' \
		| sort
}

r5_teams() {
	ps | awk -v r="$R5_ROOT/" 'index($0, r) == 1 { print $1 }'
}

r5_count() { r5_teams | wc -l | tr -d ' '; }

debuggers() { ps | grep -c '[D]ebugger'; }

has_r5_team() { r5_teams | grep -q "^$R5_ROOT/$1\$"; }

five_teams() {
	ok=0
	for t in beos/system/servers/app_server beos/system/servers/registrar \
			beos/system/servers/input_server beos/system/Tracker \
			beos/system/Deskbar; do
		has_r5_team "$t" || { echo "  missing: $t"; ok=1; }
	done
	return $ok
}

# At least 4 colours in the R5 frame buffer (a blank screen has 1).
screen_not_blank() {
	"$ROOT/build/r5shot" "$LOG/smoke.ppm" > /dev/null 2>&1 || return 1
	set -- $(head -c 20 "$LOG/smoke.ppm" | tr '\n' ' ')
	[ "$1" = P6 ] || return 1
	colours=$(tail -c $(($2 * $3 * 3)) "$LOG/smoke.ppm" | od -An -v -tx1 -w3 \
		| sort -u | head -8 | wc -l)
	echo "  $colours+ colours in $2x$3"
	[ "$colours" -ge 4 ]
}

wait_until() {	# wait_until SECONDS COMMAND...
	n=$1; shift
	while [ "$n" -gt 0 ]; do
		"$@" && return 0
		sleep 1; n=$((n - 1))
	done
	return 1
}

no_r5_left() {
	[ "$(r5_count)" = 0 ] && ! ps | grep -q '[b]uild/r5\(host\|audio\)'
}

sh "$ROOT/stop-r5.sh"
sleep 1
rm -f "$LOG"/crash-*.log
before=$(renku_teams)
debuggers_before=$(debuggers)

sh "$ROOT/run-r5.sh" > "$LOG/smoke-run.log" 2>&1
check "R5 world started (run-r5.sh)" grep -q "Deskbar is team" "$LOG/smoke-run.log"
wait_until 30 five_teams > /dev/null
sleep 5
check "five R5 teams running" five_teams
check "R5 screen not blank" screen_not_blank
check "Renku teams untouched after start" [ "$(renku_teams)" = "$before" ]

sh "$ROOT/run-r5.sh" beos/bin/shutdown > /dev/null 2>&1
check "R5 shutdown ended the R5 world and r5host" wait_until 60 no_r5_left
check "Renku teams untouched after shutdown" [ "$(renku_teams)" = "$before" ]
check "no Debugger started" [ "$(debuggers)" = "$debuggers_before" ]
# Known: R5's audio_server finds no old-API sound device and crashes on exit.
ls "$LOG"/crash-audio_server-*.log > /dev/null 2>&1 &&
	echo "note: audio_server crashed on exit (known, see NOTES.md Sound)"
check "no crash reports" [ -z "$(ls "$LOG"/crash-*.log 2>/dev/null \
	| grep -v /crash-audio_server-)" ]

[ $failed = 0 ] && echo "smoke: all passed" || echo "smoke: FAILED"
exit $failed
