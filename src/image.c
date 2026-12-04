/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "image.h"

#include <limits.h>
#include <stdlib.h>

/* stb_image is vendored as-is; only the two formats wallhaven serves are
 * compiled in, and only from memory. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
/* A thumbnail is a few hundred pixels across; anything far larger is not
 * one, and refusing it bounds the memory a bad response can claim. */
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"

int image_decode_rgb(const void *data, size_t len, unsigned char **rgb,
		     int *w, int *h, struct err *e)
{
	unsigned char *px;
	int channels;

	*rgb = NULL;
	if (len == 0 || len > INT_MAX)
		return errorf(e, ERR_FAIL, "decoding image: %s",
			      len == 0 ? "empty" : "too large");
	px = stbi_load_from_memory(data, (int)len, w, h, &channels, 3);
	if (!px)
		return errorf(e, ERR_FAIL, "decoding image: %s", stbi_failure_reason());
	/* stbi allocates with malloc, so the caller's free() matches. */
	*rgb = px;
	return 0;
}
