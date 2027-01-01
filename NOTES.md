# BeOS R5 app_server on Renku: feasibility notes

Goal 1: the whole R5 desktop in a window on Renku. Goal 2 (later): seamless R5 apps.
Source: BeOS 5.0.3 CD (archive.org BeosVersion5.0.3IntelAndPpc), track 2 = x86 BFS "BeOS 5 Pro Edition".
`tools/bin2iso.py` splits the .bin; the files were copied in a 32-bit Renku VM (r5as, SSH 2299) to ~/r5root.

## 2026-12-31 findings
- Dependencies: app_server needs libroot and libtextencoding only (no libbe). input_server, registrar need libbe, libnet, libroot.
- Against Renku x86_gcc2 libroot, 43 symbols are missing (`analysis/all-missing.txt`): 36 old private VFS calls
  imported by R5 libbe (_kopen_, _kread_attr_, _kopen_query_, ...), plus _kmap_pages_, _kgeneric_syscall_,
  _kget_default_screen_info_, _kdprintf_, _kget_safemode_option_, _kapm_control_, _kshutdown_.
- With a stub library (`shim/stubs.c`, LD_PRELOAD) R5 app_server loads, runs main(), and crashes in
  TServer() -> initgraphics() -> InitColorMap(), writing into its shared heap area.
- Cause: the app_server's Area/Chunker code places its areas itself at fixed addresses in
  0x90000000-0xE0000000. BeOS R5 had user space high; Haiku/Renku 32-bit has the kernel at 0x80000000.
  The range constants sit in a few Area functions (CreateArea, ResizeArea, ResizeTo, ...).

## R5 libbe's private VFS calls (shim/vfs.c)
- The 36 `_k*_` calls are implemented on Renku's `_kern_*` syscalls. Signatures come from libbe's
  call sites (gcc 2.95: args right to left, a bool is one slot with the value in the low byte).
  Mostly `_kern_*` with R5's argument order; notable ones:
  `_kopen_(fd, path, omode, perms, bool coe)`, `_kopen_vn_(dev, ino, name, omode, bool coe)`,
  `_krstat_(fd, path, struct stat*, bool traverse)`, `_kwstat_(fd, path, stat*, mask, bool traverse)`,
  `_ksymlink_(contents, fd, path)` (contents first), `_kopen_query_(dev, query, flags, port, token, bool coe)`,
  `_kread_/_kwrite_(fd, buf, count, ssize_t* err)` and `_kread_pos_/_kwrite_pos_(fd, off_t, buf, count, ssize_t* err)`
  (return bytes; libbe takes the error from the last argument when the result is short or negative),
  `_kreadlink_` returns the length, `_kstart_watching_vnode_(dev, ino, flags, port, token)` with dev/ino -1
  and flags 0 meaning "watch mounts".
- R5 reads directories through any node FD; Renku only through directory FDs, so FDs for directories
  are reopened with `_kern_open_dir`. `_kopen_(fd, NULL)` of a file can only dup (Renku can't reopen a file by FD).
- R5 libbe splits "/boot/home/x" into the boot root FD plus "home": fd-relative paths and entry_refs whose
  first component is an R5 boot directory (home, beos, apps, ...) relative to /boot's root are mapped too.
- struct dirent, attr_info and fs_info have the same layout on both; R5's stat is converted.
- BFS on Renku can't rename attributes: `_krename_attr_` copies and removes.
- Renku libroot's `_kstatfs_` ignores the volume cookie R5's BVolumeRoster passes, so the shim has its own
  (fixes `query -a`). chmod/chown/utime/readlink/symlink are path-mapped too (copyattr needs them).
- Node monitor and live query messages: see the next section (shim/notify.c). Renku's kernel sends
  KMessages, which R5's BLooper can't unflatten, so the shim translates them.
- Tested with R5's listattr, catattr, addattr, rmattr, copyattr, settype, query (-a, -v), mkindex, lsindex,
  rmindex, df, and a storage-kit test (BDirectory, BEntry, BFile, BSymLink, BNode attrs, BVolume) run on R5 libbe.

## Node monitor and live query messages (shim/notify.c)
- Path on Renku: kernel KMessage (header magic 'kMsG', 4-byte aligned fields) -> kernel messaging area ->
  Renku's registrar, which writes the buffer unchanged to the target port with code 'pjpp' and the target
  token in the KMessage header. R5's BLooper::ReadMessageFromPort takes 'pjpp' but only unflattens R5's
  format (magic 'FOB1'), so R5 apps got B_NOT_A_MESSAGE.
- Fix: `_kstart_watching_vnode_`, `_kopen_query_` (flags & 1 = live) give the kernel the shim's own port
  ("r5shim notifications") and a token that indexes a (app port, app token) table; `_kstop_watching_vnode_`
  and `_kstop_notifying_` look the pair up. A thread reads the KMessages, rebuilds each with R5 libbe's
  BMessage (`__8BMessageUl`, `AddData__8BMessagePCcUlPCvlbl`, resolved with dlsym) and sends it with R5's
  `BMessage::_send_(port, token, preferred, timeout, replyRequired, BMessenger&)`, so the app's port sees
  R5's own flattened format. R5 writes token -2 for the preferred handler (watch_node with a NULL handler
  passes -2); the shim passes preferred = (token == -2), which R5 flattens the same way.
- Field names and types already match R5 (opcode/device int32, directory/node/"from directory"/
  "to directory" int64, name/attr string, "new device" int32); Renku's extras ("from name", "node device",
  "fields", "cause") are passed on. libtracker uses only R5's names. Fields are copied generically, so any
  future KMessage field reaches R5 too.
- Tokens are never reused (a live query may still send to an old one). A send to a dead port stops
  notifications for that token. A send waits up to 1 s if the app's port is full, then drops the message.
- Watch flags are R5's = Renku's: B_WATCH_NAME 1, STAT 2, ATTR 4, DIRECTORY 8, MOUNT 0x10.
- Tested in r5as with tests/nmtest.cpp (raw port, R5 Unflatten) and tests/looptest.cpp (a real R5 BLooper
  with a common filter, R5 watch_node() and a live BQuery): entry created/removed/moved, stat and attr
  changed, device mounted/unmounted (BFS image), query entry created/removed, stop watching. Build:
  `g++ -o t tests/looptest.cpp /boot/r5/lib/libbe.so build/libr5shim.so` (R5 classes are declared by hand).

## Installer (tools/r5setup.c, docs/INSTALL.md)
- Finds the x86 BFS volume by its super block (byte 512 of the volume: magic1 0x42465331 LE at +32,
  block_size at +40, num_blocks at +48), scanning 2048-byte blocks, or MODE1 sectors of a 2352-byte .bin
  (BeOS_Tools.bin: sector 48658 = track 2). An offset or raw volume is extracted to `$R5_ROOT.cd.img`.
- Renku's `mount -ro -t bfs FILE DIR` takes a regular file directly; diskimage register is only a fallback.
- Tested in r5as4 (clean): .cue, raw device and mounted volume give identical trees. Against r5as's
  hand-made /boot/r5 the only differences are newer libr5shim, the app_server's font settings files, and
  apps/RealPlayer + home/CL-Amp, which r5setup retags too (the hand-made tree only retagged beos/).

## Input (host/r5host.cpp, input/r5host_input.cpp)
- R5's input_server <-> app_server path (from launch_input_server and InputServer()): the app_server waits
  for a thread named "_roster_thread_", creates the 4 KiB area "isArea" and the sem "isCursorSem",
  load_image()s "/system/servers/input_server" (the shim maps /system to R5_ROOT/beos/system) with
  APP_SERVER_NAME=picasso, and send_data()s {isCursorSem, isArea}. The input_server clones the area,
  creates its event port and a second port and send_data()s both back. Events go to the app_server as
  flattened BMessages (write_port code 0) read by its main thread (InputThread/dequeue_message). For
  B_MOUSE_MOVED the input_server also packs `0xc0000000 | (x & 0x7fff) << 15 | (y & 0x7fff)` into the
  area's first word and releases isCursorSem, so CursorThreadOfDoom moves the cursor at once. If the
  event port dies, the app_server launches a new input_server.
- SanitizeEvents takes int32 "x"/"y" as relative (y up) and float "x"/"y" as absolute 0..1, scaled to
  its screen size (1024x768 until the app_server's '_FMM' message gives width/height), then puts
  "where". So the add-on sends absolute floats; the R5 cursor matches the host pointer exactly.
- R5's BInputServerDevice has the same layout and vtable order as Renku's (fOwner + _reserved[4],
  vptr at 0x14; ~, InitCheck, SystemShuttingDown, Start, Stop, Control, 4 reserved).
- Renku's runtime_loader has no `_APP_`. Linking the add-on with Renku's -lbe adds versioned references
  (AddInt32@LIBBE_BASE) that R5's libbe can't satisfy (load_add_on: B_MISSING_SYMBOL). Linked against
  no libbe, BMessage and BInputServerDevice resolve from the input_server's images.
- Tested on r5as3: R5 cursor follows the host mouse, clicks and double clicks (Be menu, Tracker
  windows), plain keys, Shift, Enter, Escape, Command (Renku's left Alt) + N/E/W in Tracker (r5host keeps Alt+W), typing a
  name. r5host hides Renku's cursor over the view. Key repeat: Renku delivered no repeated B_KEY_DOWN
  to r5host when QEMU held a key, so it is untested; r5host forwards be:key_repeat when it comes.
- Modes: r5host.accelerant offers 640x480, 800x600, 1024x768, 1280x1024 (frame buffer sized for the
  largest, bytes_per_row fixed); set_display_mode writes the size to the shared area and r5host resizes
  its window (tested: Screen preferences list exactly these, 640x480 <-> 800x600 switch live). r5host
  starts with the largest that fits the Renku screen (R5HOST_MODE=WxH overrides), but the app_server sets its settings' mode at boot (640x480 without settings) and r5host follows it; refusing
  that mode makes the app_server retry once and then crash, so it is accepted. Screen preferences pick another, which
  the app_server saves for the next boot. Closing the window kills every team whose args start with
  R5_ROOT/.
- First boot: R5's app_server keeps its screen in R5_ROOT/home/config/settings/app_server_settings, a text
  file (Device line; "Workspaces 9 {" with 32 "Workspace N {" blocks of timing = pixel_clock, 4 horizontal,
  4 vertical values and sync flags, colorspace, virtual W H, flags, color; an Interface block). r5host
  writes one with its mode when there is none.
- Redraw: r5host compares rows (word loop: Renku's memcmp goes byte by byte) and copies/invalidates only
  changed ones, and polls at 8 Hz after a second without changes or input. Idle at 1024x768: r5host
  0.8%, Renku's app_server 0.1% of one CPU (full copies at 640x480 cost 1.8% + 3.8%). Dragging an R5
  window: 3.5% + 1.9%. R5's app_server: 0.1% idle, 1.1% dragging.
- Mouse wheel scrolls R5 Tracker windows. Control works (Ctrl+A in R5 Terminal's bash moves to the line
  start). Ctrl+C in R5 Terminal: see "Terminal and tty" below.
- Clipboard: text/plain both ways. r5host watches Renku's be_clipboard and sends text to the port
  "r5host clipboard to r5"; the r5host_input add-on (inside R5's input_server, an R5 BApplication, so
  be_clipboard is R5's) polls that port and R5's SystemCount() every 300 ms and sends R5 changes to
  "r5host clipboard to renku". Each side drops the echo of what it just received. Tested with Renku's
  `clipboard -c/-p` and R5 Terminal Alt+V / Alt+C.

## Kernel calls, boot, shutdown, crashes (shim/kernel.c, run-r5.sh, tests/smoke.sh)
- R5 private non-VFS calls, signatures from call sites: `_kmap_pages_(addr, size)` (app_server
  sam_thread_setR, libmedia: commit a stack before real-time use; touches pages), `_klock_memory_(addr,
  size, flags)` (mlock; Renku has no user lock_memory), `_kgeneric_syscall_(2, buf, 0x1c)` (kdebug
  frame buffer; ignored), `_kget_default_screen_info_(info[28])` (B_ERROR = no boot frame buffer, so
  PickDevice scans /dev/graphics instead of using stub), `_kget_safemode_option_(name, buf, &len)`,
  `_kapm_control_(2)` (refused), `_kshutdown_(bool reboot)` (never returns), `_kload_image_etc_(argc,
  argv, env, errbuf, size)` (Tracker's LoaderErrorDetails), `_wprintf`/`_ksigactionvec_`/`_any_socket_*`
  (R5 libnet internals; R5's libnet isn't used).
- R5 libbe's setup_server_heaps clones the app_server heaps with B_BASE_ADDRESS 0xd0000000, 0xde000000,
  0xdf000000: kernel space on 32-bit Renku, so every BApplication crashed in BBitmap::SetBits. The shim
  turns B_BASE_ADDRESS hints >= 0x80000000 into B_ANY_ADDRESS (clone_area, create_area).
- Name clashes: no R5 server port or thread searched by name clashes with Renku's ("picasso",
  "_roster_port_", "_roster_thread_" are R5-only); "_input_server_event_loop_" exists in both, so
  run-r5.sh waits for threads within the R5 team (`ps -a` parsed with awk; `ps -a TEAM` prints nothing).
- Boot order as R5's Bootscript: app_server (thread "picasso"; first start scans fonts, up to 120 s),
  registrar ("_roster_thread_"), the app_server then load_image()s input_server, then Tracker, Deskbar.
  R5's environment from SetupEnvironment with real R5_ROOT paths (exec/runtime loader don't map paths).
  LIBRARY_PATH must keep Renku's libroot ahead of R5's beos/system/lib/libroot.so (%A/lib last).
- Shutdown DANGER: R5's registrar at shutdown unmount()s every volume and kill()s every team it sees
  until it is gone; the first test killed Renku's Tracker, Deskbar and sshd. Now R5 programs see only
  R5 teams (_get_next_team_info filtered to teams with libr5shim loaded), may kill/signal only those,
  and mount/unmount are refused. _kshutdown_ kills the R5 teams and r5host; for restart it first forks
  `sh $R5_BOOT` (run-r5.sh, which clears R5's environment) and waits for the child's exec (CLOEXEC
  pipe) so it isn't killed with the shim's teams. Tested: R5 Deskbar "Shut Down", `shutdown`,
  `shutdown -r`.
- Packagefs mounts (system, config) are hidden from R5 (_kstatfs_ iteration, mount notifications).
- Crashes: the shim installs SIGSEGV/SIGBUS/SIGILL/SIGFPE handlers, so Renku's debug_server isn't
  called; report (registers, frame-pointer stack as image + offset) in /tmp/r5/crash-<prog>-<team>.log,
  then the team dies. R5's registrar drops it from Deskbar; Tracker can be restarted with
  `run-r5.sh beos/system/Tracker`. An app_server or registrar crash ends the world.
  R5SHIM_DEBUGGER=1 restores the Debugger. tools/r5stack works on R5 teams for hangs.
- tests/smoke.sh: start, 5 teams, screen not blank, Renku untouched, R5 shutdown, only R5 gone. Passes
  on r5as2 (~15 s). Package path tested: r5world.hpkg from git HEAD, `pkgman install`, VM reset,
  Renku Deskbar > Applications > "BeOS R5" brings up the R5 desktop (work/package-launch.png).
  Dropping the hpkg into /boot/system/packages on r5as2 asked to update haiku from the repo instead
  (that VM's haiku_devel is a different hrev than haiku); `pkgman install` was fine.

## Sound (shim/media.c, media/r5audio.cpp)
- R5's multi_audio.media_addon scans /dev/audio/multi (opendir/stat/readdir; any non-directory is a
  device). The shim maps R5's /dev/audio to R5_ROOT/dev/audio, where r5setup puts one plain file,
  multi/r5host/1; ioctls on it (matched by device and node) are answered in media.c. R5 uses
  GET_DESCRIPTION, GET/SET_ENABLED_CHANNELS, GET/SET_GLOBAL_FORMAT, GET_BUFFERS, BUFFER_EXCHANGE and
  BUFFER_FORCE_STOP (8020, 8024-8027, 8035, 8038, 8039); info_size of the description is 256.
- BMultiNode asks for 2 buffers of 128 frames and keeps its own buffer index, so each exchange plays
  the buffer whose contents changed (else the next in turn), then sleeps until that buffer's end on
  the system clock. Samples go to a ring area that r5audio creates ("r5audio ring", 16-bit stereo,
  44.1 kHz); r5audio's BSoundPlayer reads it, starting at 2048 frames queued and skipping ahead past
  8192 (the two clocks drift). With no r5audio the shim drops the sound.
- media_addon_server scans /system/add-ons/media; on Renku /system is Renku's, so the shim maps R5's
  /system to R5_ROOT/beos/system.
- Decoders: media_server binds formats to the path each decoder reports for itself
  (_get_image_info), and an app's libmedia looks decoders up under /boot/beos/...; add-ons loaded
  from R5_ROOT reported /boot/r5/beos/..., so nothing matched ("no codec for audio encoding ''").
  Add-on image names are now reported as R5 paths.
- Killed media servers leave 0-byte settings files (MDefaultManager, ...), which media_server then
  reports as damaged; run-r5.sh should remove them before starting it.
- Recording: r5audio makes a second ring ("r5audio input ring") and, while the shim reads it (it
  beats reader_alive), records Renku's default audio input with a BMediaRecorder (connected to the
  input's free output, as Renku's SoundRecorder does; Connect(format) alone fails with "bad
  destination"), converting to 44.1 kHz 16-bit stereo. The recorder delivers big chunks (96 kHz
  input in QEMU), so the shim primes 2048 frames and skips a backlog over 8192.
- R5's multi_audio add-on makes one mono endpoint per channel ("Input 1", "Input 2"), so R5 apps
  record mono from one channel; R5's audio_server reads that mono data as its stereo ADC stream.
- R5's audio_server (old sound API: BDACStream, BADCStream, BSubscriber) needs no /dev/audio/old:
  without USE_OLD_AUDIO it is a media kit client ("Old Programs" in the mixer). It crashed in
  ReadyToRun because libmedia creates BBufferStreams and their buffers with
  create_area(B_ANY_KERNEL_ADDRESS) and hands the pointers to client teams. Those areas now come from
  one pool that every R5 team maps at 0x60000000 (shim/karea.c).
- Tested on r5as4: tests/r5oldtone.cpp (old API, 440 Hz, 5 s) 0 dropouts; with QEMU's hda-duplex
  fed a 1 kHz tone from the host, tests/r5oldrec.cpp records 1000 Hz at unity level, 0 dropouts, and
  the recording plays back in MediaPlayer. Media preferences: the Renku sound page (Setup, About)
  works and a new default buffer size (512) is used after a restart.
- SoundRecorder records the input and plays it back. Its bitmaps used to come back with Bits() NULL
  (InitCheck 0x8000600e): the app_server grows an app's heap with resize_area, which also grows the
  app's clone of it, and the clone (placed anywhere, among the libraries) couldn't grow past about
  1.4 MB. The app_server's own window was fine. libbe's heap clone hints now move down by
  0x80000000 (rw heap 0x50000000) instead of becoming B_ANY_ADDRESS, so the clone has room.
- MidiPlayer needs R5's midi_server: without it, libmidi2's BMidiPort destructor calls debugger()
  ("fRefCount is -1 in BMidiEndpoint destructor") and Renku's crash alert waits, so it looked like a
  hang. With midi_server running, MidiPlayer opens and plays a MIDI file.
- Tested on r5as4 with AUDIO=wav: tests/r5tone.cpp at 440 Hz, 5 s, no dropouts, level 0.177 against
  0.250 for the same tone from a Renku program (R5's mixer is 3 dB lower); BeStartup.wav in
  MediaPlayer; beep; the Media preferences show "Renku sound"; SoundRecorder starts.

## Tracker as a file manager (tested on r5as2)
- Live updates work with no change to notify.c: create, mkdir, rename, rmdir, append (size) and rm,
  from Renku and from the R5 shell, all show up in open Tracker windows. Find (by name) with live
  results updates too. Cosmetic: Path columns and Get Info show real paths (/boot/r5/home/...).
- MIME and launching: double-clicking a text file opens StyledEdit; a JPEG opens ShowImage and shows
  it (work/showimage.png). R5's database sends image/gif to NetPositive (stock R5), and R5 has no GIF
  translator, so ShowImage cannot open GIFs. Open With... lists NetPositive, ShowImage, DiskProbe,
  FileTypes, ZipOMatic. Be menu > Applications lists the apps and launches them (Clock;
  work/bemenu-apps.png).
- Drag and drop: dragging between windows moves; holding the left Windows key (R5's Option) copies
  (work/copy-drag.png). Duplicate keeps attributes. Move to Trash, Empty Trash, Get Info and the
  Attributes menu work, including type-specific columns (Person > Company shows META:company;
  work/attr-columns.png). A right-button drag does nothing in a list view.
- Tracker's automount of the R5 CD is refused by the shim's mount() guard (a mount would be
  system-wide). When Renku mounts the CD (`mount -ro /dev/disk/scsi/2/1/0/raw "/BeOS 5 Pro Edition"`),
  it shows up on the R5 desktop at once, and also at the next R5 start. It opens, and it is read-only
  ("could not create a new folder").
- Paths: R5 libbe's BEntry::GetPath() ends with BPath::SetTo() at libbe 0x14c2c6. kernel.c redirects
  that call and maps R5_ROOT/{beos,home,apps,...} back to /boot/..., so Get Info and the Path columns
  show /boot/home/...; clicking the path opens the folder. getcwd() uses the same map, and chdir()
  maps forward (before, "cd /boot/home/x" in the R5 shell failed unless Renku's /boot/home had x).
  R5 Terminal's title is "Terminal N" and never shows the cwd.
- Networking: R5 programs link libnet.so, which on Renku is libnetwork, so sockets are Renku's. DNS
  failed at first: Renku's libnetwork calls find_directory() for its settings (resolv.conf, hosts),
  and the shim answered with R5's directories. find_directory() now passes calls from images under
  /boot/system to Renku's.
  - ftp to ftp.gnu.org logs in and talks. Listings fail: R5's ftp has no passive mode, and the
    server refuses PORT from behind QEMU's NAT.
  - telnet works from R5 Terminal, interactive and from a pipe (`(echo x; sleep 2) | telnet 127.0.0.1
    22` prints sshd's banner and reply). Needed 'ichr'/'ochr' and _socket_interrupt() (tty.c).
  - ping: "send: General system error" (raw socket).
  - NetPositive fetches http://example.com (the window title becomes "Example Domain"), then hangs
    drawing it: its window thread waits in BBitmap::AddChild -> view_builder -> _BSession_::sread
    while the app_server's o:: thread for that bitmap waits in sread2. HTTPS is not expected to
    work (2000-era SSL).
  - R5's Network preferences don't load (missing _net_settings_save and other private libnet
    calls), so they can't touch Renku's settings; R5 keeps its own settings in R5_ROOT anyway.
- Right-button drag works: on release R5 Tracker offers Create Link / Relative Link / Move / Copy Here
  (work/right-drag-menu.png). It has to start moving soon after the press. Test scripts that held
  the button about 0.4 s first got nothing.
- Hangs (fixed in ee28943): the app_server deadlocked (all window lock users in ReadLock, one thread
  in WriteLock). Cause: R5's getpid() returns the thread id and Renku's the team id; see "The
  app_server deadlock" under "Bundled apps and preferences". One capture
  (tools: scratchpad r5peek, lock words + frame args): the write owner w:livetest (recursion 2) called
  ReadLock via grLock -> LockPort with thread id = the app_server main thread, taken from its
  RenderContext's owner field (+0x16c, used when >= 0). So the recursion check failed and it waited on
  itself, with w:Desktop queued as writer.
- Once, Tracker crashed in _CEventPort_::GenerateMessage (libbe 0x138546, reading just below the
  client's event area) during a modifier-key drag, and the app_server then crashed freeing that
  window's SEventPort (0x39568), which ended the world. Not reproduced since; it may be the same lock
  bug.
- Killed apps: the app_server removes their windows at once; the registrar polls, so the Deskbar
  entry goes within about 25 s. Windows that stay are the deadlock above, not missing cleanup.

## Bundled apps and preferences (shim/apps.c; tested on r5as)
Preference changes stay in R5's home/config/settings: after all the tests below, nothing in Renku's
/boot/home/config/settings or /boot/system/settings was newer than a marker file made before them.
| App | State | Notes / cause |
|---|---|---|
| Tracker | works | Crashed seconds after start in DeviceList::ScanDirectory (automounter): Renku's B_GET_GEOMETRY (24 bytes) and B_GET_PARTITION_INFO (adds physical_block_size) wrote past R5's structs and smashed the stack. apps.c converts both. |
| Terminal | works (partly) | /dev/pt and /dev/tt are the same on Renku. `/bin/sh -login` is now R5's bash 2.03 with R5's /etc/profile: "/bin/x" and "/etc/x" map to R5's file when R5 has one. Typing, ls, ps work. Ctrl+C, echo, backspace, `stty -a` and `stty size` after a resize work (shim/tty.c, "Terminal and tty"). |
| StyledEdit | works | Typing, menus, Save As panel, file plus R5 attributes (styles, wrap, be:encoding, BEOS:TYPE). The panel opens in the launch cwd (/boot/r5 from run-r5.sh). |
| ShowImage | works | PNG through R5's PNGTranslator (no GIF translator in R5). |
| NetPositive | works | Start page, then http://example.com loads and draws (several windows, one team). Once, a URL typed 2 s after launch, during the start page load, hung the window in BBitmap::AddChild -> view_builder -> sread with the app_server's threads idle in sread2 and both session ports empty (the server never sent the reply); 20 scripted rounds of the same (type the URL 2 s after launch, check every thread for view_builder) did not reproduce it. HTTPS is not expected to work. |
| Pulse | works | Shows 4 CPUs with load. |
| DiskProbe | works | Probes /dev/disk/scsi/2/0/0/0 read-only: a disk device an R5 program opens for writing is reopened read-only by open() and refused (B_READ_ONLY_DEVICE) by _kopen_/_kopen_vn_ (apps.c r5_is_written_disk), so R5 never writes Renku's disks; pwrite on it fails. Files: edits a byte and saves. |
| Time | works | Needed _kget_rtc_info_, _kget_tzfilename_, _kset_tzfilename_ (from Time's call sites). The R5 world keeps its own time zone in home/config/settings/r5shim_timezone; set_timezone and stime never touch Renku's zone or clock. The year shows 2010 (R5's date control). |
| Fonts | works | Applies when its window closes (FontPanel::QuitRequested calls Apply), so killing it loses the change; then new apps use the font (StyledEdit at 12 pt). Font_Settings gets mode 0000: Fonts calls creat(path, 2), an R5 bug, harmless as uid 0. |
| Menu | works | Changes apply at once (Always Show Triggers underlines in all menus). |
| Keymap | works | Azerty applies to typing in the R5 world; only R5's home/config/settings/Key_map changes, Renku's Key_map stays the same (md5). |
| Mouse | works | Settings go to R5's Mouse_settings. Speed and acceleration don't move our pointer: r5host_input sends absolute positions (cursor at the expected spot with Speed at Fast). |
| Backgrounds | partly | Colour applies to the R5 desktop at once. The image chooser lists folders but no images: its ImageFilter (BTranslatorRoster::Identify, group 'bits') opens the PNGs and rejects them, while ShowImage reads the same files. Cause not found yet. |
| ScrollBar | works | New scroll bars take the style (single arrows in a new StyledEdit window); existing ones keep theirs. |
| Workspaces | broken | Draws, but switching does nothing (a click on another workspace, or Alt+F2); nothing logged. The switch goes through the app_server and r5host.accelerant: not investigated. |
| Keyboard | works | Repeat rate and delay saved in R5's Keyboard_settings. |
| DataTranslations | works | Lists R5's translators; their settings views load (PNG interlacing). |
| FileTypes, Screen | start | Windows draw fully; settings changes not tested. Screen only changes the R5 mode, which r5host follows (r5host commit 0842f6b); Renku's mode is never set. |
| Network (pref) | broken | Imports _netconfig_set, _net_settings_open, _net_settings_save (R5 libnet private). Leave it: Renku does networking. |
| PoorMan | works | Needed R5 libnet's _start_thread (apps.c: spawn and resume at priority 10, like R5's pool). Serves /boot/home/public_html: wget http://127.0.0.1/ on Renku gets the page. |
| MediaPlayer, SoundRecorder | see Sound | media_server and r5audio (media agent). |
| CodyCam | skipped | |
| Chart (demo) | works | In a window with Display: DrawBitmap, 60 frames/s (work/demo-chart.png). DirectWindow is greyed out: r5host.accelerant offers no direct mode. FullScreen / Auto demo shows a black screen. |
| FontDemo (demo) | works | Text, size, shear and rotation sliders, anti-aliasing (work/demo-fontdemo.png). |
| GLTeapot (demo) | works | R5's own software libGL (/boot/r5/lib/libGL.so), about 670 frames/s in its window (work/demo-glteapot.png). |
| Minesweeper (demo) | works | Plays. The R5 Pro demos folder has only these four (symlinks to /boot/beos/apps, which resolve); BeBounce, Kaleidoscope and Mandelbrot are not on the R5 CD. |

Missing imports were found by comparing every app's and library's undefined symbols with R5's libraries,
Renku's libroot/libnetwork/libbsd/libnet and the shim (nm -D). Only Time, Network, PoorMan and libatalk
were left.

### Renku programs started from the R5 world
load_image and execve drop LD_PRELOAD and LIBRARY_PATH for programs outside R5_ROOT, so a Renku binary
runs without the shim. With the shim, Renku's ls printed "total 0" (the shim's stat has R5's layout) and
saw R5's /boot/home.

### The app_server deadlock (fixed: getpid)
- What it looked like: the R5 screen stops updating, the clock freezes, new apps hang in
  BApplication. In the app_server one thread waits in SuperDoubleExtraSpecialRWLock::WriteLock on the
  global window lock (0x1231b4) and every other user waits in ReadLock. Repro: start and kill Pulse
  with Deskbar running (hung within 3 to 11 rounds), or a new Terminal while Deskbar resizes.
- Lock layout, from the binary: count at +0 (readers +1, a writer -100000), reader sem +4, writer sem
  +8, write owner thread +0xc, recursion +0x10, benaphore +0x14. ReadLock(long)/WriteLock(long) take
  the thread id from the caller; recursion is honoured only when that id is the write owner.
- Evidence: at the hang the lock read count -99994, write owner 9891 = the app_server's MAIN thread,
  recursion 4, while the main thread sat idle in dequeue_message and w:Deskbar waited in ReadLock
  (resize -> Expose -> ClearViews -> grLock -> LockPort). The boot agent's captures showed the same
  thing from the other side: a window thread locks under one id and relocks or unlocks under another,
  so it waits on itself or leaks the write lock.
- Cause: xgetpid() (0x6fca8) caches one (stack page, thread id) pair behind a spin flag (0x112f64); when
  the flag is busy it calls getpid() (0x6fd20). R5's getpid() is the calling thread's id: R5 libroot
  `__getpid` is `mov %fs:0x4,%eax`, and `_init_tls` (run by `thread_start` and `initialize_before`)
  stores `_kfind_thread_(0)` in that slot. Renku's getpid() is the team id, which is the main thread's
  id. So under contention a window thread took the lock as "main".
- Fix (apps.c): getpid() returns find_thread(NULL) when called from an image under R5_ROOT, and the team
  id otherwise (the shim and Renku libraries keep pid semantics). After it: 30 of 30 Pulse kill rounds
  with Deskbar running, twice; StyledEdit with the Save panel and NetPositive loading a page work.
  The xgetpid cache-hit patch stays (a new thread can get a dead thread's stack page).
- Tools: build/r5stack TEAM prints every thread's stack as image + offset; resolve app_server and libbe
  offsets against `objdump -d` of the R5 binaries (offset = address in the file, the images are linked
  at 0). r5stack used to leave R5's picasso thread stopped: a thread in receive_data only stops when data
  arrives, which is after r5stack has gone. That thread then went to the debug_server, and no app could
  connect. Fixed in 6a24720 (receivers are skipped). For kernel stacks, use KDL over QEMU
  (alt-sysrq-d, `sc THREAD`, `co`; the output lands in the VM's serial.log).


## BDirectWindow and full screen (accelerant/r5host.c, host/r5host.cpp; tested on r5as2)
- Direct mode gate: libgame's `BDirectWindow::SupportsWindowMode` sends app_server command 0xf2c and
  reads bit 0 of the reply. The app_server sets it only if the accelerant gave B_SET_CURSOR_SHAPE,
  B_MOVE_CURSOR and B_SHOW_CURSOR (BGraphicDevice +0x9c/+0xa0/+0xa4, hooks 0x200-0x202) and the mode
  flags have B_HARDWARE_CURSOR (0x8). Frame buffer config and B_PARALLEL_ACCESS were already there.
- Hardware cursor: the accelerant keeps shape and visibility in the shared area (cursor_serial);
  r5host turns it into a BCursor over its view (R5 masks: AND 1 = transparent, XOR 1 = black).
  Position is the real pointer's, so move_cursor is empty. R5 no longer draws the cursor into the
  frame buffer.
- Client pointer: the app_server passes its own frame buffer address to BDirectWindow
  (`InitData` clones the app_server's info area) and BWindowScreen clients. On R5 that was a kernel
  address. libr5shim (kernel.c, map_frame_buffer) clones r5host's area at R5HOST_FB_BASE 0x6c000000
  in every R5 team and the accelerant uses that mapping, so the address is valid everywhere.
- Colour spaces: modes are offered in B_RGB32, B_RGB16, B_RGB15 and B_CMAP8. set_indexed_colors
  fills the shared palette; r5host keeps a copy of the last raw frame and converts only changed rows.
  Only R5's mode changes (r5host resizes its window); Renku's real mode never does.
- Results: Chart DirectWindow 60 fps at ~1.3% CPU; Chart FullScreen and Auto demo draw (they use
  BDirectWindow::SetFullScreen, not BWindowScreen); tests/r5screen.cpp (BWindowScreen, built with
  Renku headers, so it builds R5's object in a buffer and calls it non-virtually) works in 32 and 8
  bits, and the desktop comes back at 1024x768. No deadlock seen in this round (after ee28943).
- Page flipping: the virtual size may exceed the display (up to the frame buffer's 5120-byte rows x
  1024), and move_display_area sets display_x/y, from which r5host reads. `r5screen 32 flip`
  (SetFrameBuffer 640x960, MoveDisplayArea) alternates its two halves.
- debugger() called by R5 code (libmidi2) now writes /tmp/r5/crash-<program>-<team>.log and ends
  the team, as R5's debug_server did without a debugger; run-r5.sh starts midi_server.

## Terminal and tty (shim/tty.c)

From R5's Terminal, stty, sh and telnet binaries:
- termios needs no conversion: TCGETA/TCSETA*/TCFLSH/TIOCGWINSZ/TIOCSWINSZ have the same numbers, and
  R5's struct termios (32-bit flag words) lines up with Renku's (16-bit flags, speeds in the high
  halves): flags, c_line and c_cc[11] at 19 sit at the same offsets.
- R5 Terminal sends two private ioctls to the pty master: 'pgid' (group by value, after
  load_image() and setpgid(child, child)) and 'wsiz' (struct winsize*, on resize) -> TIOCSWINSZ.
- Renku's tty takes a foreground group only from its session, and R5's shell never had a
  controlling tty, so Ctrl+C reached nobody. A program R5 starts with load_image() while its fd 0 is a
  tty that isn't the caller's controlling tty gets R5SHIM_SETSID; the parent's setpgid() for it is
  skipped and the child's shim does setsid(), TIOCSCTTY and tcsetpgrp(). The variable is removed from
  the original environ array in place: R5's bash reads main()'s envp, so unsetenv() wasn't enough
  and every command bash ran stole the tty. 'pgid' is then a no-op.
- Ctrl+C never writes ^C. BTermView::KeyDown (key 0x4e with Control) sends 'sig2' to BShell::Data,
  which makes the master O_NONBLOCK so the reader/writer threads come back idle; then
  BShell::Obj::sigproc does TCFLSH and ioctl 0x800a (TCSETDTR) with 1, which R5's pty master took
  as "interrupt the foreground group". Renku doesn't wake a read() that is already blocked when
  O_NONBLOCK is set, so sigproc never ran. The shim's fcntl(): turning on O_NONBLOCK on a pty master
  (/dev/pt/*) without a TCFLSH just before writes VINTR to it, if ISIG is set; Renku's tty then
  signals the group, and the echo wakes the reader. 0x800a on a master is a no-op.
- telnet's tty_select() polls with 'ichr'/'ochr' (int*, > 0 = ready), on any fd: FIONREAD's count
  where Renku has one, else poll(). It waits in two threads and stops the other with R5's
  _socket_interrupt(), a no-op in Renku's libnetwork (and SIGINT is ignored), so it hung when input
  ended. The shim's select() waits in 100 ms slices and fails with EINTR after a
  _socket_interrupt(). telnet's kill(thread, SIGINT) prints "kill of Renku team N refused"
  (kernel.c's kill() takes the thread id for a team); harmless, the signal is ignored there.
- Tested in R5 Terminal on r5as3: Ctrl+C ends `sleep 300` and `cat`; `cat` echoes, backspace
  erases; `stty -echoe` shows in `stty -a` and back; dragging the window bigger: `stty size`
  24 80 -> 38 114; telnet to sshd interactive and from a pipe.


## Audit fixes: what R5 programs may touch (tested on r5as2 with crafted programs)
- R5 path calls not wrapped went to Renku unmapped: rmdir("/boot/home/x") removed Renku's dir, creat()
  wrote Renku's home. Now mapped: rmdir, remove, creat, freopen, link, mkfifo, mknod, dev_for_path
  (a1c7efa). Still unmapped: mkstemp (1 binary), pathconf, and system/popen/exec[lv]p? (they run
  Renku's /bin/sh with the shim preloaded; the shim's execve isn't used by Renku's libroot internally).
- Renku's fopen/freopen don't go through the shim's open(): fopen(raw disk, "r+") was writable; now
  reopened read-only (dba1c48, a1c7efa).
- Links: contents are stored mapped (the kernel follows them as Renku paths), readlink maps back
  (ab79251). Links made earlier still point at Renku paths.
- suspend_thread, set_thread_priority, delete_port, delete_sem worked across teams on Renku; now
  refused for Renku teams like kill (dba1c48). kill() on a thread id goes to send_signal, as R5's did.
- r5setup --force only removes directories in a root that already holds R5 (ab142f6).

## Keyboard layouts, drag and drop, key repeat (host/, input/; tested on r5as3)

- Layouts: r5host forwards Renku's resulting bytes (UTF-8) with each key, and R5 programs use
  those: R5's own keyboard add-on isn't loaded, and R5's input_server doesn't redo them from its
  keymap. With Renku's German keymap, R5 StyledEdit and Terminal got z/y swapped, ß ä ö ü,
  AltGr+Q @, AltGr+7/0/ß { } \, Shift+2/3 " §, dead keys ´e é and `a à (screenshot ~/VMs/r5as3/shots/k8c.png). The
  euro sign arrives as E2 82 AC but R5's fonts have no glyph for it. The ^ key gives nothing
  and ^a gives a in Renku's own Terminal too (a Renku keymap matter, not r5host).
- r5host also writes Renku's key map as R5's Key_map at start (same file format: key_map in
  big-endian words, chars size, chars; byte-identical to Renku's file), so R5's Keymap
  preferences and get_key_map() show Renku's layout. A change in R5's Keymap lasts until the
  next start.
- Drag and drop Renku -> R5: files dropped on r5host's window go to the add-on (port
  "r5host drop": point and Renku entry_refs). R5's app_server only drops at the end of a drag
  one of its clients started, so the add-on (in R5's input_server, an R5 BApplication) puts a
  16x16 borderless window of its own (plain BWindow/BView, no subclass, so no vtable
  differences matter) under the point, sends a mouse down, calls DragMessage() with
  B_SIMPLE_DATA + "refs", hides the window and sends the mouse up. The target gets a normal R5
  drop. Tested: on R5 Terminal (inserts the path), on R5's desktop (Tracker copies the file
  there), on the Deskbar entries of StyledEdit and ShowImage (they open the Renku file through
  the ref). R5's StyledEdit and ShowImage windows themselves ignore dropped files (no
  B_SIMPLE_DATA handling in either binary), as on R5. The path an R5 program shows for a Renku
  file under /boot/home is Renku's, and in R5 that path names R5_ROOT/home: opening by ref works,
  reopening by path doesn't.
  The helper window must not be titled like the port: a window's port carries its title, and
  find_port() picked it.
- R5 -> Renku (not done): the add-on would need to see R5 drags leave the window. A drag that
  ends over r5host's own edge isn't visible to R5 apps; it would take an R5 window along the
  border or a hook in the app_server's drag tracking, then r5host starting a Renku drag
  (DragMessage with Renku refs for the R5 files, which are Renku files) when the pointer
  leaves.
- Key repeat: R5 takes repeated B_KEY_DOWNs with be:key_repeat (a held key injected on the
  input port gave 11 characters). Renku itself doesn't repeat keys held through QEMU (QMP
  key-down, 2 s, key-up gives one character in Renku's Terminal too: QEMU's PS/2 has no
  typematic), so a real held key couldn't be tested here.

## R5 programs and Renku's files (shim/kernel.c, r5shim.c, vfs.c)
- The default: R5 reads every Renku file, but write, rename and delete are refused in /boot/system
  (settings and non-packaged included) and in the /boot root itself (B_NOT_ALLOWED / EPERM; the first
  5 refusals per program are logged). _kwfsstat_ renames only a volume mounted at R5_ROOT. Other
  volumes stay open to R5's Tracker. To change it: protected_dir() and r5_own_volume() in kernel.c.
- The check asks the kernel where the entry's directory is (_kern_open_dir, then
  _kern_entry_ref_to_path), so "..", links and fd-relative paths count. Covered: open (write modes),
  fopen/freopen, creat, unlink, remove, rename, mkdir, rmdir, link, symlink, mkfifo, mknod, mkstemp,
  chmod, chown, utime, and R5 libbe's _kopen_, _kopen_vn_, _kmkdir_, _krmdir_, _kunlink_, _krename_,
  _ksymlink_, _kwstat_. fds R5 libbe opens on protected files are remembered (up to fd 1024), so
  attribute writes through them are refused too. Renku libraries inside R5 programs (libnetwork) are
  exempt in the POSIX calls.
- R5's Tracker shows "Sorry, could not create a new folder." in /boot/system/settings; browsing works.
- system, popen and exec[lv]p? run through the shim's execve: "/bin/sh" is R5's bash 2.03.

## Seamless mode: accelerant side (accelerant/r5host.c; tested on r5x64-4)
- r5host sets seamless_width/height (r5host_shared) to Renku's screen size before R5 starts, with a
  frame buffer that holds it; the accelerant adds that size in all 4 colour spaces to its modes. The
  mode list uses the size the last mode_count saw. The switch is R5's own BScreen::SetMode from an R5
  program (r5side's helper; tests/r5mode.cpp does it by hand).
- R5 libbe: SetMode(mode, def) = SetMode(0xffffffff, mode, def), app_server command 0xeeb. After a
  switch of the current workspace, GetMode(i) gave the new size for all 9 workspaces. A switch takes
  about 1 ms; r5host follows.
- Tested 1024x768 <-> 1280x800 and 1920x1080 (8.3 MB frame buffer at 0x6c000000 in every r5run team):
  Tracker's desktop and Deskbar follow (Deskbar moves to the new top right), StyledEdit draws.
  R5 does not move windows back on screen when the screen shrinks (tests/r5win.cpp: a window at
  1000,600 stays there after 1280x800 -> 1024x768): whoever restores the windowed mode must move them.
- Cursor: the hardware cursor path (see "BDirectWindow and full screen") already keeps it out of the
  frame buffer; checked under the pointer with r5shot.
- Dirty tracking: the app_server asks for hooks 0x400-0x403 (blit, fill, invert, span) but draws text,
  bitmaps and everything else straight into the frame buffer, so the accelerant can't list what
  changed; r5host keeps comparing rows. Cost of a full compare on r5x64-4 (tests/scanbench.c, ms per
  frame, r5host's 32-bit words / 64-bit words): 1280x800 0.32 / 0.23, 1920x1080 0.71 / 0.54,
  2560x1440 1.41 / 1.13; a full copy costs 0.22 / 0.45 / 0.96. So 30 Hz at 1920x1080 is about 2% of
  one CPU, the 8 Hz idle poll 0.5%.
- Test: tests/seamless64.sh (with build/seamlessprobe) on r5x64-4. Windowed start, StyledEdit and
  Terminal, 'r5sl' on: R5's size = Renku's, one r5host window per shown R5 window at its footprint,
  screen pixels = frame buffer, an R5 drag of Terminal's tab (r5host_events on "r5host input") moves
  its r5host window; 'r5sl' off: one "BeOS R5" window, R5 back at 1024x768, Terminal moved back on
  screen by r5windows; then a start with R5HOST_SEAMLESS=1; no crash reports. Passed 3 runs in a row
  on accel 605c7fb (host 5f25f1c, r5side 7b1d881). One earlier run (host 2df4849) had 0.4% pixel
  matches once, not seen again; the probe now saves the screen to /tmp/r5/seamless-screen.ppm then.
- Both frame styles (accel d517319 + later; host 2bea492, r5side bb1dc6d/74589ab, r5run rebuilt):
  seamless64.sh part 1 R5 frames, part 2 'r5sl' frame=renku at run time (windows at R5's content
  frame, a move of Terminal's Renku window moves R5's), part 3 R5HOST_SEAMLESS_FRAME=auto picks
  Renku frames on r5x64-4 (no compositor; r5host.log says so). Passed 3 runs in a row. A Renku
  window of another app (a Tracker window) over the R5 windows fails the pixel check: keep the top
  left of the screen clear.
- Pointer: R5's 16x16 cursor over R5 windows, Renku's (larger) hand over Renku's desktop and Deskbar
  (QEMU screenshots).

## Seamless mode: the R5 window list (tools/r5windows.cpp; tested on r5x64-2)
- r5windows is an R5 program (gcc 2.95, R5's libbe, classes declared by hand). It creates the area
  "r5host windows" (accelerant/r5host_shared.h) and fills it. run-r5.sh copies it into
  R5_ROOT/beos/system/servers and starts it: r5run can't run an R5 program from outside R5_ROOT,
  because R5 libbe then can't find its own image. It marks itself B_BACKGROUND_APP (attribute on
  its own file) so R5's Deskbar doesn't list it.
- R5 libbe's private calls, checked with objdump:
  - `int32* get_token_list(team_id, int32* count)` is app_server command 0xf20 and returns a
    malloc'd token array; team -1 gives every window, front to back.
  - `window_info* get_window_info(int32 token)` is 0xf1e and returns a malloc'd struct (team,
    server_token, thread, client_token, client_port, workspaces, layer, feel, flags,
    left/top/right/bottom, show_hide_level, is_mini, name).
  - `do_window_action(int32 token, int32 action, BRect, bool zoom)` is 0xf1f: 0 minimizes, 1
    brings to front (and restores). R5's BRect has a copy constructor, so gcc 2.95 passes it by
    reference.
  - The private `BMessenger(team, port, token, bool)` stores port at +0, token at +4, team at +8.
    With client_port/client_token it reaches the window's BWindow, for scripting ("Look", "Frame",
    "Hidden") and B_QUIT_REQUESTED.
- window_info's frame is the window's whole footprint, tab height included, not BWindow::Frame().
  Measured with tests/r5looks.cpp and r5shot:
  - Titled and document windows: 5 px border, 19 px tab, tab width = be_bold_font title width
    + 36, + 18 each for the close and zoom boxes.
  - Floating windows: 3 px border, 15 px tab, be_plain_font + 23, + 14 per box.
  - Modal windows have a 5 px border with no tab; bordered windows 1 px; no-border windows 0.
  - The tab starts at the footprint's left edge and is clipped to the window's width.
- window_info has no "active" flag. r5windows takes the frontmost normal-feel window that is
  shown on the current workspace.
- Minimized windows have is_mini and show_hide_level > 0.
- Tracker's desktop window is feel 1024, titled "Desktop". Deskbar's window is titled "Deskbar".
  Both can be hidden by scripting "Hidden"; with the desktop window hidden, the app_server shows
  the desktop colour.
- BScreen::SetMode(i, ...) on the current workspace changes what GetMode returns for the others,
  so r5windows reads every workspace's mode before it sets any. R5 doesn't move windows back on
  screen when the screen shrinks; RESTORE_MODE does that by scripting "Frame".
- Window events: R5's app_server does not send B_WINDOW_ACTIVATED, B_WINDOW_MOVED or mouse and
  key events as BMessages over the window's port. It puts them in a queue it shares with the
  window, and writes only a 22-byte "_EVP" message (port code 1) to wake the window. On 64-bit,
  x64/kobj_windows.c counts those writes in the app_server's r5run (event_serial, event_sem).
  So the active window can't be read from those messages. r5windows takes the frontmost shown
  window of the registrar's active app (BRoster::GetActiveAppInfo).
- Cost: a full read is one get_token_list plus one get_window_info per window, about 0.3 ms of
  app_server round trip each under r5run.
  - With wake-ups (64-bit, seamless on): on each wake-up, a quick look (token order and the two
    frontmost windows' window_info) every 30 ms while they come and for 150 ms after. A full
    read follows only if the quick look changed, plus a full read every 500 ms as a safety net.
  - Without (32-bit): a full read every 30 ms for a second after a change, then every 100 ms.
  - Seamless off: once a second.
- CPU with 7 windows, seamless on, measured with get_team_usage_info over 10 s (r5windows /
  the R5 app_server):

  | Case | Before (polling) | After (wake-ups) |
  |---|---|---|
  | Idle | 0.85% / 1.18% | 0.29% / 0.52% |
  | 60 Hz mouse moves through r5host's input port | 0.84% / 1.91% | 1.05% / 2.06% |

  With seamless off and the same mouse moves: 0.42% / 1.41%. Under constant mouse motion the
  quick looks cost a little more than slow polling; in return, changes are seen at once.
- 32-bit (r5as2, the shim, polling): the same list and geometry as on 64-bit. All requests work
  (move/resize, activate, minimize, restore, close, quit, workspace, mode and back), and so does
  seamless on/off. Idle with seamless on: 0.33% / 0.50%. Without r5run's emulation, polling is
  cheap there, so the shim doesn't count wake-ups.
- tests/r5windump (a Renku program) prints the area and puts requests in the ring.

## Seamless mode: the Renku side (host/seamless.cpp, host/r5host.cpp; tested on r5x64-1 and r5as2)

- Switch: Command+Shift+S in any R5 window or the "BeOS R5" window, or BMessage 'r5sl' (optional bool
  "on", optional string "frame") to application/x-vnd.idumych-r5host. The "BeOS R5" window has no menu
  bar: it stays exactly R5's screen size. Kept as "seamless 0|1" and "seamless_frame auto|renku|r5" in
  ~/config/settings/r5host_settings; R5HOST_SEAMLESS and R5HOST_SEAMLESS_FRAME override them. Started
  in seamless mode, r5host keeps the "BeOS R5" window hidden until r5windows' area is there (shown
  after 20 s without it).
- r5host sets seamless_width/height to Renku's screen size and sizes the frame buffer for it; on the
  switch it sets enabled, desktop_color (Renku's) and host_team, and asks SET_MODE (again every 5 s
  while R5 has another size). Back to the window: RESTORE_MODE, enabled 0, and the window follows the
  restored mode.
- One BWindow per R5 window of kind normal, not hidden, on R5's current workspace. Who draws the frame:
  - renku: the BWindow has R5's look (titled, document, modal, floating, bordered, no border) and R5's
    flags (not resizable, not zoomable, ...), and covers R5's content frame; Renku's decorator draws
    the tab and border. Moving, resizing (border, document knob), zooming, closing and minimizing
    there go to R5 (MOVE_RESIZE, CLOSE, MINIMIZE); R5's own tab and border aren't shown. R5's menus
    (feel 1025) and windows of unknown look keep the r5 style.
  - r5: a borderless BWindow covering the footprint (content frame grown by the borders, with the
    tab). Without a compositor the strip beside the tab shows R5's desktop in Renku's desktop colour.
    With one (is_composited_desktop()), the window gets B_TRANSPARENT_WINDOW and draws only R5's border
    and tab; the rest stays clear (see-through, clicks go behind, as Renku's Window.dox says).
  - auto (default): r5 with a compositor, else renku; asked on each switch into seamless mode.
  A frame change at run time recreates the windows (no mode switch). UNTESTED: the composited r5 path.
  Writing "composited desktop" true into ~/config/settings/system/app_server/appearance and rebooting
  r5x64-1 still gave "app_server: desktop is not composited" (QEMU), so no VM here has a compositor.
  Menus, alerts and other windows with a feel other than normal or no tab get B_FLOATING_APP_WINDOW_FEEL and B_AVOID_FOCUS
  (no Deskbar entry). All are on all Renku workspaces; R5's workspace is never switched (the simple
  choice: R5 windows on its other workspaces aren't in the frame buffer, so they aren't shown).
- Pixels: FrameMirror compares R5's frame buffer with its copy row by row (0.3 ms at 1280x800, accel
  measured it) and gives the changed rows as bands; each window invalidates only where a band crosses it.
- Input: mouse and keys go to the input port as before, with x, y = screen point / R5 screen size (R5's
  screen is at Renku's 0,0). A mouse down sets B_POINTER_EVENTS, so a drag on R5's tab keeps reaching R5
  while the pointer leaves the Renku window, and R5 moves its window; the Renku window follows the list.
- Both ways (both frames): a first click activates the Renku window (Renku doesn't for
  B_WILL_ACCEPT_FIRST_CLICK) and R5 gets the click; Deskbar activation sends ACTIVATE; Deskbar Ctrl+click (minimize) and restore send
  MINIMIZE/RESTORE; R5 minimizing (double click on the tab) minimizes the Renku window; closing the Renku
  window (B_QUIT_REQUESTED) sends CLOSE; a Renku-side move (scripting) sends MOVE_RESIZE. R5's stacking is
  applied with SendBehind when its order changes, and R5's active window is activated in Renku if the
  user is in R5 (one of ours is active) or the window is new. Windows are created back to front and the
  activation Renku gives a window it shows is not sent to R5, so a mode switch keeps R5's order.
- Limits: the strip beside the tab in r5 frames without a compositor (see above). All R5 windows
  are one Deskbar entry "r5host" (one team); Renku has no per-window icons, so the R5 icons in the list aren't used. R5's Deskbar is always hidden in seamless
  mode. Dragging files out of R5 to Renku works only in the window mode. Files dropped on a seamless
  window go to R5 at that point (tested: a PNG dropped on R5's file panel; R5's StyledEdit text view
  ignores file drops, as on BeOS). Deskbar shows the team as "r5host": the name is the executable's,
  and R5's shutdown (shim, r5run) finds r5host by that name, so renaming it isn't a cheap change.
