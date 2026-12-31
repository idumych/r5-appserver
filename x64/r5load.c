/*
 * Copyright 2026, Ian Dumych.
 * SPDX-License-Identifier: MIT
 *
 * r5run's loader for R5 images: the executable, its libraries (R5's own
 * libroot.so and the rest, gcc 2.9 PIC ELF32) and add-ons, as R5's kernel
 * loaded them (R5 had no separate runtime loader). Each image is one Renku
 * area below 4 GB at an exact address; relocations are done at load time
 * (no lazy binding); symbols are found in the image itself first (R5's
 * images are DT_SYMBOLIC), then in load order. R5 libroot runs the init
 * routines itself (_call_init_routines_ / load_add_on walk the image list
 * through _get_next_image_info), so the loader only lists them.
 */
#include "r5run.h"
#include "r5run_private.h"

#include <OS.h>

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define APP_BASE	0x80000000u
#define LIB_BASE	0xec000000u
#define ADDON_BASE	0xa0000000u

#define R5_B_APP_IMAGE		1
#define R5_B_LIBRARY_IMAGE	2
#define R5_B_ADD_ON_IMAGE	3

#define R5_SYMBOL_DATA	1
#define R5_SYMBOL_TEXT	2
#define R5_SYMBOL_ANY	5

#define MAX_IMAGES	256
#define MAX_NEEDED	32

typedef struct image {
	int32_t		id;
	int32_t		type;
	int32_t		sequence;
	int32_t		init_order;
	int			refs;
	char		path[1024];
	const char*	leaf;
	area_id		area;
	uint32_t	base;		/* load bias: vaddr 0 is here */
	uint32_t	start, size;	/* the area */
	uint32_t	text, text_size, data, data_size;
	int32_t		device;
	int64_t		node;
	/* dynamic */
	Elf32_Sym*	symbols;
	const char*	strings;
	uint32_t*	hash;
	uint32_t	symbol_count;
	Elf32_Rel*	rel;
	uint32_t	rel_size;
	Elf32_Rel*	jmprel;
	uint32_t	jmprel_size;
	uint32_t	init, fini;
	uint32_t	pltgot;
	int			needed_count;
	struct image* needed[MAX_NEEDED];
	uint32_t	needed_names[MAX_NEEDED];
	int			relocated;
} image;

static image* sImages[MAX_IMAGES];	/* in load order */
static int sImageCount;
static int32_t sNextId = 1;
static int32_t sNextSequence = 1;
static int32_t sNextInitOrder = 1;
static char sAppDir[1024];
static int32 sLoaderLock;


static void
lock_loader(void)
{
	while (atomic_test_and_set(&sLoaderLock, 1, 0) != 0)
		snooze(10);
}


static void
unlock_loader(void)
{
	atomic_set(&sLoaderLock, 0);
}


static image*
find_image(int32_t id)
{
	for (int i = 0; i < sImageCount; i++) {
		if (sImages[i]->id == id)
			return sImages[i];
	}
	return NULL;
}


static image*
find_image_by_leaf(const char* leaf)
{
	for (int i = 0; i < sImageCount; i++) {
		if (strcmp(sImages[i]->leaf, leaf) == 0)
			return sImages[i];
	}
	return NULL;
}


/*!	Maps the file at path into a new low area; reads its dynamic section. */
static image*
map_image(const char* path, int32_t type, uint32_t baseHint, status_t* error)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		*error = errno;
		return NULL;
	}
	Elf32_Ehdr header;
	Elf32_Phdr phdrs[16];
	if (pread(fd, &header, sizeof(header), 0) != sizeof(header)
		|| memcmp(header.e_ident, ELFMAG, SELFMAG) != 0
		|| header.e_ident[EI_CLASS] != ELFCLASS32
		|| header.e_machine != EM_386 || header.e_phnum > 16
		|| header.e_phentsize != sizeof(Elf32_Phdr)
		|| pread(fd, phdrs, header.e_phnum * sizeof(Elf32_Phdr),
			header.e_phoff) != (ssize_t)(header.e_phnum * sizeof(Elf32_Phdr))) {
		close(fd);
		*error = B_NOT_AN_EXECUTABLE;
		return NULL;
	}
	uint32_t low = 0xffffffff, high = 0;
	for (int i = 0; i < header.e_phnum; i++) {
		if (phdrs[i].p_type != PT_LOAD)
			continue;
		if (phdrs[i].p_vaddr < low)
			low = phdrs[i].p_vaddr;
		if (phdrs[i].p_vaddr + phdrs[i].p_memsz > high)
			high = phdrs[i].p_vaddr + phdrs[i].p_memsz;
	}
	low &= ~(uint32_t)(B_PAGE_SIZE - 1);
	high = (high + B_PAGE_SIZE - 1) & ~(uint32_t)(B_PAGE_SIZE - 1);
	if (high <= low) {
		close(fd);
		*error = B_NOT_AN_EXECUTABLE;
		return NULL;
	}

	image* img = calloc(1, sizeof(image));
	strlcpy(img->path, path, sizeof(img->path));
	const char* slash = strrchr(img->path, '/');
	img->leaf = slash ? slash + 1 : img->path;
	img->type = type;

	char areaName[B_OS_NAME_LENGTH];
	snprintf(areaName, sizeof(areaName), "%.24s_seg", img->leaf);
	uint32_t start;
	/* An ET_EXEC image goes where it says; a DYN one anywhere. */
	uint32_t hint = header.e_type == ET_EXEC ? low : baseHint;
	img->area = r5_create_low_area(areaName, hint, high - low,
		B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA, &start);
	if (img->area < 0 || (header.e_type == ET_EXEC && start != low)) {
		*error = img->area < 0 ? img->area : B_NO_MEMORY;
		close(fd);
		free(img);
		return NULL;
	}
	img->start = start;
	img->size = high - low;
	img->base = start - low;

	Elf32_Dyn* dynamic = NULL;

	for (int i = 0; i < header.e_phnum; i++) {
		Elf32_Phdr* ph = &phdrs[i];
		if (ph->p_type == PT_DYNAMIC)
			dynamic = (Elf32_Dyn*)r5_ptr(img->base + ph->p_vaddr);
		if (ph->p_type != PT_LOAD)
			continue;
		void* to = r5_ptr(img->base + ph->p_vaddr);
		if (ph->p_filesz > 0 && pread(fd, to, ph->p_filesz, ph->p_offset)
				!= (ssize_t)ph->p_filesz) {
			*error = B_IO_ERROR;
			close(fd);
			delete_area(img->area);
			free(img);
			return NULL;
		}
		/* the area is zeroed: .bss needs nothing */
		if (ph->p_flags & 1 /* PF_X */) {
			img->text = img->base + ph->p_vaddr;
			img->text_size = ph->p_memsz;
		} else {
			img->data = img->base + ph->p_vaddr;
			img->data_size = ph->p_memsz;
		}

	}
	struct stat st;
	if (fstat(fd, &st) == 0) {
		img->device = (int32_t)st.st_dev;
		img->node = st.st_ino;
	}
	close(fd);

	for (Elf32_Dyn* d = dynamic; d != NULL && d->d_tag != DT_NULL; d++) {
		uint32_t value = d->d_un.d_val;
		switch (d->d_tag) {
			case DT_SYMTAB:
				img->symbols = (Elf32_Sym*)r5_ptr(img->base + value);
				break;
			case DT_STRTAB:
				img->strings = (const char*)r5_ptr(img->base + value);
				break;
			case DT_HASH:
				img->hash = (uint32_t*)r5_ptr(img->base + value);
				break;
			case DT_REL:
				img->rel = (Elf32_Rel*)r5_ptr(img->base + value);
				break;
			case DT_RELSZ:
				img->rel_size = value;
				break;
			case DT_JMPREL:
				img->jmprel = (Elf32_Rel*)r5_ptr(img->base + value);
				break;
			case DT_PLTRELSZ:
				img->jmprel_size = value;
				break;
			case DT_PLTGOT:
				img->pltgot = value;
				break;
			case DT_INIT:
				img->init = img->base + value;
				break;
			case DT_FINI:
				img->fini = img->base + value;
				break;
			case DT_NEEDED:
				if (img->needed_count < MAX_NEEDED)
					img->needed_names[img->needed_count++] = value;
				break;
		}
	}
	if (img->hash != NULL)
		img->symbol_count = img->hash[1];
	img->id = sNextId++;
	img->refs = 1;
	sImages[sImageCount++] = img;
	return img;
}


static int
file_exists(const char* path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}


/*!	R5's library search: the app's lib/ (%A/lib), ~/config/lib,
	/boot/beos/system/lib, under r5run_root(). LIBRARY_PATH isn't read:
	it holds R5 paths that mean the same three. */
static int
find_library(const char* name, char* path, size_t size)
{
	if (strchr(name, '/') != NULL) {
		strlcpy(path, name, size);
		return file_exists(path);
	}
	const char* root = r5run_root();
	snprintf(path, size, "%s/lib/%s", sAppDir, name);
	if (file_exists(path))
		return 1;
	snprintf(path, size, "%s/home/config/lib/%s", root, name);
	if (file_exists(path))
		return 1;
	snprintf(path, size, "%s/beos/system/lib/%s", root, name);
	return file_exists(path);
}


/*!	Loads the libraries img needs, recursively, and gives every newly
	loaded image its init_order (dependencies first) and sequence. */
static status_t
load_needed(image* img, int32_t sequence)
{
	for (int i = 0; i < img->needed_count; i++) {
		const char* name = img->strings + img->needed_names[i];
		const char* leaf = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
		image* lib = find_image_by_leaf(leaf);
		if (lib != NULL) {
			lib->refs++;
		} else {
			char path[1024];
			if (!find_library(name, path, sizeof(path))) {
				fprintf(stderr, "r5run: %s needs %s, not found\n", img->leaf,
					name);
				return B_MISSING_LIBRARY;
			}
			status_t error;
			lib = map_image(path, R5_B_LIBRARY_IMAGE, LIB_BASE, &error);
			if (lib == NULL) {
				fprintf(stderr, "r5run: can't load %s: %s\n", path,
					strerror(error));
				return error;
			}
			lib->sequence = sequence;
			status_t status = load_needed(lib, sequence);
			if (status != B_OK)
				return status;
		}
		img->needed[i] = lib;
	}
	img->sequence = sequence;
	img->init_order = sNextInitOrder++;
	return B_OK;
}


static uint32_t
elf_hash(const char* name)
{
	uint32_t h = 0;
	for (const unsigned char* p = (const unsigned char*)name; *p; p++) {
		h = (h << 4) + *p;
		uint32_t g = h & 0xf0000000;
		if (g)
			h ^= g >> 24;
		h &= ~g;
	}
	return h;
}


/*!	A defined symbol of img called name, or NULL. */
static Elf32_Sym*
lookup_in(image* img, const char* name, uint32_t hash)
{
	if (img->hash == NULL || img->symbols == NULL)
		return NULL;
	uint32_t buckets = img->hash[0];
	uint32_t* bucket = img->hash + 2;
	uint32_t* chain = bucket + buckets;
	for (uint32_t i = bucket[hash % buckets]; i != STN_UNDEF; i = chain[i]) {
		Elf32_Sym* sym = &img->symbols[i];
		if (sym->st_shndx == SHN_UNDEF
			|| ELF32_ST_BIND(sym->st_info) == STB_LOCAL)
			continue;
		if (strcmp(img->strings + sym->st_name, name) == 0)
			return sym;
	}
	return NULL;
}


/*!	R5's order: the image itself (DT_SYMBOLIC), then every image in load
	order (the app, its libraries, add-ons), skipping self for COPY. */
/* r5_override_symbol: names bound to generated stubs */
#define MAX_OVERRIDES 128
#define OVERRIDE_STUB 32
static struct {
	const char*	name;
	uint32_t	number;
	uint32_t	stub;
} sOverrides[MAX_OVERRIDES];
static int sOverrideCount;
static uint32_t sOverridePage;


void
r5_override_symbol(const char* name, uint32_t number)
{
	for (int i = 0; i < sOverrideCount; i++) {
		if (strcmp(sOverrides[i].name, name) == 0) {
			sOverrides[i].number = number;
			return;
		}
	}
	if (sOverrideCount == MAX_OVERRIDES)
		return;
	sOverrides[sOverrideCount].name = strdup(name);
	sOverrides[sOverrideCount].number = number;
	sOverrides[sOverrideCount].stub = 0;
	sOverrideCount++;
}


static uint32_t resolve(image* img, const char* name, int skipSelf,
	int* found, image** where);


/*!	The stub of override i, made on first use (libroot's _errnop must be
	loaded by then: relocation runs after all images of a load are in). */
static uint32_t
override_stub(int i)
{
	if (sOverrides[i].stub != 0)
		return sOverrides[i].stub;
	if (sOverridePage == 0
		&& r5_create_low_area("r5run overrides", 0x10000,
			MAX_OVERRIDES * OVERRIDE_STUB,
			B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA, &sOverridePage) < 0)
		return 0;
	int found;
	uint32_t errnop = resolve(sImages[0], "_errnop", 1, &found, NULL);
	uint32_t at = sOverridePage + i * OVERRIDE_STUB;
	uint8_t* code = (uint8_t*)r5_ptr(at);
	uint8_t stub[] = {
		0xb8, 0, 0, 0, 0,	/* mov $number,%eax */
		0xcd, 0x25,			/* int $0x25 */
		0x85, 0xd2,			/* test %edx,%edx */
		0x75, 0x01,			/* jnz 1f */
		0xc3,				/* ret */
		0x50,				/* 1: push %eax */
		0x52,				/* push %edx */
		0xe8, 0, 0, 0, 0,	/* call _errnop */
		0x5a,				/* pop %edx */
		0x89, 0x10,			/* mov %edx,(%eax) */
		0x58,				/* pop %eax */
		0xc3				/* ret */
	};
	memcpy(stub + 1, &sOverrides[i].number, 4);
	uint32_t relative = errnop - (at + 19);
	memcpy(stub + 15, &relative, 4);
	if (!found)	/* no errno to set: drop the errno path */
		stub[9] = 0xeb, stub[10] = 0x00;	/* jmp to the ret */
	memcpy(code, stub, sizeof(stub));
	sOverrides[i].stub = at;
	return at;
}


/*!	Whether the executable has an R_386_COPY relocation for name: then
	every reference anywhere (libroot's own GOT for environ, libbe's for
	be_app...) must use the executable's copy, not the library's
	original, whatever DT_SYMBOLIC says. */
static int
copied_by_app(const char* name, uint32_t* address)
{
	image* app = sImageCount > 0 ? sImages[0] : NULL;
	if (app == NULL || app->type != R5_B_APP_IMAGE || app->rel == NULL)
		return 0;
	for (uint32_t n = 0; n < app->rel_size / sizeof(Elf32_Rel); n++) {
		Elf32_Rel* rel = &app->rel[n];
		if (ELF32_R_TYPE(rel->r_info) != R_386_COPY)
			continue;
		Elf32_Sym* sym = &app->symbols[ELF32_R_SYM(rel->r_info)];
		if (strcmp(app->strings + sym->st_name, name) == 0) {
			*address = app->base + sym->st_value;
			return 1;
		}
	}
	return 0;
}


static uint32_t
resolve(image* img, const char* name, int skipSelf, int* found,
	image** where)
{
	uint32_t hash = elf_hash(name);
	Elf32_Sym* sym;
	uint32_t copy;
	static int logFree = -1;
	if (logFree < 0)
		logFree = getenv("R5RUN_LOGFREE") != NULL;
	if (logFree && strcmp(name, "free") == 0) {
		/* debug: free() through a stub that logs its argument and caller,
		   then jumps to libroot's free */
		static uint32_t freeStub;
		if (freeStub == 0) {
			uint32_t real = 0;
			for (int i = 0; i < sImageCount && real == 0; i++) {
				if (strcmp(sImages[i]->leaf, "libroot.so") == 0) {
					Elf32_Sym* sym = lookup_in(sImages[i], "free", hash);
					if (sym != NULL)
						real = sImages[i]->base + sym->st_value;
				}
			}
			uint32_t page;
			if (real != 0 && r5_create_low_area("r5run free log", 0x10000,
					B_PAGE_SIZE, B_READ_AREA | B_WRITE_AREA | B_EXECUTE_AREA,
					&page) >= 0) {
				uint8_t* code = (uint8_t*)r5_ptr(page);
				uint8_t stub[] = { 0xb8, 0xf1, 0xff, 0, 0, 0xcd, 0x25,
					0xe9, 0, 0, 0, 0 };
				uint32_t relative = real - (page + 12);
				memcpy(stub + 8, &relative, 4);
				memcpy(code, stub, sizeof(stub));
				freeStub = page;
			}
		}
		if (freeStub != 0) {
			*found = 1;
			if (where)
				*where = img;
			return freeStub;
		}
	}
	for (int i = 0; i < sOverrideCount; i++) {
		if (strcmp(sOverrides[i].name, name) == 0) {
			uint32_t stub = override_stub(i);
			if (stub != 0) {
				*found = 1;
				if (where)
					*where = img;
				return stub;
			}
		}
	}
	if (!skipSelf && copied_by_app(name, &copy)) {
		*found = 1;
		if (where)
			*where = sImages[0];
		return copy;
	}
	if (!skipSelf && (sym = lookup_in(img, name, hash)) != NULL) {
		*found = 1;
		if (where)
			*where = img;
		return img->base + sym->st_value;
	}
	for (int i = 0; i < sImageCount; i++) {
		image* other = sImages[i];
		if (other == img)
			continue;
		if ((sym = lookup_in(other, name, hash)) != NULL) {
			*found = 1;
			if (where)
				*where = other;
			return other->base + sym->st_value;
		}
	}
	uint32_t kernel = r5_kernel_symbol(name);
	*found = kernel != 0;
	if (where)
		*where = NULL;
	return kernel;
}


static int sMissingSymbols;


/*!	R5 libroot's memcpy and memset are `jmp memcpy_internal@plt`, and that
	PLT entry is `jmp *GOT(%ebx)`: it only works with libroot's own GOT in
	%ebx, which callers from other images don't have. R5's kernel must
	have bound these some other way; r5run rewrites the PLT entry of a
	symbol of its own (r5_kernel_symbol) into a direct jump. */
static void
patch_plt_entry(image* img, uint32_t gotSlot, uint32_t target)
{
	if (img->pltgot == 0)
		return;
	uint32_t displacement = gotSlot - (img->base + img->pltgot);
	uint8_t* text = (uint8_t*)r5_ptr(img->text);
	for (uint32_t i = 0; i + 16 <= img->text_size; i += 16) {
		uint8_t* entry = text + i;
		if (entry[0] != 0xff || entry[1] != 0xa3
			|| memcmp(entry + 2, &displacement, 4) != 0)
			continue;
		uint32_t from = img->text + i + 5;
		uint32_t relative = target - from;
		entry[0] = 0xe9;
		memcpy(entry + 1, &relative, 4);
		entry[5] = 0x90;
		return;
	}
	fprintf(stderr, "r5run: %s: no PLT entry for GOT slot %#x\n", img->leaf,
		gotSlot);
}


static void
relocate_table(image* img, Elf32_Rel* table, uint32_t bytes)
{
	for (uint32_t n = 0; n < bytes / sizeof(Elf32_Rel); n++) {
		Elf32_Rel* rel = &table[n];
		uint32_t type = ELF32_R_TYPE(rel->r_info);
		uint32_t symIndex = ELF32_R_SYM(rel->r_info);
		uint32_t where = img->base + rel->r_offset;
		uint32_t* p = (uint32_t*)r5_ptr(where);
		uint32_t value = 0;
		const char* name = NULL;
		if (symIndex != 0 && type != R_386_RELATIVE) {
			Elf32_Sym* sym = &img->symbols[symIndex];
			name = img->strings + sym->st_name;
			if (ELF32_ST_BIND(sym->st_info) == STB_LOCAL) {
				value = img->base + sym->st_value;
			} else {
				int found;
				image* source = img;
				value = resolve(img, name, type == R_386_COPY, &found,
					&source);
				if (found && source == NULL && type == R_386_JMP_SLOT)
					patch_plt_entry(img, where, value);
				if (!found) {
					if (ELF32_ST_BIND(sym->st_info) != STB_WEAK) {
						if (sMissingSymbols++ < 20 || r5_trace_calls)
							fprintf(stderr, "r5run: %s: undefined symbol %s\n",
								img->leaf, name);
					}
					value = 0;
				}
			}
		}
		switch (type) {
			case R_386_NONE:
				break;
			case R_386_32:
				*p += value;
				break;
			case R_386_PC32:
				*p += value - where;
				break;
			case R_386_GLOB_DAT:
			case R_386_JMP_SLOT:
				*p = value;
				break;
			case R_386_RELATIVE:
				*p += img->base;
				break;
			case R_386_COPY:
				if (value != 0) {
					Elf32_Sym* sym = &img->symbols[symIndex];
					memcpy(p, r5_ptr(value), sym->st_size);
				}
				break;
			default:
				fprintf(stderr, "r5run: %s: relocation type %u at %#x\n",
					img->leaf, type, where);
				break;
		}
	}
}


static void
relocate_new(void)
{
	for (int i = 0; i < sImageCount; i++) {
		image* img = sImages[i];
		if (img->relocated)
			continue;
		if (img->rel != NULL)
			relocate_table(img, img->rel, img->rel_size);
		if (img->jmprel != NULL)
			relocate_table(img, img->jmprel, img->jmprel_size);
		img->relocated = 1;
	}
}


int32_t
r5_load_program(const char* path, uint32_t* entry)
{
	strlcpy(sAppDir, path, sizeof(sAppDir));
	char* slash = strrchr(sAppDir, '/');
	if (slash != NULL)
		*slash = '\0';
	else
		strcpy(sAppDir, ".");

	Elf32_Ehdr header;
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return errno;
	ssize_t got = pread(fd, &header, sizeof(header), 0);
	close(fd);
	if (got != sizeof(header))
		return B_NOT_AN_EXECUTABLE;

	lock_loader();
	status_t error;
	int32_t sequence = sNextSequence++;
	image* app = map_image(path, R5_B_APP_IMAGE, APP_BASE, &error);
	if (app == NULL) {
		unlock_loader();
		return error;
	}
	app->sequence = sequence;
	status_t status = load_needed(app, sequence);
	if (status == B_OK)
		relocate_new();
	unlock_loader();
	if (status != B_OK)
		return status;
	*entry = app->base + header.e_entry;
	return app->id;
}


int32_t
r5_load_add_on(const char* renkuPath)
{
	lock_loader();
	status_t error;
	int32_t sequence = sNextSequence++;
	image* addOn = map_image(renkuPath, R5_B_ADD_ON_IMAGE, ADDON_BASE, &error);
	if (addOn == NULL) {
		unlock_loader();
		return error < 0 ? error : B_ERROR;
	}
	status_t status = load_needed(addOn, sequence);
	if (status == B_OK)
		relocate_new();
	unlock_loader();
	return status == B_OK ? addOn->id : status;
}


int
r5_unload_add_on(int32_t id)
{
	lock_loader();
	image* img = find_image(id);
	if (img == NULL || img->type != R5_B_ADD_ON_IMAGE) {
		unlock_loader();
		return B_BAD_IMAGE_ID;
	}
	/* shortcut: libraries an add-on pulled in stay loaded */
	if (--img->refs == 0) {
		delete_area(img->area);
		for (int i = 0; i < sImageCount; i++) {
			if (sImages[i] == img) {
				memmove(&sImages[i], &sImages[i + 1],
					(sImageCount - i - 1) * sizeof(image*));
				sImageCount--;
				break;
			}
		}
		free(img);
	}
	unlock_loader();
	return B_OK;
}


static int
symbol_matches_type(Elf32_Sym* sym, int32_t type)
{
	int kind = ELF32_ST_TYPE(sym->st_info);
	if (type == R5_SYMBOL_TEXT)
		return kind == STT_FUNC || kind == STT_NOTYPE;
	if (type == R5_SYMBOL_DATA)
		return kind == STT_OBJECT || kind == STT_NOTYPE;
	return 1;
}


int
r5_image_symbol(int32_t id, const char* name, int32_t type,
	uint32_t* address)
{
	lock_loader();
	image* img = find_image(id);
	if (img == NULL) {
		unlock_loader();
		return B_BAD_IMAGE_ID;
	}
	Elf32_Sym* sym = lookup_in(img, name, elf_hash(name));
	int ok = sym != NULL && symbol_matches_type(sym, type);
	if (ok)
		*address = img->base + sym->st_value;
	unlock_loader();
	return ok ? B_OK : B_ENTRY_NOT_FOUND;
}


int
r5_nth_image_symbol(int32_t id, int32_t n, char* name, int32_t* nameLength,
	int32_t* type, uint32_t* address)
{
	lock_loader();
	image* img = find_image(id);
	if (img == NULL) {
		unlock_loader();
		return B_BAD_IMAGE_ID;
	}
	int32_t index = 0;
	for (uint32_t i = 1; i < img->symbol_count; i++) {
		Elf32_Sym* sym = &img->symbols[i];
		if (sym->st_shndx == SHN_UNDEF)
			continue;
		int kind = ELF32_ST_TYPE(sym->st_info);
		if (kind != STT_FUNC && kind != STT_OBJECT && kind != STT_NOTYPE)
			continue;
		if (index++ != n)
			continue;
		const char* symName = img->strings + sym->st_name;
		if (name != NULL && nameLength != NULL && *nameLength > 0)
			strlcpy(name, symName, *nameLength);
		if (nameLength != NULL)
			*nameLength = strlen(symName) + 1;
		if (type != NULL)
			*type = kind == STT_OBJECT ? R5_SYMBOL_DATA : R5_SYMBOL_TEXT;
		if (address != NULL)
			*address = img->base + sym->st_value;
		unlock_loader();
		return B_OK;
	}
	unlock_loader();
	return B_BAD_INDEX;
}


static void
fill_info(image* img, r5_image_info* out)
{
	memset(out, 0, sizeof(*out));
	out->id = img->id;
	out->type = img->type;
	out->sequence = img->sequence;
	out->init_order = img->init_order;
	out->init_routine = img->init;
	out->term_routine = img->fini;
	out->device = img->device;
	out->node = img->node;
	/* R5's path: r5run_root() is R5's /boot */
	const char* root = r5run_root();
	size_t rootLength = strlen(root);
	if (strncmp(img->path, root, rootLength) == 0
		&& img->path[rootLength] == '/')
		snprintf(out->name, sizeof(out->name), "/boot%s",
			img->path + rootLength);
	else
		strlcpy(out->name, img->path, sizeof(out->name));
	out->text = img->text;
	out->text_size = img->text_size;
	out->data = img->data;
	out->data_size = img->data_size;
}


int
r5_get_image_info(int32_t id, int32_t* cookie, r5_image_info* out)
{
	lock_loader();
	image* img = NULL;
	if (id >= 0) {
		img = find_image(id);
	} else if (cookie != NULL) {
		/* the cookie is the last id returned: images in id order */
		for (int i = 0; i < sImageCount; i++) {
			if (sImages[i]->id > *cookie
				&& (img == NULL || sImages[i]->id < img->id))
				img = sImages[i];
		}
		if (img != NULL)
			*cookie = img->id;
	}
	if (img != NULL)
		fill_info(img, out);
	unlock_loader();
	if (img == NULL)
		return id >= 0 ? B_BAD_IMAGE_ID : B_BAD_VALUE;
	return B_OK;
}


/*!	"  in libbe.so+0x1234 (symbol+0x10)\n" for a crash report. No locking:
	called while crashing. */
int
r5_describe_address(uint32_t address, char* buffer, size_t size)
{
	for (int i = 0; i < sImageCount; i++) {
		image* img = sImages[i];
		if (address < img->start || address >= img->start + img->size)
			continue;
		const char* best = NULL;
		uint32_t bestValue = 0;
		for (uint32_t s = 1; s < img->symbol_count; s++) {
			Elf32_Sym* sym = &img->symbols[s];
			uint32_t value = img->base + sym->st_value;
			if (sym->st_shndx == SHN_UNDEF || value > address
				|| value < bestValue)
				continue;
			best = img->strings + sym->st_name;
			bestValue = value;
		}
		if (best != NULL)
			return snprintf(buffer, size, "  in %s+%#x (%s+%#x)\n", img->leaf,
				address - img->base, best, address - bestValue);
		return snprintf(buffer, size, "  in %s+%#x\n", img->leaf,
			address - img->base);
	}
	return snprintf(buffer, size, "  (not in an image)\n");
}
