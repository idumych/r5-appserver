#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds r5world-<version>-<revision>-<arch>.hpkg on 32-bit Renku (x86_gcc2h):
# our own programs, the "BeOS R5" launcher and the scripts. No Be files.
#   sh build.sh && sh packaging/build-hpkg.sh
set -eu
cd "$(dirname "$0")/.."
VERSION=0.1.0
REVISION=1
ARCH=$(getarch)
OUT=$(pwd)/r5world-$VERSION-$REVISION-$ARCH.hpkg
APP=apps/R5World

for f in libr5shim.so r5host r5host.accelerant r5host_input r5audio r5setup r5shot; do
	[ -f "build/$f" ] || { echo "build-hpkg: build/$f missing; run build.sh first" >&2; exit 1; }
done

# The launcher. Resources after the ELF data, so no stripping afterwards.
g++ -O2 -Wall -Wno-multichar -s -o build/R5World launcher/R5World.cpp -lbe
cat launcher/R5World.rdef launcher/icon.rdef > build/R5World.rdef
rc -o build/R5World.rsrc build/R5World.rdef
xres -o build/R5World build/R5World.rsrc

PKG=build/hpkg
rm -rf "$PKG"
mkdir -p "$PKG/$APP/build" "$PKG/bin" "$PKG/data/deskbar/menu/Applications" \
	"$PKG/documentation/packages/r5world"
cp build/R5World "$PKG/$APP/R5World"
mimeset -f "$PKG/$APP/R5World"
for f in libr5shim.so r5host r5host.accelerant r5host_input r5audio r5setup r5shot; do
	cp "build/$f" "$PKG/$APP/build/$f"
done
cp run-r5.sh stop-r5.sh "$PKG/$APP/"
ln -s ../$APP/build/r5setup "$PKG/bin/r5setup"
ln -s ../$APP/build/r5shot "$PKG/bin/r5shot"
ln -s ../../../../$APP/R5World "$PKG/data/deskbar/menu/Applications/BeOS R5"
cp README.md docs/INSTALL.md "$PKG/documentation/packages/r5world/"

cat > "$PKG/.PackageInfo" <<INFO
name			r5world
version			$VERSION-$REVISION
architecture	$ARCH
summary			"Runs your own BeOS R5 desktop in a Renku window"
description		"R5 World runs BeOS R5's own app_server, servers, Tracker and Deskbar on 32-bit Renku, inside a window. It contains no Be files: r5setup builds the R5 world from your own BeOS 5 CD image or volume."
packager		"Ian Dumych <19998719+idumych@users.noreply.github.com>"
vendor			"Ian Dumych"
copyrights		{
	"2026 Ian Dumych"
}
licenses		{
	"MIT"
}
provides		{
	r5world = $VERSION
	app:R5World = $VERSION
	cmd:r5setup
	cmd:r5shot
}
requires		{
	haiku >= r1~beta6
}
INFO

rm -f "$OUT"
package create -C "$PKG" "$OUT"
package list -i "$OUT" >/dev/null
echo "Built $OUT"
