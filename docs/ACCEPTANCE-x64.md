<!-- SPDX-License-Identifier: MIT -->
# Acceptance pass on 64-bit Renku

The items of [ACCEPTANCE.md](ACCEPTANCE.md) (32-bit) run again on 64-bit
Renku, where each R5 team is an r5run process. Tested on 2027-01-01 on the
QEMU VM r5x64-4 (x86_64 Renku, 4 CPUs, 1280x800), x64/host 180290c plus
5e3fd71 and the r5host_input fix below. /boot/r5 was built by
`r5setup BeOS_Tools.cue` (BeOS 5.0.3 Pro CD image). The world was started
with run-r5.sh and driven with mouse and keys through QEMU. Screenshots are
kept outside git (they show R5's own artwork).

## Results

| Step | Result | Notes |
|---|---|---|
| r5setup from the .cue | PASS | also rewrites 106 absolute R5 links and warns about other R5 trees |
| Start the world (run-r5.sh) | PASS | desktop, Tracker, Deskbar up; 9 r5run teams |
| Be menu > Applications | PASS | the whole menu draws; apps start from it |
| Terminal: ls, pwd, pipes | PASS | |
| Terminal: Ctrl+C stops `sleep 100` | PASS | |
| Terminal: `uname -a` | PASS | says BeOS 5.0 (the 32-bit world said Haiku) |
| StyledEdit: write and save (Alt+S) | PASS | file and its attributes (BEOS:TYPE, be:encoding) in R5's home |
| ShowImage: open a PNG | PASS | through R5's PNGTranslator; transparent pixels show black |
| Pulse | PASS | 4 CPUs; two busy loops on Renku light up two bars |
| Chart demo, DirectWindow display | PASS | 60 frames/s, CPU load 1.2 |
| GLTeapot demo | PASS | about 21 frames/s (software GL) |
| Preferences: Backgrounds, Fonts, Keyboard, Mouse, Time, Media, Sounds, Workspaces, Screen, Keymap | PASS | all open and draw right, no crashes; Media lists "Renku sound" |
| Screen mode 1024x768 to 800x600 and automatic revert | PASS | the Renku window follows both ways |
| Keyboard layout | PASS | typing follows Renku's key map: with Renku set to German, `qwzym` typed in StyledEdit gives `qwyzm`. R5's Keymap preference only changes R5's Key_map file (by design since 585fb3b) |
| Copy text R5 to Renku (StyledEdit Alt+C) | PASS after fix | the first copy after start was lost; fixed in r5host_input (see below) |
| Copy text Renku to R5 (Alt+V in StyledEdit) | PASS | |
| Drag a file from Renku's Tracker to R5's StyledEdit | PASS | dropped on StyledEdit's Deskbar entry, the file opens. Dropped on the text view, R5's StyledEdit ignores files (its CTextView refuses drops that are not text, as on BeOS) |
| Drag a file from Renku's Tracker to R5's desktop | PASS | R5's Tracker copies it into R5's Desktop |
| Drag a file from R5's Tracker to Renku's desktop | PASS | tested by kobj on r5x64-3: Renku's Tracker copies it; R5 does nothing |
| MediaPlayer: play BeStartup.wav | PASS | dropped from Renku on MediaPlayer's Deskbar entry; plays to the end, the sound reaches r5audio's ring (kobj checked the audio path; the VM has no speaker) |
| NetPositive: http://info.cern.ch/ | PASS | page loads and draws |
| ftp client (ftp.gnu.org, anonymous) | PASS | login and server messages |
| telnet client (127.0.0.1 22) | PASS | connects, shows the ssh banner |
| Shut Down from R5's Deskbar | PASS | R5 asks to save the open documents; after "Don't Save" the world is gone in 2 s |
| Start again, tests/smoke64.sh | PASS | all 10 checks |
| Start/stop 20 times | PASS after fix | 1 crash in 20 before (app_server jumped to 0); 0 in 30 after the alternate-stack fix in r5cpu.c |

No crash reports and no Renku crash alerts during the pass.

## Fixed during the pass

- r5run: an exiting thread's alternate signal stack was reused by a new
  thread while the old one still ran on it (1477d8c, same fix in core's
  5c0c9b1).
- r5host_input: the clipboard bridge skipped R5's first copy when R5's
  clipboard count started at 0 (this branch).
- r5host: drag-out to Renku; R5's own drag now ends on its source (5e3fd71).

## Retest on main 6d4e5d0

Merged main (with kobj's getcwd fix 5cfe746 and core 3f8a639) into
x64/host, rebuilt r5run and the host programs on r5x64-4 and the 32-bit
add-ons on r5as (addon-deps.sh passes), reinstalled with r5setup, and
checked again:

| Check | Result | Notes |
|---|---|---|
| Terminal started by run-r5.sh | PASS | no "could not get current directory"; `pwd` works |
| `Tracker /boot/apps` started from a Renku shell through r5run | PASS | R5's Tracker opens the apps folder |
| First copy R5 to Renku after start (StyledEdit Alt+C once) | PASS | Renku's clipboard has the text |
| tests/smoke64.sh | PASS | all 10 checks |

## Open

- Alt+F1..F4 switch Renku's workspaces, not R5's: Renku's app_server takes
  them before r5host sees them. R5's Workspaces preference and Deskbar work.
- PoorMan and a local ftpd were not tried in this pass.
