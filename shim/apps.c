/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * Fixes for R5 applications (Tracker, the bundled apps and preferences)
 * running on Renku.
 *
 * Device ioctls: the opcodes are the same on R5 and Renku, but two
 * structures grew on Renku. R5 callers pass R5's size, so Renku's driver
 * wrote past their buffers (Tracker's automounter smashed its stack in
 * DeviceList::ScanDirectory):
 *   B_GET_GEOMETRY        R5 device_geometry is 20 bytes; Renku appends
 *                         bytes_per_physical_sector (24).
 *   B_GET_PARTITION_INFO  R5 partition_info is offset, size,
 *                         logical_block_size, session, partition, device[256];
 *                         Renku inserts physical_block_size after
 *                         logical_block_size.
 */

#include <OS.h>
#include <Drivers.h>

#include <string.h>

#include "r5shim.h"


typedef struct r5_partition_info {
	off_t	offset;
	off_t	size;
	int32	logical_block_size;
	int32	session;
	int32	partition;
	char	device[256];
} r5_partition_info;


/*!	Handles ioctl op on fd for an R5 caller, if it needs converting:
	returns 1 with the result in *_result, else 0. real is Renku's ioctl.
*/
int
r5_convert_ioctl(int fd, unsigned long op, void* buffer,
	int (*real)(int, unsigned long, ...), int* _result)
{
	switch (op) {
		case B_GET_GEOMETRY:
		{
			device_geometry geometry;
			if (buffer == NULL)
				return 0;
			memset(&geometry, 0, sizeof(geometry));
			*_result = real(fd, op, &geometry, sizeof(geometry));
			if (*_result == 0)
				memcpy(buffer, &geometry, 20);
			return 1;
		}

		case B_GET_PARTITION_INFO:
		{
			partition_info info;
			r5_partition_info* r5 = (r5_partition_info*)buffer;
			if (buffer == NULL)
				return 0;
			memset(&info, 0, sizeof(info));
			*_result = real(fd, op, &info, sizeof(info));
			if (*_result == 0) {
				r5->offset = info.offset;
				r5->size = info.size;
				r5->logical_block_size = info.logical_block_size;
				r5->session = info.session;
				r5->partition = info.partition;
				memcpy(r5->device, info.device, sizeof(r5->device));
			}
			return 1;
		}
	}
	return 0;
}
