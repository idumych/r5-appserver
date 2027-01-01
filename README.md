<!-- SPDX-License-Identifier: MIT -->
# R5 world on Renku

Runs BeOS R5's own app_server, libbe, servers, Tracker and Deskbar on
32-bit Renku OS (x86_gcc2h). The R5 desktop appears inside a Renku
window. No R5 code is rewritten: a small shim library fills in the
kernel calls R5 expects and Renku lacks, a host window stands in for
the graphics card, and a short patch table moves the app_server's
memory areas below Renku's kernel.

![The R5 desktop in a Renku window](docs/screenshot.png)

## You need your own BeOS 5

This project ships no Be files. You supply a BeOS 5 CD image (.cue/.bin
or .iso) or a BeOS 5 volume. `r5setup` copies what it needs from it
into `/boot/r5` and patches your copy there.

## Install

On 32-bit Renku, install the r5world package (or build it with
`sh build.sh && sh packaging/build-hpkg.sh`), then once:

    r5setup ~/BeOS_Tools.cue

and start "BeOS R5" from the Deskbar's Applications menu.

Details and options: [docs/INSTALL.md](docs/INSTALL.md).

## Status

Goal 1, the whole R5 desktop in a window:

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
- Networking on 64-bit Renku: R5 programs use Renku's network directly
  (R5's net_server isn't needed). NetPositive, PoorMan, ftp, ftpd and
  telnet work. R5's own `ping` crashes after the first reply: it fills
  8 bytes past the end of its 32-byte packet buffer (a bug in R5's ping
  that R5's own libnet happened to hide), so it isn't a Renku problem.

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
program started from the R5 world runs without the shim and may do
anything the user may: an R5 shell whose PATH reaches /boot/system/bin
runs Renku's mkdir, which can write in /boot/system.

Goal 2, R5 apps as seamless windows on the Renku desktop, comes later.

Technical notes: [NOTES.md](NOTES.md). Licence: MIT.
