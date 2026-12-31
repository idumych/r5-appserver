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
  input_server, Tracker (desktop icons) and Deskbar start; the desktop
  is up about 6 seconds after `run-r5.sh`. Tested on a clean
  32-bit Renku VM with the BeOS 5.0.3 Pro CD.
- Sound: R5's media_server and mixer play through Renku's sound
  (MediaPlayer, system beeps, BSoundPlayer apps, and the old sound API
  of older apps through R5's audio_server; checked with captured test
  tones), MIDI (MidiPlayer, with R5's midi_server). Recording takes
  Renku's default input (mono, one channel, as R5 does with such cards);
  SoundRecorder records and plays back.
- Not there yet: keyboard and mouse (the `r5host_input` add-on is in
  progress), launching R5 apps from Tracker and Deskbar (untested),
  and the other R5 servers (net, print, mail).
- Only the BeOS 5.0.3 x86 app_server is known to the patch table;
  r5setup refuses any other.

Goal 2, R5 apps as seamless windows on the Renku desktop, comes later.

Technical notes: [NOTES.md](NOTES.md). Licence: MIT.
