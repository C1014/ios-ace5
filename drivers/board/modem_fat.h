/*
 * modem_fat.h: the modem's firmware read from the phone's own modem partition (2026-12-29, OnePlus Ace 5), so that no copy
 * of it has to be in the small image or in iOS's system volume. The partition is a FAT16 file system (Android's
 * /vendor/firmware_mnt): 4096-byte sectors, long names, the files in /image. Only read, never written.
 *
 * FAT_READ(offset, buffer, length) -> 0 on success, FAT_ALLOC(size), FAT_FREE(pointer, size) are the including file's
 * (the kernel's in sm8850_dsp.c, a file's in the test on the PC, tools/tests/modem_fat_test.c).
 */
#ifndef HAKIOS_MODEM_FAT_H
#define HAKIOS_MODEM_FAT_H

struct modem_fat {
	uint8_t *fat;                   /* the first FAT, whole */
	uint32_t fat_size, cluster, clusters;
	uint64_t root, data, bytes;     /* where the root directory and cluster 2 begin; the file system's size */
	uint32_t root_size;
	int state;                      /* 0 not looked at, 1 good, -1 not such a file system */
};

#define FAT_FILE_MAX    (192u << 20)
#define FAT_DIR_MAX     (1u << 20)

static uint16_t
fat_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
fat_u32(const uint8_t *p)
{
	return (uint32_t)fat_u16(p) | (uint32_t)fat_u16(p + 2) << 16;
}

static bool
fat_open(struct modem_fat *f)
{
	uint8_t *sector;
	uint32_t bps, spc, reserved, fats, entries, total, fat_sectors;

	if (f->state != 0) {
		return f->state > 0;
	}
	sector = FAT_ALLOC(4096);
	if (sector == NULL) {
		return false;
	}
	if (FAT_READ(0, sector, 4096) != 0) {
		FAT_FREE(sector, 4096);
		return false;           /* (the storage is not up yet: asked again) */
	}
	f->state = -1;
	bps = fat_u16(sector + 11);
	spc = sector[13];
	reserved = fat_u16(sector + 14);
	fats = sector[16];
	entries = fat_u16(sector + 17);
	total = fat_u16(sector + 19) != 0 ? fat_u16(sector + 19) : fat_u32(sector + 32);
	fat_sectors = fat_u16(sector + 22);
	if (memcmp(sector + 54, "FAT16", 5) == 0 && (bps == 512 || bps == 1024 || bps == 2048 || bps == 4096) && spc != 0 &&
	    (spc & (spc - 1)) == 0 && reserved != 0 && fats != 0 && fats <= 2 && entries != 0 && fat_sectors != 0 &&
	    fat_sectors * bps <= 128u << 10) {
		uint64_t root = (uint64_t)(reserved + fats * fat_sectors) * bps, data = root + (uint64_t)entries * 32;

		data = (data + bps - 1) / bps * bps;
		f->bytes = (uint64_t)total * bps;
		if (data < f->bytes && f->bytes <= 1ull << 31) {
			f->cluster = spc * bps;
			f->clusters = (uint32_t)((f->bytes - data) / f->cluster);
			f->fat_size = fat_sectors * bps;
			f->root = root;
			f->root_size = entries * 32;
			f->data = data;
			f->fat = FAT_ALLOC(f->fat_size);
			if (f->fat != NULL && FAT_READ((uint64_t)reserved * bps, f->fat, f->fat_size) == 0) {
				f->state = 1;
			} else if (f->fat != NULL) {
				FAT_FREE(f->fat, f->fat_size);
				f->fat = NULL;
			}
		}
	}
	FAT_FREE(sector, 4096);
	return f->state > 0;
}

/* `size` bytes of the chain from `cluster`, neighbours read in one go; false when the chain is shorter or strange. */
static bool
fat_read_chain(const struct modem_fat *f, uint32_t cluster, uint8_t *to, uint32_t size)
{
	uint32_t steps = 0;

	while (size > 0) {
		uint32_t first = cluster, run = 0, length;

		do {
			if (cluster < 2 || cluster - 2 >= f->clusters || 2 * cluster + 2 > f->fat_size || steps++ > f->clusters) {
				return false;
			}
			run++;
			cluster = fat_u16(f->fat + 2 * cluster);
		} while (run * f->cluster < size && run * f->cluster < 1u << 20 && cluster == first + run);
		length = run * f->cluster < size ? run * f->cluster : size;
		if (FAT_READ(f->data + (uint64_t)(first - 2) * f->cluster, to, length) != 0) {
			return false;
		}
		to += length;
		size -= length;
	}
	return true;
}

static uint32_t
fat_chain_size(const struct modem_fat *f, uint32_t cluster)
{
	uint32_t n = 0;

	while (cluster >= 2 && cluster - 2 < f->clusters && 2 * cluster + 2 <= f->fat_size && n < FAT_DIR_MAX / f->cluster) {
		n++;
		cluster = fat_u16(f->fat + 2 * cluster);
	}
	return n * f->cluster;
}

static char
fat_lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

static bool
fat_same(const char *a, const char *b, unsigned length)
{
	for (unsigned i = 0; i < length; i++) {
		if (a[i] == 0 || fat_lower(a[i]) != fat_lower(b[i])) {
			return false;
		}
	}
	return a[length] == 0;
}

/* The entry called name[0..length) in a directory's bytes. */
static bool
fat_find(const uint8_t *dir, uint32_t size, const char *name, unsigned length, uint8_t *attributes, uint32_t *cluster, uint32_t *bytes)
{
	char lfn[261];
	bool have = false;

	for (uint32_t at = 0; at + 32 <= size && dir[at] != 0; at += 32) {
		const uint8_t *e = dir + at;

		if (e[0] == 0xe5) {
			have = false;
			continue;
		}
		if (e[11] == 0x0f) {
			static const uint8_t places[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
			unsigned n = e[0] & 0x1f;

			if (n == 0 || n > 20) {
				have = false;
				continue;
			}
			if (e[0] & 0x40) {
				memset(lfn, 0, sizeof(lfn));
				have = true;
			}
			for (unsigned i = 0; i < 13; i++) {
				uint16_t c = fat_u16(e + places[i]);

				lfn[(n - 1) * 13 + i] = c == 0 || c == 0xffff ? 0 : c < 0x80 ? (char)c : '?';
			}
			continue;
		}
		if ((e[11] & 0x08) == 0) {
			char shortname[13];
			unsigned n = 0;

			for (unsigned i = 0; i < 8 && e[i] != ' '; i++) {
				shortname[n++] = (char)e[i];
			}
			for (unsigned i = 8; i < 11 && e[i] != ' '; i++) {
				if (i == 8) {
					shortname[n++] = '.';
				}
				shortname[n++] = (char)e[i];
			}
			shortname[n] = 0;
			if ((have && fat_same(lfn, name, length)) || fat_same(shortname, name, length)) {
				*attributes = e[11];
				*cluster = fat_u16(e + 26);
				*bytes = fat_u32(e + 28);
				return true;
			}
		}
		have = false;
	}
	return false;
}

/* The file at `path` ("image/modem.mdt"), read whole into memory of FAT_ALLOC's; NULL without it. */
static uint8_t *
fat_file(struct modem_fat *f, const char *path, uint64_t *size)
{
	uint8_t *dir, *data = NULL, attributes = 0;
	uint32_t dir_size, cluster = 0, bytes = 0;

	if (!fat_open(f)) {
		return NULL;
	}
	dir_size = f->root_size;
	dir = FAT_ALLOC(dir_size);
	if (dir == NULL || FAT_READ(f->root, dir, dir_size) != 0) {
		goto out;
	}
	for (;;) {
		unsigned length = 0;
		bool found;

		while (path[length] != 0 && path[length] != '/') {
			length++;
		}
		found = length != 0 && fat_find(dir, dir_size, path, length, &attributes, &cluster, &bytes);
		FAT_FREE(dir, dir_size);
		dir = NULL;
		if (!found) {
			return NULL;
		}
		path += length;
		if (*path == 0) {
			break;
		}
		path++;
		if ((attributes & 0x10) == 0 || (dir_size = fat_chain_size(f, cluster)) == 0) {
			return NULL;
		}
		dir = FAT_ALLOC(dir_size);
		if (dir == NULL || !fat_read_chain(f, cluster, dir, dir_size)) {
			goto out;
		}
	}
	if ((attributes & 0x10) != 0 || bytes == 0 || bytes > FAT_FILE_MAX || (data = FAT_ALLOC(bytes)) == NULL) {
		return NULL;
	}
	if (!fat_read_chain(f, cluster, data, bytes)) {
		FAT_FREE(data, bytes);
		return NULL;
	}
	*size = bytes;
	return data;
out:
	if (dir != NULL) {
		FAT_FREE(dir, dir_size);
	}
	return NULL;
}

#endif
