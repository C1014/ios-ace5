/*
 * A linear picture of 32-bit pixels as the GPU reaches it, and the rectangle of it that is meant (hakios_gpu_scale(), board/adreno.c).
 * Seen from the C drivers and from drivers/iokit (BoardGPU.cpp has the same words: its side does not see this directory).
 */
#ifndef _HAKIOS_GPU_PICTURE_H
#define _HAKIOS_GPU_PICTURE_H

#include <stdint.h>

struct hakios_gpu_picture {
	uint64_t address;               /* of its first pixel, in the GPU's address space */
	uint32_t pitch;                 /* bytes from a row to the next */
	uint32_t width, height;         /* of the whole picture, in pixels */
	uint32_t x, y, w, h;            /* the rectangle */
	uint32_t ten;                   /* ten bits a colour (two of alpha above them), not eight; 32 a pixel, blue lowest, in both */
};

#endif
