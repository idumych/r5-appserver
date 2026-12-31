/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * The shared area between r5host (the Renku window) and r5host.accelerant.
 */
#ifndef R5HOST_SHARED_H
#define R5HOST_SHARED_H

#include <SupportDefs.h>

#define R5HOST_AREA_NAME	"r5host framebuffer"
#define R5HOST_MAGIC		0x52354853	/* 'R5HS' */

typedef struct r5host_shared {
	uint32	magic;
	uint32	width;
	uint32	height;
	uint32	bytes_per_row;
	uint32	offset;			/* of the frame buffer, from the area start */
	uint32	size;			/* of the frame buffer */
} r5host_shared;

#endif	/* R5HOST_SHARED_H */
