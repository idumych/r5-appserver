/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 */
#ifndef R5SHIM_H
#define R5SHIM_H

#include <stddef.h>

/*!	Returns the Renku path for an R5 path: in buffer, or path itself. */
const char* r5_path(const char* path, char* buffer, size_t size);

#endif	/* R5SHIM_H */
