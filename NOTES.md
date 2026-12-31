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
