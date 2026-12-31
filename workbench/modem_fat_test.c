/*
 * drivers/board/modem_fat.h, the reader of the phone's modem partition, on a FAT16 image made here: a file with a short name,
 * one with a long name in pieces (its clusters not neighbours), one in a directory below, absent ones, and damaged images.
 */
#define _DEFAULT_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR  4096u
#define SECTORS 200u
static uint8_t image[SECTOR * SECTORS], good[sizeof(image)];
static uint64_t image_size = sizeof(image);
static long live;
static unsigned bad;

static int
image_read(uint64_t offset, void *to, uint64_t length)
{
	if (offset > image_size || length > image_size - offset) {
		return 22;
	}
	memcpy(to, image + offset, length);
	return 0;
}

static uint8_t *
memory(size_t size)
{
	live++;
	return malloc(size);
}

#define FAT_READ(o, b, n)       image_read(o, b, n)
#define FAT_ALLOC(n)            memory(n)
#define FAT_FREE(p, n)          do { live--; (void)(n); free(p); } while (0)
#include <board/modem_fat.h>

static void
put(uint8_t *p, uint32_t v, unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

static uint8_t *
cluster_at(uint32_t c)
{
	return image + (3 + 4) * SECTOR + (c - 2) * SECTOR;   /* boot, two FATs, 512 root entries, then cluster 2 (a sector each) */
}

static void
fat_set(uint32_t c, uint16_t next)
{
	put(image + SECTOR + 2 * c, next, 2);
	put(image + 2 * SECTOR + 2 * c, next, 2);
}

static uint8_t *
entry(uint8_t *e, const char *lfn, const char *name11, uint8_t attributes, uint16_t cluster, uint32_t size)
{
	static const uint8_t places[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
	unsigned length = lfn != NULL ? (unsigned)strlen(lfn) : 0, parts = (length + 12) / 13;

	for (unsigned part = parts; part > 0; part--, e += 32) {
		e[0] = (uint8_t)(part | (part == parts ? 0x40 : 0));
		e[11] = 0x0f;
		for (unsigned i = 0; i < 13; i++) {
			unsigned at = (part - 1) * 13 + i;

			put(e + places[i], at < length ? (uint8_t)lfn[at] : at == length ? 0 : 0xffff, 2);
		}
	}
	memcpy(e, name11, 11);
	e[11] = attributes;
	put(e + 26, cluster, 2);
	put(e + 28, size, 4);
	return e + 32;
}

static void
check(const char *what, bool ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAILED", what);
	bad += !ok;
}

static bool
same(struct modem_fat *f, const char *path, const uint8_t *want, uint64_t size)
{
	uint64_t got = 0;
	uint8_t *data = fat_file(f, path, &got);
	bool ok = data != NULL && got == size && memcmp(data, want, size) == 0;

	if (data != NULL) {
		FAT_FREE(data, got);
	}
	return ok;
}

int
main(int argc, char **argv __attribute__((unused)))
{
	static const uint16_t pieces[] = { 10, 11, 20, 15, 16 };
	static uint8_t big[5 * SECTOR - 100], small[700], deep[SECTOR];
	struct modem_fat f = { 0 };
	uint8_t *e;
	uint64_t size;
	unsigned still = 0;

	if (argc < 2) {
		printf("all\n");        /* (run.sh asks for the scenarios' names) */
		return 0;
	}
	for (unsigned i = 0; i < sizeof(big); i++) {
		big[i] = (uint8_t)(i * 7 + i / 251);
	}
	memset(small, 0x5a, sizeof(small));
	memset(deep, 0xc3, sizeof(deep));
	put(image + 11, SECTOR, 2);
	image[13] = 1;
	put(image + 14, 1, 2);
	image[16] = 2;
	put(image + 17, 512, 2);
	put(image + 19, SECTORS, 2);
	put(image + 22, 1, 2);
	memcpy(image + 54, "FAT16   ", 8);
	entry(image + 3 * SECTOR, NULL, "IMAGE      ", 0x10, 2, 0);
	fat_set(2, 0xffff);
	e = entry(cluster_at(2), NULL, "MODEM   MDT", 0, 3, sizeof(small));
	e[0] = 0xe5;            /* (a deleted entry between) */
	e = entry(e + 32, "modem_firmware.b01", "MODEM_~1B01", 0, pieces[0], sizeof(big));
	entry(e, "modem_pr", "MODEM_PR   ", 0x10, 4, 0);
	fat_set(3, 0xffff);
	memcpy(cluster_at(3), small, sizeof(small));
	fat_set(4, 0xffff);
	entry(cluster_at(4), NULL, "DEEP    MBN", 0, 5, sizeof(deep));
	fat_set(5, 0xffff);
	memcpy(cluster_at(5), deep, sizeof(deep));
	for (unsigned i = 0; i < 5; i++) {
		fat_set(pieces[i], i < 4 ? pieces[i + 1] : 0xffff);
		memcpy(cluster_at(pieces[i]), big + i * SECTOR, i < 4 ? SECTOR : SECTOR - 100);
	}
	memcpy(good, image, sizeof(image));

	check("a short name, whatever its case", same(&f, "image/modem.mdt", small, sizeof(small)));
	check("a long name, its clusters apart", same(&f, "image/modem_firmware.b01", big, sizeof(big)));
	check("a file in a directory below", same(&f, "image/modem_pr/deep.mbn", deep, sizeof(deep)));
	check("an absent file", fat_file(&f, "image/modem.b99", &size) == NULL);
	check("a directory is no file", fat_file(&f, "image/modem_pr", &size) == NULL);
	check("a file is no directory", fat_file(&f, "image/modem.mdt/x", &size) == NULL);
	check("nothing kept but the FAT", live == 1);
	fat_set(20, 10);
	free(f.fat);
	live--;
	f = (struct modem_fat){ 0 };
	check("a chain that goes round in circles ends", !same(&f, "image/modem_firmware.b01", big, sizeof(big)));
	free(f.fat);
	live--;
	srand(1);
	for (unsigned round = 0; round < 4000; round++) {
		struct modem_fat g = { 0 };
		uint8_t *data;

		memcpy(image, good, sizeof(image));
		for (unsigned i = 0; i < 1 + round % 40; i++) {
			image[(round & 1) ? (unsigned)rand() % 64 : (unsigned)rand() % (12 * SECTOR)] = (uint8_t)rand();
		}
		image_size = round % 7 == 0 ? (unsigned)rand() % sizeof(image) : sizeof(image);
		data = fat_file(&g, "image/modem_firmware.b01", &size);
		if (data != NULL) {
			still++;
			FAT_FREE(data, size);
		}
		if (g.fat != NULL) {
			FAT_FREE(g.fat, 0);
		}
	}
	check("4000 damaged images: no crash, nothing kept", live == 0);
	printf("(%u of them still gave the file)\n", still);
	return bad != 0;
}
