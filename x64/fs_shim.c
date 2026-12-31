/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The 32-bit shim's file system code, shared with r5run: R5's paths and
 * the write guard (shim/r5paths.c) and the VFS calls (shim/vfs.c), built
 * for r5run without the shim's POSIX interposers (R5_X64). x64/r5fs.c
 * calls them from the emulated R5 kernel calls.
 */

#define R5_X64 1

#include "../shim/r5paths.c"
#include "../shim/vfs.c"
