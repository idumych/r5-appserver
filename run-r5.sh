#!/bin/sh
# SPDX-License-Identifier: MIT
# Boots the R5 world in a Renku window, in the order of R5's Bootscript:
# r5host (the window), app_server (waits for its "picasso" thread),
# registrar ("_roster_thread_"), then input_server, which the app_server
# launches itself ("_input_server_event_loop_"), media_server, Tracker and
# Deskbar. r5audio plays the R5 world's sound.
# Logs go to $LOG (default /tmp/r5).
# usage: run-r5.sh [program...]  runs only these R5 programs (paths relative
#                                 to R5_ROOT, e.g. beos/system/servers/registrar)
# A restart from R5 (_kshutdown_) runs this with R5's environment: r5host
# and the tools here need Renku's.
unset LD_PRELOAD LIBRARY_PATH ADDON_PATH
PATH=/bin:/boot/system/bin
R5_ROOT=${R5_ROOT:-/boot/r5}
HERE=$(cd "$(dirname "$0")" && pwd)
LOG=${LOG:-/tmp/r5}
R5_BOOT=$HERE/run-r5.sh
export R5_ROOT R5_BOOT
mkdir -p "$LOG"

running() { ps | grep -v grep | grep -q "$1"; }

# waitfor THREAD TEAM [SECONDS]: waits until TEAM has a thread named THREAD.
# Renku's own servers use some of the same thread names, so the search is
# limited to the team.
waitfor() {
	n=0
	while [ $n -lt "${3:-20}" ]; do
		ps -a | awk -v t="$2" -v n="$1" '
			/^Thread / { next }
			NF >= 5 && $(NF - 3) == t && $(NF - 2) ~ /^[0-9]+$/ { in_team = 1; next }
			NF == 0 { if (seen_threads) in_team = 0; seen_threads = in_team; next }
			in_team && index($0, n " ") == 1 { found = 1 }
			END { exit !found }' && return 0
		kill -0 "$2" 2>/dev/null || { echo "run-r5: $2 died before $1" >&2; return 1; }
		sleep 1
		n=$((n + 1))
	done
	echo "run-r5: no $1 in team $2" >&2
	return 1
}

# R5's environment, from its beos/system/boot/SetupEnvironment. HOME is
# mapped into R5_ROOT by the shim; paths that the runtime loader or exec use
# are not mapped, so they name R5_ROOT's directories. Renku's libroot must
# win over R5's copy in beos/system/lib, so an app's own %A/lib comes last.
r5_environment() {
	R=$R5_ROOT
	export HOME=/boot/home SHELL=$R/beos/bin/sh USER=baron GROUP=users
	export BE_HOST_CPU=x86 BUILDHOME=/boot/develop
	export PATH=.:$R/home/config/bin:$R/beos/bin:$R/apps:$R/preferences:$R/beos/apps:$R/beos/preferences
	export LIBRARY_PATH=$R/home/config/lib:$R/lib:/boot/system/lib:%A/lib
	export ADDON_PATH=%A/add-ons:$R/home/config/add-ons:$R/beos/system/add-ons
	export LD_PRELOAD=$R/lib/libr5shim.so
}

# launch PATH: starts an R5 program from R5_ROOT; its team id is in $team.
launch() {
	name=$(basename "$1")
	(cd "$R5_ROOT" && r5_environment && exec "$R5_ROOT/$1") < /dev/null > "$LOG/$name.log" 2>&1 &
	team=$!
	echo "run-r5: $name is team $team"
}

running "build/r5host" || {
	nohup "$HERE/build/r5host" < /dev/null > "$LOG/r5host.log" 2>&1 &
	sleep 2
}
# r5audio plays the R5 world's sound (shim/media.c) through Renku's.
running "build/r5audio" ||
	nohup "$HERE/build/r5audio" < /dev/null > "$LOG/r5audio.log" 2>&1 &

if [ $# -gt 0 ]; then
	for p in "$@"; do launch "$p"; sleep 2; done
	exit 0
fi

SERVERS=beos/system/servers
launch $SERVERS/app_server
waitfor picasso $team 120 || exit 1
launch $SERVERS/registrar
waitfor _roster_thread_ $team 30 || exit 1
# The app_server starts input_server once the registrar is up.
n=0
until ps | grep -v grep | grep -q "$R5_ROOT/$SERVERS/input_server\|$SERVERS/input_server"; do
	[ $n -ge 30 ] && { echo "run-r5: no input_server" >&2; break; }
	sleep 1; n=$((n + 1))
done
# R5's media servers save their settings when they quit. The R5 world is
# killed instead, which leaves empty files media_server calls damaged.
find "$R5_ROOT/home/config/settings/Media" -name 'M*Manager' -size 0 \
	-exec rm {} + 2>/dev/null
# media_server starts media_addon_server itself.
launch $SERVERS/media_server
# libmidi2 (MidiPlayer, BMidiPort apps) needs it, else it calls debugger().
launch $SERVERS/midi_server
launch beos/system/Tracker
sleep 1
launch beos/system/Deskbar
