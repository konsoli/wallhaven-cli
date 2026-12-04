/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* Decoding thumbnails, which wallhaven serves as JPEG, to raw pixels. */
#ifndef WH_IMAGE_H
#define WH_IMAGE_H

#include <stddef.h>

#include "util.h"

/*
 * image_decode_rgb decodes a JPEG or PNG held in memory to 8-bit RGB, three
 * bytes per pixel, row by row. *rgb is the caller's to free with free().
 *
 * The kitty graphics protocol takes RGB, RGBA or PNG but not JPEG, so the
 * thumbnails have to be decoded here before they can be shown.
 */
int image_decode_rgb(const void *data, size_t len, unsigned char **rgb,
		     int *w, int *h, struct err *e);

#endif
