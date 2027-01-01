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
# On 64-bit Renku (x86_64) every R5 team is an r5run process running R5's
# binaries with R5's own libraries (x64/): "r5run R5_ROOT/beos/...". The
# R5 environment goes to r5run as R5ENV_* variables, in R5's own paths.
unset LD_PRELOAD LIBRARY_PATH ADDON_PATH
PATH=/bin:/boot/system/bin
R5_ROOT=${R5_ROOT:-/boot/r5}
HERE=$(cd "$(dirname "$0")" && pwd)
LOG=${LOG:-/tmp/r5}
R5_BOOT=$HERE/run-r5.sh
export R5_ROOT R5_BOOT
mkdir -p "$LOG"
ARCH=$(getarch)
if [ "$ARCH" = x86_64 ]; then
	[ -x "$HERE/build/r5run" ] ||
		{ echo "run-r5: no $HERE/build/r5run; build it with x64/build.sh" >&2; exit 1; }
	# A team's args (what ps shows and R5 world scripts match) hold only 63
	# characters and the kernel keeps the path r5run was started by: start
	# it through a short link so "/tmp/r5run R5_ROOT/beos/..." fits.
	# R5RUN tells r5run which path to use for the teams it starts itself.
	R5RUN=/tmp/r5run
	ln -sfn "$HERE/build/r5run" "$R5RUN"
	export R5RUN
fi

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

# 64-bit: R5's SetupEnvironment as it is, in R5's paths (r5run maps
# /boot/beos, /boot/home... into R5_ROOT). r5run itself keeps Renku's.
r5run_environment() {
	export R5ENV_HOME=/boot/home R5ENV_SHELL=/bin/sh R5ENV_USER=baron
	export R5ENV_GROUP=users R5ENV_BE_HOST_CPU=x86 R5ENV_BUILDHOME=/boot/develop
	export R5ENV_BETOOLS=/boot/develop/tools/gnupro/bin
	export R5ENV_BELIBRARIES=/boot/develop/lib/x86
	export R5ENV_BE_C_COMPILER=gcc R5ENV_BE_CPLUS_COMPILER=g++ R5ENV_BE_LINKER=ld
	export R5ENV_PATH=.:/boot/home/config/bin:/bin:/boot/apps:/boot/preferences:/boot/beos/apps:/boot/beos/preferences:/boot/develop/tools/gnupro/bin
	export R5ENV_LIBRARY_PATH=%A/lib:/boot/home/config/lib:/boot/beos/system/lib
	export R5ENV_ADDON_PATH=%A/add-ons:/boot/home/config/add-ons:/boot/beos/system/add-ons
	export R5ENV_PWD=/boot
}

# launch PATH: starts an R5 program from R5_ROOT; its team id is in $team.
launch() {
	name=$(basename "$1")
	if [ "$ARCH" = x86_64 ]; then
		(cd "$R5_ROOT" && r5run_environment && exec "$R5RUN" "$R5_ROOT/$1") < /dev/null > "$LOG/$name.log" 2>&1 &
	else
		(cd "$R5_ROOT" && r5_environment && exec "$R5_ROOT/$1") < /dev/null > "$LOG/$name.log" 2>&1 &
	fi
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
# r5windows keeps the R5 window list for r5host's seamless mode
# (tools/r5windows.cpp); it idles until r5host turns seamless mode on.
# It is an R5 program, so it runs from R5_ROOT: install or update it there.
# A 64-bit build can't compile it, so start the installed copy then.
if [ -f "$HERE/build/r5windows" ]; then
	cmp -s "$HERE/build/r5windows" "$R5_ROOT/beos/system/servers/r5windows" ||
		cp "$HERE/build/r5windows" "$R5_ROOT/beos/system/servers/r5windows"
fi
if [ -f "$R5_ROOT/beos/system/servers/r5windows" ]; then
	launch beos/system/servers/r5windows
else
	echo "run-r5: no r5windows in $R5_ROOT, seamless mode unavailable" >&2
fi
