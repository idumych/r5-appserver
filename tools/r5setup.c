/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5setup: builds the R5 world (R5_ROOT, default /boot/r5) from the user's
 * own BeOS 5 copy: a CD image (.bin/.cue MODE1/2352, .iso, raw BFS image),
 * a disk device, or an already mounted BeOS 5 volume. Then patches R5's
 * app_server, retags R5's ELF files and installs our shim, accelerant and
 * input add-on. Safe to run again; with no SOURCE it only redoes the steps
 * after the copy. Written for Renku 32-bit (gcc 2.95, no python, no make)
 * and 64-bit Renku (x86_64, gcc 13). On x86_64 the R5 world runs under
 * r5run with R5's own libraries: there is no shim, no library overlay, and
 * R5's files are not retagged; the patch and the add-ons are the same.
 *
 * usage: r5setup [--force] [--root DIR] [--build DIR] [SOURCE]
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __HAIKU__
#include <FindDirectory.h>
#include <image.h>
#endif

/* The app_server area window patch: tools/app_server-window.patch.
   Moves 0x90000000-0xE0000000 to 0x40000000-0x60000000. */
static const struct { long offset; unsigned long old, new_; } kPatch[] = {
	{0x4e401, 0x00050000, 0x00020000}, {0x4e41d, 0x90000000, 0x40000000},
	{0x4e425, 0xdfffffff, 0x5fffffff}, {0x4e42d, 0x8fffffff, 0x3fffffff},
	{0x4e436, 0x70000000, 0xc0000000}, {0x4e43b, 0x90000000, 0x40000000},
	{0x4e443, 0xe0000000, 0x60000000}, {0x4e44a, 0xe0000000, 0x60000000},
	{0x4e456, 0x70000000, 0xc0000000}, {0x4e521, 0x00050000, 0x00020000},
	{0x4e53d, 0x90000000, 0x40000000}, {0x4e545, 0xdfffffff, 0x5fffffff},
	{0x4e54d, 0x8fffffff, 0x3fffffff}, {0x4e556, 0x70000000, 0xc0000000},
	{0x4e55b, 0x90000000, 0x40000000}, {0x4e563, 0xe0000000, 0x60000000},
	{0x4e56a, 0xe0000000, 0x60000000}, {0x4e576, 0x70000000, 0xc0000000},
	{0x4e65a, 0x90000000, 0x40000000}, {0x4e71a, 0x70000000, 0xc0000000},
	{0x4e7cf, 0x90000000, 0x40000000}, {0x4ee0e, 0x70000000, 0xc0000000},
	{0x4f034, 0x00050000, 0x00020000}, {0x4f2f4, 0x70000000, 0xc0000000},
	{0x4f3d1, 0x00050000, 0x00020000}, {0x4f3ed, 0x90000000, 0x40000000},
	{0x4f3f5, 0xdfffffff, 0x5fffffff}, {0x4f3fd, 0x8fffffff, 0x3fffffff},
	{0x4f406, 0x70000000, 0xc0000000}, {0x4f40b, 0x90000000, 0x40000000},
	{0x4f413, 0xe0000000, 0x60000000}, {0x4f41a, 0xe0000000, 0x60000000},
	{0x4f426, 0x70000000, 0xc0000000}, {0x4f4c1, 0x00050000, 0x00020000},
	{0x4f4dd, 0x90000000, 0x40000000}, {0x4f4e5, 0xdfffffff, 0x5fffffff},
	{0x4f4ed, 0x8fffffff, 0x3fffffff}, {0x4f4f6, 0x70000000, 0xc0000000},
	{0x4f4fb, 0x90000000, 0x40000000}, {0x4f503, 0xe0000000, 0x60000000},
	{0x4f50a, 0xe0000000, 0x60000000}, {0x4f516, 0x70000000, 0xc0000000},
	{0x4fb7b, 0x90000000, 0x40000000},
};
#define PATCH_COUNT (sizeof(kPatch) / sizeof(kPatch[0]))

/* Same as tools/r5retag.c. */
static const char kOldTag[] = "GCC: (GNU) 2.9-beos-991026";
static const char kNewTag[] = "GCC: (GNU) 2.95-beos-99102";

static const char* kTopDirs[] = {
	"beos", "home", "apps", "preferences", "var", "demos", NULL
};
static const char* kR5Devices[] = { "keyboard", "mouse", "serial_mouse", NULL };

#ifdef __x86_64__
#	define R5RUN_WORLD 1	/* R5 runs under r5run, not on Renku's libroot */
#else
#	define R5RUN_WORLD 0
#endif

#define BFS_MAGIC1 0x42465331	/* 'BFS1', little endian on x86 volumes */

static char gRoot[1024] = "/boot/r5";
static char gBuild[1024];
static char gMountPoint[256];
static char gTempImage[1100];
static char gDiskImage[256];	/* device registered with diskimage */


static void
fail(const char* format, ...)
{
	va_list args;
	fprintf(stderr, "r5setup: ");
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fprintf(stderr, "\n");
	exit(1);
}


static void
step(const char* format, ...)
{
	va_list args;
	printf("* ");
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
	fflush(stdout);
}


/* Appends a single-quoted copy of s to the shell command in buffer. */
static void
quote(char* buffer, size_t size, const char* s)
{
	size_t at = strlen(buffer);
	if (at + 1 < size)
		buffer[at++] = '\'';
	for (; *s != '\0' && at + 5 < size; s++) {
		if (*s == '\'') {
			memcpy(buffer + at, "'\\''", 4);
			at += 4;
		} else
			buffer[at++] = *s;
	}
	if (at + 1 < size)
		buffer[at++] = '\'';
	buffer[at] = '\0';
}


static int
run(const char* command)
{
	int status = system(command);
	return status == 0 ? 0 : -1;
}


static int
is_dir(const char* path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}


static int
exists(const char* path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}


static void
make_dirs(const char* path)
{
	char buffer[1100];
	char* at;
	snprintf(buffer, sizeof(buffer), "%s", path);
	for (at = buffer + 1; *at != '\0'; at++) {
		if (*at == '/') {
			*at = '\0';
			mkdir(buffer, 0755);
			*at = '/';
		}
	}
	if (mkdir(buffer, 0755) != 0 && errno != EEXIST)
		fail("cannot create %s: %s", path, strerror(errno));
}


static void
copy_file(const char* from, const char* to)
{
	char buffer[65536];
	ssize_t length;
	int in = open(from, O_RDONLY);
	int out;
	if (in < 0)
		fail("cannot read %s: %s (run build.sh first?)", from, strerror(errno));
	unlink(to);
	out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (out < 0)
		fail("cannot write %s: %s", to, strerror(errno));
	while ((length = read(in, buffer, sizeof(buffer))) > 0) {
		if (write(out, buffer, length) != length)
			fail("cannot write %s: %s", to, strerror(errno));
	}
	close(in);
	close(out);
}


/* #pragma mark - finding the BFS volume in an image */


static unsigned long
le32(const unsigned char* p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned long)p[3] << 24);
}


/* A BFS super block sits at byte 512 of the volume: name[32], magic1,
   fs_byte_order, block_size, block_shift, num_blocks (64 bit). Returns the
   volume size, or 0. */
static double
bfs_volume_size(const unsigned char* block)
{
	const unsigned char* super = block + 512;
	unsigned long blockSize = le32(super + 40);
	double blocks = le32(super + 48) + 4294967296.0 * le32(super + 52);
	if (le32(super + 32) != BFS_MAGIC1 || blockSize < 1024 || blockSize > 8192
		|| (blockSize & (blockSize - 1)) != 0 || blocks <= 0)
		return 0;
	return blocks * blockSize;
}


static int
is_raw_cd(FILE* file)
{
	static const unsigned char kSync[12] = {
		0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0
	};
	unsigned char sector[16];
	rewind(file);
	return fread(sector, 1, 16, file) == 16 && memcmp(sector, kSync, 12) == 0;
}


/* Finds the first x86 BFS volume in the image. *raw is set for MODE1/2352
   images; *offset is in 2048-byte data blocks of the image. */
static double
find_bfs(FILE* file, int* raw, long* sectorIndex)
{
	unsigned char sector[2352];
	long index = 0;
	*raw = is_raw_cd(file);
	rewind(file);
	for (;; index++) {
		double size;
		if (*raw) {
			if (fread(sector, 1, 2352, file) != 2352)
				break;
			if (sector[15] != 1)
				continue;	/* only MODE1 data sectors */
			size = bfs_volume_size(sector + 16);
		} else {
			if (fread(sector, 1, 2048, file) != 2048)
				break;
			size = bfs_volume_size(sector);
		}
		if (size > 0) {
			*sectorIndex = index;
			return size;
		}
	}
	return 0;
}


/* For a .cue, returns the .bin it names (or the same name next to it). */
static void
bin_for_cue(const char* cue, char* bin, size_t size)
{
	char line[1100], dir[1024], name[1024];
	const char* slash;
	FILE* file = fopen(cue, "r");
	if (file == NULL)
		fail("cannot read %s: %s", cue, strerror(errno));
	name[0] = '\0';
	while (fgets(line, sizeof(line), file) != NULL) {
		char* start = strchr(line, '"');
		char* end = start != NULL ? strchr(start + 1, '"') : NULL;
		if (strncmp(line, "FILE", 4) == 0 && end != NULL) {
			*end = '\0';
			snprintf(name, sizeof(name), "%s", start + 1);
			break;
		}
	}
	fclose(file);
	if (name[0] == '\0')
		fail("%s names no FILE", cue);
	slash = strrchr(cue, '/');
	snprintf(dir, sizeof(dir), "%.*s", slash != NULL ? (int)(slash - cue) : 1,
		slash != NULL ? cue : ".");
	if (name[0] == '/' && exists(name)) {
		snprintf(bin, size, "%s", name);
		return;
	}
	slash = strrchr(name, '/');
	snprintf(bin, size, "%s/%s", dir, slash != NULL ? slash + 1 : name);
	if (!exists(bin))
		fail("%s: cannot find the image %s", cue, bin);
}


static void
extract_volume(FILE* file, int raw, long index, double size, const char* to)
{
	unsigned char sector[2352];
	double done = 0;
	FILE* out = fopen(to, "wb");
	if (out == NULL)
		fail("cannot write %s: %s", to, strerror(errno));
	fseek(file, 0, SEEK_SET);
	/* seek by sectors to stay below 2 GB offsets per call */
	while (index > 0) {
		long chunk = index > 500000 ? 500000 : index;
		fseek(file, chunk * (raw ? 2352L : 2048L), SEEK_CUR);
		index -= chunk;
	}
	while (done < size) {
		if (raw) {
			if (fread(sector, 1, 2352, file) != 2352)
				break;
			if (fwrite(sector + 16, 1, 2048, out) != 2048)
				fail("cannot write %s: %s", to, strerror(errno));
		} else {
			if (fread(sector, 1, 2048, file) != 2048)
				break;
			if (fwrite(sector, 1, 2048, out) != 2048)
				fail("cannot write %s: %s", to, strerror(errno));
		}
		done += 2048;
	}
	if (fclose(out) != 0)
		fail("cannot write %s: %s", to, strerror(errno));
	if (done < size)
		fail("the image ends inside the BeOS volume; is it complete?");
}


static void
cleanup(void)
{
	char command[1400];
	if (gMountPoint[0] != '\0') {
		snprintf(command, sizeof(command), "unmount ");
		quote(command, sizeof(command), gMountPoint);
		run(command);
		rmdir(gMountPoint);
		gMountPoint[0] = '\0';
	}
	if (gDiskImage[0] != '\0') {
		snprintf(command, sizeof(command), "diskimage unregister ");
		quote(command, sizeof(command), gDiskImage);
		strcat(command, " >/dev/null 2>&1");
		run(command);
		gDiskImage[0] = '\0';
	}
	if (gTempImage[0] != '\0') {
		unlink(gTempImage);
		gTempImage[0] = '\0';
	}
}


static int
try_mount(const char* device)
{
	char command[1400];
	snprintf(command, sizeof(command), "mount -ro -t bfs ");
	quote(command, sizeof(command), device);
	strcat(command, " ");
	quote(command, sizeof(command), gMountPoint);
	strcat(command, " 2>/dev/null");
	return run(command);
}


/* Mounts the BFS volume read-only at gMountPoint, through diskimage if
   mount does not take the file itself. */
static void
mount_volume(const char* path)
{
	char command[1400], line[512];
	FILE* pipe;
	snprintf(gMountPoint, sizeof(gMountPoint), "/tmp/r5setup-%d", (int)getpid());
	mkdir(gMountPoint, 0755);
	if (try_mount(path) == 0)
		return;
	snprintf(command, sizeof(command), "diskimage register ");
	quote(command, sizeof(command), path);
	pipe = popen(command, "r");
	while (pipe != NULL && fgets(line, sizeof(line), pipe) != NULL) {
		char* device = strstr(line, "/dev/disk/");
		if (device != NULL) {
			device[strcspn(device, " \t\r\n")] = '\0';
			snprintf(gDiskImage, sizeof(gDiskImage), "%s", device);
		}
	}
	if (pipe != NULL)
		pclose(pipe);
	if (gDiskImage[0] != '\0' && try_mount(gDiskImage) == 0)
		return;
	rmdir(gMountPoint);
	gMountPoint[0] = '\0';
	cleanup();
	fail("cannot mount the BeOS volume in %s (already mounted? then give its "
		"mount point instead)", path);
}


/* Turns SOURCE into a directory holding the BeOS 5 volume. */
static void
open_source(const char* source, char* volume, size_t size)
{
	char image[1100];
	struct stat st;
	FILE* file;
	double volumeSize;
	int raw;
	long index;
	size_t length = strlen(source);

	if (stat(source, &st) != 0)
		fail("%s: %s", source, strerror(errno));
	if (S_ISDIR(st.st_mode)) {
		snprintf(volume, size, "%s", source);
		return;
	}
	if (length > 4 && strcasecmp(source + length - 4, ".cue") == 0)
		bin_for_cue(source, image, sizeof(image));
	else
		snprintf(image, sizeof(image), "%s", source);

	file = fopen(image, "rb");
	if (file == NULL)
		fail("cannot read %s: %s", image, strerror(errno));
	step("looking for the x86 BeOS volume in %s", image);
	volumeSize = find_bfs(file, &raw, &index);
	if (volumeSize == 0)
		fail("%s holds no x86 BFS volume; is it a BeOS 5 CD image?", image);
	printf("  found a %.1f MB BFS volume (%s image, sector %ld)\n",
		volumeSize / 1048576, raw ? "raw 2352-byte" : "2048-byte", index);

	if (raw || index != 0) {
		snprintf(gTempImage, sizeof(gTempImage), "%s.cd.img", gRoot);
		step("extracting it to %s", gTempImage);
		extract_volume(file, raw, index, volumeSize, gTempImage);
		fclose(file);
		mount_volume(gTempImage);
	} else {
		fclose(file);
		mount_volume(image);
	}
	printf("  mounted at %s\n", gMountPoint);
	snprintf(volume, size, "%s", gMountPoint);
}


/* #pragma mark - steps */


static int
already_copied(void)
{
	char path[1100];
	snprintf(path, sizeof(path), "%s/beos/system/servers/app_server", gRoot);
	return exists(path);
}


static void
copy_tree(const char* volume, int force)
{
	char path[1100], command[4000];
	int i;

	snprintf(path, sizeof(path), "%s/beos/system/servers/app_server", volume);
	if (!exists(path))
		fail("%s does not look like BeOS 5 (no beos/system/servers/app_server)",
			volume);
	/* Only in a root that holds R5: --root /boot --force must not remove
	   Renku's /boot/home. */
	if (force && already_copied()) {
		static const char* kRemove[] = { "beos", "home", "apps", "preferences",
			"var", "demos", "lib", "dev", NULL };
		for (i = 0; kRemove[i] != NULL; i++) {
			snprintf(path, sizeof(path), "%s/%s", gRoot, kRemove[i]);
			if (!exists(path))
				continue;
			step("--force: removing %s", path);
			snprintf(command, sizeof(command), "rm -rf ");
			quote(command, sizeof(command), path);
			if (run(command) != 0)
				fail("cannot remove %s", path);
		}
	}
	for (i = 0; kTopDirs[i] != NULL; i++) {
		snprintf(path, sizeof(path), "%s/%s", volume, kTopDirs[i]);
		if (!is_dir(path)) {
			printf("  (no %s on the volume)\n", kTopDirs[i]);
			continue;
		}
		step("copying %s", kTopDirs[i]);
		snprintf(command, sizeof(command), "copyattr -r -d ");
		quote(command, sizeof(command), path);
		strcat(command, " ");
		quote(command, sizeof(command), gRoot);
		if (run(command) != 0)
			fail("copying %s failed", path);
	}
	/* The CD's read-only files and directories must be writable here. */
	snprintf(command, sizeof(command), "chmod -R u+w ");
	quote(command, sizeof(command), gRoot);
	if (run(command) != 0)
		fail("chmod -R u+w %s failed", gRoot);
}


static void
patch_app_server(void)
{
	char path[1100], orig[1100], command[2400];
	unsigned char* data;
	long size;
	unsigned int i, old = 0, new_ = 0;
	FILE* file;

	snprintf(path, sizeof(path), "%s/beos/system/servers/app_server", gRoot);
	snprintf(orig, sizeof(orig), "%s.orig", path);
	file = fopen(path, "r+b");
	if (file == NULL)
		fail("cannot open %s: %s", path, strerror(errno));
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	data = malloc(size);
	rewind(file);
	if (data == NULL || fread(data, 1, size, file) != (size_t)size)
		fail("cannot read %s", path);
	for (i = 0; i < PATCH_COUNT; i++) {
		unsigned long value;
		if (kPatch[i].offset + 4 > size)
			break;
		value = le32(data + kPatch[i].offset);
		if (value == kPatch[i].old)
			old++;
		else if (value == kPatch[i].new_)
			new_++;
	}
	if (new_ == PATCH_COUNT) {
		step("app_server is already patched");
	} else if (old != PATCH_COUNT) {
		fail("%s is not the BeOS 5 app_server this patch knows (%u of %u "
			"values match); refusing to patch it", path, old,
			(unsigned)PATCH_COUNT);
	} else {
		step("patching app_server (area window 0x90000000 -> 0x40000000), "
			"original kept as app_server.orig");
		if (!exists(orig)) {
			snprintf(command, sizeof(command), "copyattr -d ");
			quote(command, sizeof(command), path);
			strcat(command, " ");
			quote(command, sizeof(command), orig);
			if (run(command) != 0)
				fail("cannot save %s", orig);
		}
		for (i = 0; i < PATCH_COUNT; i++) {
			unsigned char bytes[4];
			unsigned long v = kPatch[i].new_;
			bytes[0] = v & 0xff;
			bytes[1] = (v >> 8) & 0xff;
			bytes[2] = (v >> 16) & 0xff;
			bytes[3] = (v >> 24) & 0xff;
			fseek(file, kPatch[i].offset, SEEK_SET);
			if (fwrite(bytes, 1, 4, file) != 4)
				fail("cannot write %s", path);
		}
	}
	free(data);
	if (fclose(file) != 0)
		fail("cannot write %s", path);
}


static long gRetagged;


static void
retag_file(const char* path)
{
	unsigned char head[4];
	char* data;
	long size, at, count = 0;
	FILE* file = fopen(path, "r+b");
	if (file == NULL)
		return;
	if (fread(head, 1, 4, file) != 4 || memcmp(head, "\177ELF", 4) != 0) {
		fclose(file);
		return;
	}
	fseek(file, 0, SEEK_END);
	size = ftell(file);
	data = malloc(size);
	rewind(file);
	if (data != NULL && fread(data, 1, size, file) == (size_t)size) {
		for (at = 0; at + (long)sizeof(kOldTag) - 1 <= size; at++) {
			if (data[at] == 'G'
				&& memcmp(data + at, kOldTag, sizeof(kOldTag) - 1) == 0) {
				fseek(file, at, SEEK_SET);
				fwrite(kNewTag, 1, sizeof(kNewTag) - 1, file);
				count++;
			}
		}
	}
	free(data);
	if (fclose(file) != 0)
		fail("cannot write %s", path);
	if (count > 0)
		gRetagged++;
}


static void
retag_tree(const char* dir)
{
	char path[2048];
	struct dirent* entry;
	DIR* handle = opendir(dir);
	if (handle == NULL)
		return;
	while ((entry = readdir(handle)) != NULL) {
		struct stat st;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
		if (lstat(path, &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode))
			retag_tree(path);
		else if (S_ISREG(st.st_mode) && st.st_size > 4)
			retag_file(path);
	}
	closedir(handle);
}


/* Links with absolute R5 targets (/boot/beos/apps/StyledEdit, as on the
   CD) are rewritten to the Renku paths they name, so that Renku's kernel
   follows them; r5run maps $R5_ROOT back when R5 reads them. Same rules as
   x64/r5links.sh. Only on x86_64: on 32-bit Renku the shim maps them. */
static long gLinks;


static int
is_top(const char* name, size_t length)
{
	static const char* kTops[] = { "beos", "home", "apps", "preferences",
		"var", "demos", "optional", NULL };
	int i;
	for (i = 0; kTops[i] != NULL; i++) {
		if (strlen(kTops[i]) == length && strncmp(kTops[i], name, length) == 0)
			return 1;
	}
	return 0;
}


static void
rewrite_link(const char* path)
{
	char target[1100], fresh[2200], temp[2200], probe[2200];
	ssize_t length = readlink(path, target, sizeof(target) - 1);
	size_t rootLength = strlen(gRoot);
	if (length <= 0 || target[0] != '/')
		return;
	target[length] = '\0';
	fresh[0] = '\0';
	if (strncmp(target, gRoot, rootLength) == 0 && target[rootLength] == '/')
		return;
	if (strcmp(target, "/system") == 0 || strncmp(target, "/system/", 8) == 0)
		snprintf(fresh, sizeof(fresh), "%s/beos%s", gRoot, target);
	else if (strcmp(target, "/tmp") == 0 || strncmp(target, "/tmp/", 5) == 0)
		snprintf(fresh, sizeof(fresh), "%s/var%s", gRoot, target);
	else if (strncmp(target, "/bin/", 5) == 0
		|| strncmp(target, "/etc/", 5) == 0) {
		snprintf(probe, sizeof(probe), "%s/beos%s", gRoot, target);
		if (exists(probe))
			snprintf(fresh, sizeof(fresh), "%s", probe);
	} else if (strncmp(target, "/boot/", 6) == 0) {
		const char* rest = target + 6;
		if (is_top(rest, strcspn(rest, "/")))
			snprintf(fresh, sizeof(fresh), "%s/%s", gRoot, rest);
	}
	if (fresh[0] == '\0')
		return;
	snprintf(temp, sizeof(temp), "%s.r5setup", path);
	unlink(temp);
	if (symlink(fresh, temp) != 0 || rename(temp, path) != 0) {
		unlink(temp);
		return;
	}
	gLinks++;
}


static void
rewrite_links(const char* dir)
{
	char path[2048];
	struct dirent* entry;
	DIR* handle = opendir(dir);
	if (handle == NULL)
		return;
	while ((entry = readdir(handle)) != NULL) {
		struct stat st;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
		if (lstat(path, &st) != 0)
			continue;
		if (S_ISLNK(st.st_mode))
			rewrite_link(path);
		else if (S_ISDIR(st.st_mode))
			rewrite_links(path);
	}
	closedir(handle);
}


/* R5's roster finds apps by signature with a query over the whole volume,
   so another R5 tree there (an old copy) can have its servers started
   instead of these. Warns about any other tree with an R5 registrar. */
static void
warn_other_trees(void)
{
	char line[1200], mine[1100];
	FILE* pipe = popen("query -a 'name==\"registrar\"' 2>/dev/null", "r");
	int count = 0;
	if (pipe == NULL)
		return;
	snprintf(mine, sizeof(mine), "%s/beos/system/servers/registrar", gRoot);
	while (fgets(line, sizeof(line), pipe) != NULL) {
		char* end;
		line[strcspn(line, "\n")] = '\0';
		end = strstr(line, "/beos/system/servers/registrar");
		if (end == NULL || end[30] != '\0' || strcmp(line, mine) == 0)
			continue;
		if (count++ == 0)
			printf("  WARNING: other R5 trees are on this system; R5 may start "
				"their servers and apps instead of these. Remove or move "
				"them off the volume:\n");
		printf("    %.*s\n", (int)(end - line), line);
	}
	pclose(pipe);
}


static void
build_lib_overlay(void)
{
	char lib[1100], systemLib[1100], from[2200], to[2200];
	struct dirent* entry;
	DIR* handle;
	int count = 0;

	snprintf(lib, sizeof(lib), "%s/lib", gRoot);
	snprintf(systemLib, sizeof(systemLib), "%s/beos/system/lib", gRoot);
	make_dirs(lib);
	handle = opendir(systemLib);
	if (handle == NULL)
		fail("cannot read %s", systemLib);
	while ((entry = readdir(handle)) != NULL) {
		size_t length = strlen(entry->d_name);
		if (length < 4 || strcmp(entry->d_name + length - 3, ".so") != 0
			|| strcmp(entry->d_name, "libroot.so") == 0
			|| strcmp(entry->d_name, "libnet.so") == 0)
			continue;
		snprintf(from, sizeof(from), "%s/%s", systemLib, entry->d_name);
		snprintf(to, sizeof(to), "%s/%s", lib, entry->d_name);
		unlink(to);
		if (symlink(from, to) != 0)
			fail("cannot create %s: %s", to, strerror(errno));
		count++;
	}
	closedir(handle);
	snprintf(from, sizeof(from), "%s/libr5shim.so", gBuild);
	snprintf(to, sizeof(to), "%s/libr5shim.so", lib);
	copy_file(from, to);
	step("%s: %d R5 libraries (all but libroot and libnet) and libr5shim.so",
		lib, count);
}


static void
install_graphics(void)
{
	char path[1100], from[1100];
	int fd;
	snprintf(path, sizeof(path), "%s/beos/system/add-ons/accelerants", gRoot);
	make_dirs(path);
	strcat(path, "/r5host.accelerant");
	snprintf(from, sizeof(from), "%s/r5host.accelerant", gBuild);
	copy_file(from, path);
	snprintf(path, sizeof(path), "%s/dev/graphics", gRoot);
	make_dirs(path);
	strcat(path, "/r5host");
	fd = open(path, O_WRONLY | O_CREAT, 0644);
	if (fd < 0)
		fail("cannot create %s: %s", path, strerror(errno));
	close(fd);
	/* The R5 world's sound card (shim/media.c); R5 sees no other. */
	snprintf(path, sizeof(path), "%s/dev/audio/multi/r5host", gRoot);
	make_dirs(path);
	strcat(path, "/1");
	fd = open(path, O_WRONLY | O_CREAT, 0644);
	if (fd < 0)
		fail("cannot create %s: %s", path, strerror(errno));
	close(fd);
	step("installed r5host.accelerant, dev/graphics/r5host and "
		"dev/audio/multi/r5host/1");
}


static void
install_input(void)
{
	char base[1100], devices[1100], saved[1100], from[2200], to[2200];
	int i;
	snprintf(base, sizeof(base), "%s/beos/system/add-ons/input_server", gRoot);
	snprintf(devices, sizeof(devices), "%s/devices", base);
	snprintf(saved, sizeof(saved), "%s/devices.r5", base);
	make_dirs(devices);
	make_dirs(saved);
	for (i = 0; kR5Devices[i] != NULL; i++) {
		snprintf(from, sizeof(from), "%s/%s", devices, kR5Devices[i]);
		snprintf(to, sizeof(to), "%s/%s", saved, kR5Devices[i]);
		if (exists(from) && rename(from, to) != 0)
			fail("cannot move %s: %s", from, strerror(errno));
	}
	snprintf(from, sizeof(from), "%s/r5host_input", gBuild);
	snprintf(to, sizeof(to), "%s/r5host_input", devices);
	if (!exists(from)) {
		step("R5 input devices moved to devices.r5; WARNING: no %s, so "
			"R5 gets no keyboard or mouse", from);
		return;
	}
	copy_file(from, to);
	step("R5 input devices moved to devices.r5; installed r5host_input");
}


static void
usage(void)
{
	printf("usage: r5setup [--force] [--root DIR] [--build DIR] [SOURCE]\n"
		"Builds the R5 world in DIR (default /boot/r5, or $R5_ROOT) from your "
		"own BeOS 5.\n"
		"SOURCE: a BeOS 5 CD image (.cue, .bin, .iso), a raw BFS image or "
		"disk device,\n"
		"        or a mounted BeOS 5 volume. Without SOURCE only the steps "
		"after the copy run.\n"
		"--force: remove and copy the R5 files again.\n"
		"--build: where %sr5host.accelerant and r5host_input are "
		"(default: next to r5setup).\n", R5RUN_WORLD ? "" : "libr5shim.so, ");
}


int
main(int argc, char** argv)
{
	const char* source = NULL;
	char volume[1100], path[1100];
	int force = 0, i;

	if (getenv("R5_ROOT") != NULL && getenv("R5_ROOT")[0] != '\0')
		snprintf(gRoot, sizeof(gRoot), "%s", getenv("R5_ROOT"));
	{
		/* Our own directory, also when started through a symlink in PATH. */
		char self[1024];
		const char* slash;
		snprintf(self, sizeof(self), "%s", argv[0]);
#ifdef __HAIKU__
		find_path(B_APP_IMAGE_SYMBOL, B_FIND_PATH_IMAGE_PATH, NULL, self,
			sizeof(self));
#endif
		slash = strrchr(self, '/');
		if (slash != NULL)
			snprintf(gBuild, sizeof(gBuild), "%.*s", (int)(slash - self), self);
		else
			snprintf(gBuild, sizeof(gBuild), "build");
	}
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--force") == 0)
			force = 1;
		else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc)
			snprintf(gRoot, sizeof(gRoot), "%s", argv[++i]);
		else if (strcmp(argv[i], "--build") == 0 && i + 1 < argc)
			snprintf(gBuild, sizeof(gBuild), "%s", argv[++i]);
		else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
			usage();
			return 0;
		} else if (argv[i][0] == '-' || source != NULL) {
			usage();
			return 1;
		} else
			source = argv[i];
	}
	if (gRoot[0] != '/')
		fail("--root must be an absolute path");
	while (strlen(gRoot) > 1 && gRoot[strlen(gRoot) - 1] == '/')
		gRoot[strlen(gRoot) - 1] = '\0';
	snprintf(path, sizeof(path), "%s/%s", gBuild,
		R5RUN_WORLD ? "r5host.accelerant" : "libr5shim.so");
	if (!exists(path))
		fail("%s not found; run build.sh first, or give --build DIR", path);

	make_dirs(gRoot);
	if (source != NULL && already_copied() && !force) {
		step("%s already holds R5; not copying again (use --force to redo)",
			gRoot);
	} else if (source != NULL) {
		atexit(cleanup);
		open_source(source, volume, sizeof(volume));
		copy_tree(volume, force);
		cleanup();
	} else {
		if (!already_copied())
			fail("%s holds no R5 yet; give your BeOS 5 CD image or volume",
				gRoot);
		if (force)
			fail("--force needs a SOURCE to copy from");
	}

	patch_app_server();
	if (R5RUN_WORLD) {
		rewrite_links(gRoot);
		step("%ld links to R5 paths now name their files in %s", gLinks,
			gRoot);
		warn_other_trees();
	}
	if (!R5RUN_WORLD) {
		step("retagging R5 ELF files");
		retag_tree(gRoot);
		printf("  %ld files retagged\n", gRetagged);
		build_lib_overlay();
	}
	install_graphics();
	install_input();
	snprintf(path, sizeof(path), "%s/home/config/fonts", gRoot);
	make_dirs(path);
	printf("done: R5 is in %s; start \"BeOS R5\" from the Deskbar\n"
		"(Applications), or run run-r5.sh\n", gRoot);
	return 0;
}
