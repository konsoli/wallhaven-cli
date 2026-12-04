/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* --browse: show a listing nine at a time and let the user pick one. */
#ifndef WH_BROWSE_H
#define WH_BROWSE_H

#include <stdio.h>

#include "wallhaven.h"

/* BROWSE_PAGE is how many wallpapers one screen shows: a 3x3 grid. */
#define BROWSE_PAGE 9

/* What browse knows about the terminal it draws on. */
struct browse_term {
	int graphics;   /* it speaks the kitty graphics protocol */
	int alt_screen; /* draw the grid on the alternate screen */
	int cols, rows; /* size in cells */
	int xpx, ypx;   /* size in pixels, 0 when the terminal does not say */
};

/* browse_term_detect fills t for the terminal on stdin and stdout. */
void browse_term_detect(struct browse_term *t);

/*
 * browse walks source s nine wallpapers at a time, in listing order. With
 * graphics it draws their thumbnails as a numbered 3x3 grid; without, it
 * prints a numbered list. It then reads a line from in: a number picks that
 * wallpaper, n shows the next nine and q or end of input quits.
 *
 * Returns 0 with the pick moved into *chosen, 1 when the user quit, and -1
 * on error. *note receives a remark about the listing, such as the tag name
 * wallhaven resolved, or NULL; the caller frees it.
 */
int browse(const struct wh_client *c, const struct source *s, const char *purity,
	   const struct browse_term *t, FILE *in, FILE *out,
	   struct wallpaper *chosen, char **note, struct err *e);

#endif
