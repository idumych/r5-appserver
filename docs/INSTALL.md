<!-- SPDX-License-Identifier: MIT -->
# Installing the R5 world

You need your own BeOS 5 (Personal or Pro, 5.0.3 x86). This project ships
no Be files; `r5setup` builds the R5 world from your copy.

Runs on 32-bit Renku (x86_gcc2h), and on 64-bit Renku (x86_64) through
`r5run` (see "64-bit Renku" below). 64-bit Renku needs a kernel with the
Neo98 patches (RenkuOS/Source PRs #2251, #2259, #2266 and the rest of
that set), which will ship in a Power Renku respin. About 450 MB free space during setup
(the R5 tree is about 135 MB).

## 1. Install the package, or build

With the package:

    pkgman install r5world-0.1.0-1-x86_gcc2.hpkg     # 32-bit Renku
    pkgman install r5world-0.1.0-1-x86_64.hpkg       # 64-bit Renku

This puts R5 World in `/boot/system/apps/R5World`, `r5setup` in the
PATH, and "BeOS R5" in the Deskbar's Applications menu. Starting
"BeOS R5" before step 2 tells you what to run.

From source instead: `sh build.sh` (then use `build/r5setup` below), and
`sh packaging/build-hpkg.sh` to make the package.

## 2. Set up

Give `r5setup` one of:

- a CD image: `r5setup ~/BeOS_Tools.cue` (or the `.bin`, a `.iso`,
  or a raw BFS image),
- a disk device holding the BeOS volume, e.g. `/dev/disk/scsi/2/1/0/raw`,
- a BeOS 5 volume that is already mounted: `r5setup /BeOS\ 5\ Pro\ Edition`.

It finds the x86 BFS volume, mounts it read-only, copies `beos`, `home`,
`apps`, `preferences`, `var` and `demos` with their attributes to
`/boot/r5`, then:

- patches `beos/system/servers/app_server` so it places its areas below
  Renku's kernel (the original is kept as `app_server.orig`); an
  app_server it does not know is refused, not patched,
- retags the R5 ELF files so Renku's loader lets our shim fill in R5's
  private calls,
- makes `/boot/r5/lib` (links to R5's libraries except libroot and libnet,
  plus `libr5shim.so`),
- installs `r5host.accelerant`, `dev/graphics/r5host`, the sound device
  `dev/audio/multi/r5host/1` and the
  `r5host_input` input device (R5's own keyboard and mouse devices move
  to `devices.r5`).

Options:

- `--root DIR`: another place than `/boot/r5` (or set `R5_ROOT`).
- `--build DIR`: where the built shim and add-ons are (default: next to
  `r5setup`).
- `--force`: remove the copied R5 files and copy them again.

Running it again is safe. With no source it only redoes the steps after
the copy, e.g. to install a newly built shim.

## 3. Run

Start "BeOS R5" from the Deskbar (Applications). From a Terminal:

    sh /boot/system/apps/R5World/run-r5.sh    # or sh run-r5.sh in the source tree
    sh /boot/system/apps/R5World/stop-r5.sh

Starting "BeOS R5" while the R5 world runs brings its window to the front.
After updating the package, "BeOS R5" refreshes the shim and add-ons in
`/boot/r5` by itself.

The desktop (Tracker icons, Deskbar) is up about 6 seconds after
`run-r5.sh` starts, the first time and after.

## Uninstall

Stop the R5 world first (Shut Down in R5's Be menu, or `stop-r5.sh`), then:

    pkgman uninstall r5world

That removes the programs. The R5 files `r5setup` made stay in `/boot/r5`,
because they are your copy of BeOS and may hold your R5 documents
(`/boot/r5/home`). Delete that folder yourself if you want them gone:

    rm -rf /boot/r5

If pkgman refuses with "the system package "haiku" would have to go", the
system's own packages disagree with each other: any uninstall is refused
then, not just r5world's. Bring the system up to date first (`pkgman full-sync`).

## Sound

R5's own media_server, mixer and multi_audio add-on run in the R5 world.
Its only sound card is "Renku sound" (the shim, or the r5host audio device
on 64-bit); `r5audio`, which run-r5.sh starts, plays it through Renku's
media kit and records from Renku's default input. R5 never sees Renku's
sound hardware.

## 64-bit Renku

On x86_64 every R5 program runs as an `r5run` process: R5's own binaries
and libraries in 32-bit mode, with r5run doing what R5's kernel did.
`r5host`, `r5audio`, `r5setup` and the launcher are 64-bit Renku
programs; `r5host.accelerant` and `r5host_input` stay 32-bit R5 add-ons.
It needs the Neo98 kernel patches: LDT code and data segments for 32-bit
code, and areas at exact addresses below 4 GB.

Install as on 32-bit: `pkgman install` the x86_64 package, `r5setup
~/BeOS_Tools.cue`, then "BeOS R5" from the Deskbar. Checked this way on a
clean x86_64 VM: the R5 desktop comes up with all its servers. Keep only
one R5 tree on the volume: R5's roster finds apps by signature and may
start servers from another tree.

From source: on 32-bit Renku `sh build.sh addons` builds the two add-ons
(`sh tests/addon-deps.sh` checks they use only R5's libraries); copy them
into `build/` on the x86_64 machine, then `sh build.sh`, `sh x64/build.sh`
and, for the package, `sh packaging/build-hpkg.sh`.

`r5setup` on x86_64 copies R5 and patches its app_server as above, and
installs the add-ons, but makes no `lib` overlay and retags nothing:
r5run loads R5's files as they are. It rewrites the tree's links to
absolute R5 paths (`/boot/beos/apps/StyledEdit`) to the files they name in
`/boot/r5`, so that Renku can follow them. Keep only one R5 tree on the
volume: R5 finds apps by signature with a query over the whole volume and
may start another tree's servers. r5setup warns when it finds one. `run-r5.sh` starts each R5 server as
`r5run /boot/r5/beos/...`; `sh tests/smoke64.sh` checks a running world.

Running one R5 program by hand: `r5run /boot/r5/beos/bin/ls -l` (R5
paths in its arguments and output; R5's own PATH). For debugging:
`R5RUN_TRACE=1` logs every R5 kernel call, `=2` adds the caller; a crash
writes `/tmp/r5/crash-<program>-<pid>.log`.
