<!-- SPDX-License-Identifier: MIT -->
# Goal 1 acceptance pass

What a user sees, tested on 2026-12-31 on a clean 32-bit Renku VM (r5as4,
QEMU, no sound card output) with the BeOS 5.0.3 Pro CD image.

## How

1. Removed the r5world package and /boot/r5. Built the package from git
   (7f00a9d) with `packaging/build-hpkg.sh`, installed it with pkgman, ran
   `r5setup BeOS_Tools.cue` (8 seconds) and picked "BeOS R5" in Renku's
   Deskbar (Applications).
2. Drove the R5 window with mouse clicks and keys only. Did the whole
   session twice on that build (rounds 1 and 2), then rebuilt the package
   from 9115691 (with the Terminal tty fix) and did it a third time.

## Results

| Step | Result | Notes |
|---|---|---|
| Install package, r5setup from the .cue | PASS | |
| Start "BeOS R5" from Renku's Deskbar | PASS | desktop up in about 6 s |
| Open Tracker windows (disk, home) | PASS | |
| New folder (Alt+N) and name it | PASS | |
| Rename with File > Edit Name | PASS | |
| Rename with Alt+E | FAIL | nothing happens; typed text goes to type-ahead. Alt+I, Alt+N and the rest work |
| StyledEdit: write and save (Alt+S) | PASS | file saved in home |
| ShowImage: open a PNG from Tracker | PASS | |
| Terminal: ls, pwd, pipes | PASS | |
| Terminal: Ctrl+C stops `sleep 100` | PASS on 9115691 | FAIL on 7f00a9d (before the tty fix) |
| MediaPlayer: open and play BeStartup.wav | PASS | no sound check: the VM had no audio output |
| Preferences: Backgrounds, Fonts, Keyboard, Mouse, Time, Media, Sounds, Workspaces, Screen | PASS | all open and draw right, no crashes |
| Copy text Renku to R5 (Alt+V in Terminal) | PASS | |
| Copy text R5 to Renku (StyledEdit Alt+C) | PASS | |
| Screen mode 1024x768 to 800x600 and back | PASS | the Renku window follows; Keep, Revert and the automatic revert work |
| Quit apps (Alt+Q, Alt+W, Deskbar Close All) | PASS | |
| Kill an app (Pulse, MediaPlayer, StyledEdit; kill -9) | PASS | Deskbar drops its entry; nothing else breaks |
| Shut Down from R5's Deskbar | PASS | world gone in 2-3 s |
| Start again | PASS | |

No crash logs and no Renku crash alerts in any round.

## Rough edges

- Alt+E in Tracker does not start Edit Name (see the table).
- Tracker shows Renku's boot disk with all of Renku's files (read-only for
  R5 programs).
- `uname -a` in R5's Terminal says Haiku, not BeOS.
- On 7f00a9d, after killing a stuck `sleep` from outside, a key typed
  meanwhile came out at the next prompt; and Shut Down with a Terminal open
  took about 20-45 s. Neither happened on 9115691.
- Picking "BeOS R5" again while the R5 world is still shutting down does
  nothing; pick it again once the window is gone.
- `MediaPlayer file.wav` from the Terminal, with no MediaPlayer running,
  plays the sound without a window and quits when it ends (its run time
  matches the sound's length). With MediaPlayer already open, the file opens
  in its window.
