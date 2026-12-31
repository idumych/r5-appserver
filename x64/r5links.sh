#!/bin/sh
# Copyright 2026, Ian Dumych.
# SPDX-License-Identifier: MIT
#
# Rewrites the R5 tree's symlinks whose targets are absolute R5 paths
# (/boot/beos/apps/StyledEdit, as on the CD) to the Renku paths they name
# ($R5_ROOT/beos/apps/StyledEdit), so that Renku's kernel follows them.
# R5 still reads them as R5 paths: readlink() maps $R5_ROOT back, and
# links R5 makes are stored the same way. Run once after installing the
# tree, on Renku.
#
#	sh x64/r5links.sh [R5_ROOT]		(default /boot/r5)

root=${1:-${R5_ROOT:-/boot/r5}}
tops="beos home apps preferences var demos optional"


find "$root" -type l -lname '/*' | while read -r link; do
	target=$(readlink "$link")
	new=
	case "$target" in
	"$root"/*) continue ;;
	/system|/system/*) new="$root/beos$target" ;;
	/tmp|/tmp/*) new="$root/var$target" ;;
	/bin/*|/etc/*) [ -e "$root/beos$target" ] && new="$root/beos$target" ;;
	/boot/*)
		rest=${target#/boot/}
		top=${rest%%/*}
		for t in $tops; do
			[ "$t" = "$top" ] && new="$root/$rest"
		done
		;;
	esac
	[ -n "$new" ] || continue
	tmp="$link.r5links$$"
	ln -s "$new" "$tmp" || continue
	mv -fT "$tmp" "$link" && echo "$link -> $new"
done
