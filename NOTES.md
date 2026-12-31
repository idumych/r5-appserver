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
- Not working yet: node monitor and live query messages. The calls succeed, but Renku's kernel sends
  KMessages ('KMsG' magic, port code 'pjpp'), which R5's BLooper can't unflatten. Needs a translating
  port/thread or a hook in R5's message reading.
- Tested with R5's listattr, catattr, addattr, rmattr, copyattr, settype, query (-a, -v), mkindex, lsindex,
  rmindex, df, and a storage-kit test (BDirectory, BEntry, BFile, BSymLink, BNode attrs, BVolume) run on R5 libbe.
