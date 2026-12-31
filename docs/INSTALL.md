<!-- SPDX-License-Identifier: MIT -->
# Installing the R5 world

You need your own BeOS 5 (Personal or Pro, 5.0.3 x86). This project ships
no Be files; `r5setup` builds the R5 world from your copy.

Runs on 32-bit Renku (x86_gcc2h). About 450 MB free space during setup
(the R5 tree is about 135 MB).

## 1. Build

    sh build.sh

## 2. Set up

Give `r5setup` one of:

- a CD image: `build/r5setup ~/BeOS_Tools.cue` (or the `.bin`, a `.iso`,
  or a raw BFS image),
- a disk device holding the BeOS volume, e.g. `/dev/disk/scsi/2/1/0/raw`,
- a BeOS 5 volume that is already mounted: `build/r5setup /BeOS\ 5\ Pro\ Edition`.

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
- installs `r5host.accelerant`, `dev/graphics/r5host` and the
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

    sh run-r5.sh      # the R5 desktop opens in a Renku window
    sh stop-r5.sh

The desktop (Tracker icons, Deskbar) is up about 6 seconds after
`run-r5.sh` starts, the first time and after.

Keyboard and mouse need `build/r5host_input`; if build.sh did not make
it, r5setup warns and R5 runs without input. After building it, run
`build/r5setup` again (no source needed).
