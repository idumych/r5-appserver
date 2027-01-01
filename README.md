<!-- SPDX-License-Identifier: MIT -->
# R5 world on Renku

Runs BeOS R5's own app_server, libbe, servers, Tracker and Deskbar on
Renku OS, 32-bit (x86_gcc2h) and 64-bit (x86_64). The R5 desktop appears
inside a Renku window. No R5 code is rewritten:

- On 32-bit Renku a small shim library fills in the kernel calls R5
  expects and Renku lacks.
- On 64-bit Renku each R5 program runs as an `r5run` process: R5's own
  32-bit binaries and libraries, in the CPU's 32-bit compatibility mode,
  with r5run doing what R5's kernel did (see "How it works on 64-bit").

On both, a host window stands in for the graphics card, and a short patch
table moves the app_server's memory areas below Renku's kernel.

![The R5 desktop in a Renku window](docs/screenshot.png)

In seamless mode each R5 window is a window of its own on the Renku desktop:

![R5's StyledEdit, Terminal and Pulse as Renku windows](docs/seamless.png)

## You need your own BeOS 5

This project ships no Be files. You supply a BeOS 5 CD image (.cue/.bin
or .iso) or a BeOS 5 volume. `r5setup` copies what it needs from it
into `/boot/r5` and patches your copy there.

## Install

Install the r5world package for your Renku (`x86_gcc2` or `x86_64`), then
once:

    r5setup ~/BeOS_Tools.cue

and start "BeOS R5" from the Deskbar's Applications menu.

64-bit Renku needs a kernel with the Neo98 patches (32-bit LDT code
segments and areas below 4 GB; RenkuOS/Source PRs #2251, #2259, #2266 and
the rest of that set). They aren't in Renku yet; they will ship in a
Power Renku respin. On a kernel without them r5run can't enter R5 code.

Details and options: [docs/INSTALL.md](docs/INSTALL.md).

## Status

| | 32-bit Renku | 64-bit Renku |
|---|---|---|
| R5 desktop (app_server, registrar, input_server, Tracker, Deskbar) | works | works |
| Keyboard and mouse | works | works |
| Tracker windows, Be menu | works | works |
| Sound and MIDI (media_server, audio_server, midi_server) | works | works (test tones, MediaPlayer, MidiPlayer) |
| Scripted acceptance sessions ([ACCEPTANCE.md](docs/ACCEPTANCE.md), [ACCEPTANCE-x64.md](docs/ACCEPTANCE-x64.md)) | passed | passed |
| Seamless windows | works | works (`tests/seamless64.sh` all pass) |
| `tests/smoke.sh` / `tests/smoke64.sh` | all pass | all pass |
| Package install, `r5setup` from the CD, "BeOS R5" from the Deskbar | works | works |

Goal 1, the whole R5 desktop in a window. On 32-bit Renku:

- Works: R5's app_server draws into the Renku window; registrar,
  input_server, Tracker and Deskbar start, about 6 seconds after "BeOS R5"
  is picked in Renku's Deskbar. Keyboard and mouse work. In two scripted
  sessions on a clean 32-bit Renku VM (BeOS 5.0.3 Pro CD) these all worked:
  Tracker windows, new folder and rename, StyledEdit save, ShowImage,
  Terminal commands and Ctrl+C, MediaPlayer, the preferences, copy and paste
  both ways with Renku, a screen mode change, quitting and killing apps,
  Shut Down and starting again. Details: [docs/ACCEPTANCE.md](docs/ACCEPTANCE.md).
- Sound: R5's media_server and mixer play through Renku's sound
  (MediaPlayer, system beeps, BSoundPlayer apps, and the old sound API
  of older apps through R5's audio_server; checked with captured test
  tones), MIDI (MidiPlayer, with R5's midi_server). Recording takes
  Renku's default input (mono, one channel, as R5 does with such cards);
  SoundRecorder records and plays back.
- Rough edges: Tracker's Alt+E (Edit Name) does nothing (the File menu
  item works); `uname` in R5's
  Terminal says Haiku. The other R5 servers (net, print, mail) are not
  started.
- Only the BeOS 5.0.3 x86 app_server is known to the patch table;
  r5setup refuses any other.

On 64-bit Renku the same desktop and servers run under r5run. Known gaps:

- If another R5 tree is on the same volume, R5's roster may start servers
  from it (it finds apps by signature across the volume): keep one tree
  (r5setup warns).
- Networking: R5 programs use Renku's network directly
  (R5's net_server isn't needed). NetPositive, PoorMan, ftp, ftpd and
  telnet work. R5's own `ping` crashes after the first reply: it fills
  8 bytes past the end of its 32-byte packet buffer (a bug in R5's ping
  that R5's own libnet happened to hide), so it isn't a Renku problem.
- Each R5 kernel call costs about 2 µs (a trap through a signal handler);
  the desktop feels normal, but call-heavy programs are slower than on
  32-bit Renku. A faster route (a far call into r5run, about 0.4 µs) is
  prototyped.
- R5's print and mail servers are not started.

## How it works on 64-bit

`r5run` is a 64-bit Renku program that runs one R5 team:

- It loads the R5 executable and its libraries (R5's own libroot.so,
  libbe.so, ...) at fixed addresses below 4 GB, does their relocations and
  symbol lookup, and runs their init routines, as R5's kernel loader did.
- It puts a flat 32-bit code segment and a TLS data segment into the
  team's LDT, sets `%fs` for R5's thread-local data, and jumps into the
  R5 program in 32-bit mode.
- R5's libroot makes every kernel call with `int $0x25`. On Renku that
  traps; r5run's signal handler takes the call number and arguments from
  the R5 stack, does the call with Renku's own ports, semaphores, areas,
  threads and files (mapping R5 paths to the R5 tree), and resumes the R5
  code with the result.
- R5 threads (spawn_thread) are Renku threads that enter 32-bit code the
  same way. A crash in R5 code ends that R5 team with a report in
  `/tmp/r5`, like the Debugger would on R5.

The 32-bit entry code builds on what the Neo98 port showed works on this
kernel.

## What R5 programs may change

R5 programs work in their own tree (`/boot/r5`: R5's `/boot/home`,
`/boot/beos`, ...) and may read all of Renku's files. They may not write,
rename or delete anything in `/boot/system` (settings and non-packaged
included) or in the `/boot` root, nor rename a volume. Other volumes are
the user's data: R5's Tracker manages them like any file manager. R5 can't
kill, signal, suspend or reprioritize Renku programs, delete their ports
or semaphores, mount or unmount volumes, set Renku's clock, or write to
disk devices. Details: the "R5 programs and Renku's files" section of
[NOTES.md](NOTES.md).

This guards against R5 code's own writes; it is not a sandbox. A Renku
program started from the R5 world runs without the shim (or, on 64-bit,
outside r5run) and may do anything the user may: an R5 shell whose PATH
reaches /boot/system/bin runs Renku's mkdir, which can write in
/boot/system. On 64-bit r5run's file calls keep the same rules.

## Seamless windows

Command+Shift+S in any R5 window (or `hey application/x-vnd.idumych-r5host
r5sl`) switches between the R5 desktop in one window and seamless mode,
where each R5 window is a Renku window of its own and R5's desktop and
Deskbar are hidden. R5's screen takes the size of Renku's screen, and
switching back restores R5's screen mode and brings every R5 window back
into view. The choice is remembered in `~/config/settings/r5host_settings`
(`seamless 0|1`; `R5HOST_SEAMLESS=1` overrides it).

- Windows stack, activate, move, resize, zoom, minimize and close from
  either side, and Renku's Deskbar lists each R5 window.
- Frames: `seamless_frame auto|renku|r5` in the same file
  (`R5HOST_SEAMLESS_FRAME` overrides it; at run time
  `hey application/x-vnd.idumych-r5host r5sl with frame=renku`).
  `renku` gives each window Renku's own tab and border; `r5` keeps R5's
  exact tab and border. `auto`, the default, picks `r5` only on a
  composited Renku desktop and `renku` otherwise, because without a
  compositor the strip beside R5's tab can't be made see-through (it shows
  Renku's desktop colour).
- The composited `r5` frame is written but untested: no test machine here
  has a composited desktop.
- After changing the frame style while R5 runs, an inactive R5 window can
  come back below another app's Renku window; clicking it fixes it.
- Deskbar shows the R5 windows under "r5host", not "BeOS R5".
- Files dropped from Renku onto an R5 window arrive as in window mode
  (R5's StyledEdit ignores drops on its text, as on BeOS).
- A small R5 program, `r5windows` (tools/r5windows.cpp), keeps the list
  of R5 windows for the host. On 64-bit it wakes on R5's window events.

Technical notes: [NOTES.md](NOTES.md). Licence: MIT.
