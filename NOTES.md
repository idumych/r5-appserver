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
