/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * Showing images in the terminal with the kitty graphics protocol.
 *
 * Reference: https://sw.kovidgoyal.net/kitty/graphics-protocol/
 */
#ifndef WH_KITTY_H
#define WH_KITTY_H

#include <stdio.h>

#include "util.h"

/* KITTY_CHUNK is the protocol's limit on the base64 payload of one escape
 * code. Every chunk but the last must also be a multiple of 4. */
#define KITTY_CHUNK 4096

/*
 * kitty_supported asks the terminal on in_fd/out_fd whether it speaks the
 * graphics protocol, the way the protocol documents: a query action followed
 * by a primary device attributes request. Every terminal answers the latter;
 * only one that supports graphics answers the former first. Returns 0 when
 * either descriptor is not a terminal or no answer arrives in time.
 */
int kitty_supported(int in_fd, int out_fd);

/*
 * kitty_put_rgb appends the escape codes that transmit an 8-bit RGB image of
 * w x h pixels and display it at the cursor, scaled to fit a box of cols x
 * rows cells. The cursor is left where it was, and the terminal is asked not
 * to reply, so nothing comes back on stdin.
 */
void kitty_put_rgb(struct buf *out, const unsigned char *rgb, int w, int h,
		   int cols, int rows);

/* kitty_clear removes every image visible on screen and frees its data. */
void kitty_clear(FILE *out);

#endif
