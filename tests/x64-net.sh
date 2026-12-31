#!/bin/sh
# SPDX-License-Identifier: MIT
# R5's networking in r5run (x64/r5net.c), with R5's own programs, on 64-bit
# Renku, all on 127.0.0.1: ftp against R5's ftpd (login, ls, get, put),
# telnet as a raw TCP client, and a pipe through R5's sh.
#   sh tests/x64-net.sh [path/to/r5run]
# Needs the R5 tree at $R5_ROOT (default /boot/r5) and nothing on ports 21
# and 8021. Writes R5's network settings file (ftpd's user) if it has none.

R=$(cd "$(dirname "${1:-build/r5run}")" && pwd)/$(basename "${1:-build/r5run}")
ROOT=${R5_ROOT:-/boot/r5}
B=$ROOT/beos/bin
T=$ROOT/home/x64-net-test
export R5RUN_QUIET=1 R5ENV_SHELL=/bin/sh R5ENV_HOME=/boot/home
FAILED=0

check() {	# name expected actual
	if [ "$2" = "$3" ]; then
		echo "ok   $1"
	else
		echo "FAIL $1: expected [$2], got [$3]"
		FAILED=$((FAILED + 1))
	fi
}

rm -rf "$T"
mkdir -p "$T"
echo hello-r5-net > "$T/get.txt"
SETTINGS=$ROOT/home/config/settings/network
[ -f "$SETTINGS" ] ||
	printf 'GLOBAL:\n\tUSERNAME = baron\n\tPASSWORD = \n' > "$SETTINGS"

# R5's pipe() (pipefs) through R5's sh
check "pipe through sh" "3" \
	"$("$R" "$B/sh" -c "echo a b c | $B/wc -w" 2>/dev/null | tr -d ' ')"

# ftp against ftpd: ftpd forks a team per connection (_b_pre/post_accept)
"$R" "$B/ftpd" </dev/null >/dev/null 2>&1 &
FTPD=$!
sleep 2
OUT=$(printf 'user baron x\ncd /boot/home/x64-net-test\nls\nget get.txt /tmp/got.txt\nput %s put.bin\nquit\n' \
		"/boot/beos/bin/ls" \
	| timeout 30 "$R" "$B/ftp" -n -v 127.0.0.1 2>&1)
kill $FTPD 2>/dev/null
check "ftp login" "yes" "$(echo "$OUT" | grep -q '^230 ' && echo yes)"
check "ftp ls" "yes" "$(echo "$OUT" | grep -q 'get.txt' && echo yes)"
check "ftp get (R5 /tmp)" "hello-r5-net" "$(cat "$ROOT/var/tmp/got.txt" 2>/dev/null)"
check "ftp put" "same" \
	"$(cmp -s "$B/ls" "$T/put.bin" && echo same)"

# telnet as a TCP client, against a one-shot Renku listener
( printf 'HTTP/1.0 200 OK\r\n\r\nfrom-renku\r\n' | timeout 10 nc -l -p 8021 \
	> "$T/nc.in" 2>/dev/null ) &
sleep 1
OUT=$( (printf 'to-renku\r\n'; sleep 2) \
	| timeout 15 "$R" "$B/telnet" 127.0.0.1 8021 2>&1)
check "telnet receives" "yes" "$(echo "$OUT" | grep -q from-renku && echo yes)"
check "telnet sends" "yes" "$(grep -q to-renku "$T/nc.in" && echo yes)"

rm -rf "$T" "$ROOT/var/tmp/got.txt"
echo "$FAILED failed"
[ $FAILED = 0 ]
