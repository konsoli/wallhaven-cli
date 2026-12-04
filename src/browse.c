/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "browse.h"

#include <ctype.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "http.h"
#include "image.h"
#include "kitty.h"

#define THUMB_TIMEOUT_SECS 30L
/* Wallhaven's small thumbnails are 300x200. */
#define THUMB_W 300
#define THUMB_H 200
#define GAP 2

/* What leaves the grid behind cleanly: drop the images, then the
 * alternate screen. */
static const char leave_seq[] = "\033_Ga=d,d=A,q=2\033\\\033[?1049l";

void browse_term_detect(struct browse_term *t)
{
	struct winsize ws;

	memset(t, 0, sizeof *t);
	t->cols = 80;
	t->rows = 24;
	if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row) {
		t->cols = ws.ws_col;
		t->rows = ws.ws_row;
		t->xpx = ws.ws_xpixel;
		t->ypx = ws.ws_ypixel;
	}
	fflush(stdout);
	t->graphics = kitty_supported(STDIN_FILENO, STDOUT_FILENO);
	t->alt_screen = t->graphics;
}

/*
 * grid_cell sizes one cell of the 3x3 grid so a thumbnail fills its width
 * and three rows of thumbnails, each with a label line, fit the screen with
 * two lines to spare for the prompt. Returns 0 when the terminal is too
 * small for a grid worth looking at.
 */
static int grid_cell(const struct browse_term *t, int *cw, int *ch)
{
	double cell_w = 1, cell_h = 2; /* the usual cell shape, when unknown */
	int fit;

	if (t->xpx > 0 && t->ypx > 0) {
		cell_w = (double)t->xpx / t->cols;
		cell_h = (double)t->ypx / t->rows;
	}
	*cw = (t->cols - 2 * GAP) / 3;
	if (*cw > 60)
		*cw = 60;
	*ch = (int)(*cw * cell_w * THUMB_H / (THUMB_W * cell_h) + 0.5);
	fit = (t->rows - 2) / 3 - 1;
	if (*ch > fit)
		*ch = fit;
	return *cw >= 10 && *ch >= 3;
}

/* fetch_thumb downloads and decodes one thumbnail. Failure leaves the cell
 * with its label alone, so it is not worth an error message. */
static unsigned char *fetch_thumb(const char *url, const char *ua_hdr, int *w, int *h)
{
	const char *headers[] = {ua_hdr, NULL};
	struct buf body = {0};
	struct err ignored = {0};
	unsigned char *rgb = NULL;
	long status = 0;

	if (url && *url &&
	    http_get(url, headers, THUMB_TIMEOUT_SECS, &body, &status, &ignored) == 0 &&
	    status == 200)
		image_decode_rgb(body.data, body.len, &rgb, w, h, &ignored);
	buf_free(&body);
	return rgb;
}

static const char *or_blank(const char *s)
{
	return s ? s : "";
}

static void draw_grid(const struct wallpaper *items, int n, int cw, int ch,
		      const char *ua_hdr, FILE *out)
{
	struct buf img = {0};
	int i;

	fputs("\033[H\033[2J", out);
	kitty_clear(out);
	fputs("fetching previews\xe2\x80\xa6", out);
	fflush(out);
	for (i = 0; i < n; i++) {
		int y = 1 + (i / 3) * (ch + 1), x = 1 + (i % 3) * (cw + GAP), w, h;
		unsigned char *rgb = fetch_thumb(items[i].thumb, ua_hdr, &w, &h);
		char label[128];

		if (i == 0)
			fputs("\033[H\033[2K", out);
		if (rgb) {
			img.len = 0;
			kitty_put_rgb(&img, rgb, w, h, cw, ch);
			fprintf(out, "\033[%d;%dH", y, x);
			fwrite(img.data, 1, img.len, out);
			free(rgb);
		}
		snprintf(label, sizeof label, "%d  %s  %s", i + 1,
			 or_blank(items[i].resolution), or_blank(items[i].category));
		fprintf(out, "\033[%d;%dH%.*s", y + ch, x, cw, label);
		fflush(out);
	}
	fprintf(out, "\033[%d;1H", 1 + ((n + 2) / 3) * (ch + 1));
	buf_free(&img);
}

static void draw_list(const struct wallpaper *items, int n, FILE *out)
{
	int i;

	fputc('\n', out);
	for (i = 0; i < n; i++)
		fprintf(out, "%d  %-6s  %-9s  %-7s  %s\n", i + 1, or_blank(items[i].id),
			or_blank(items[i].resolution), or_blank(items[i].category),
			or_blank(items[i].url));
}

static void free_items(struct wallpaper *items, int n)
{
	while (n > 0)
		wallpaper_free(&items[--n]);
}

static void on_interrupt(int sig)
{
	(void)!write(STDOUT_FILENO, leave_seq, sizeof leave_seq - 1);
	_exit(128 + sig);
}

/* read_choice reads one answer: 1..n for a pick, 'n', 'q', or 0 for
 * anything else. End of input counts as q. */
static int read_choice(FILE *in, int n)
{
	char line[64], *s, *end;
	long k;

	if (!fgets(line, sizeof line, in))
		return 'q';
	for (s = line; isspace((unsigned char)*s); s++)
		;
	trim_space(s);
	if (strcmp(s, "q") == 0 || strcmp(s, "n") == 0)
		return *s;
	k = strtol(s, &end, 10);
	if (*s && !*end && k >= 1 && k <= n)
		return (int)('0' + k);
	return 0;
}

int browse(const struct wh_client *c, const struct source *s, const char *purity,
	   const struct browse_term *t, FILE *in, FILE *out,
	   struct wallpaper *chosen, char **note, struct err *e)
{
	struct wallpaper items[BROWSE_PAGE];
	struct sigaction sa, old_int, old_term;
	struct wh_pager p;
	char *ua, *ua_hdr, status[sizeof e->msg] = "";
	int graphics, cw = 0, ch = 0, n = 0, redraw = 1, rc = -1;

	*note = NULL;
	memset(chosen, 0, sizeof *chosen);
	if (wh_pager_open(&p, c, s, purity, e) != 0)
		return -1;
	if (wh_pager_next(&p, items, BROWSE_PAGE, &n, e) != 0) {
		wh_pager_free(&p);
		return -1;
	}
	if (p.tag)
		*note = xasprintf("#%s", p.tag);

	graphics = t->graphics && grid_cell(t, &cw, &ch);
	ua = wh_user_agent(c);
	ua_hdr = xasprintf("User-Agent: %s", ua);
	if (graphics && t->alt_screen) {
		memset(&sa, 0, sizeof sa);
		sa.sa_handler = on_interrupt;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGINT, &sa, &old_int);
		sigaction(SIGTERM, &sa, &old_term);
		fputs("\033[?1049h", out);
	}

	for (;;) {
		int k;

		if (redraw) {
			if (graphics)
				draw_grid(items, n, cw, ch, ua_hdr, out);
			else
				draw_list(items, n, out);
			redraw = 0;
		}
		if (*status)
			fprintf(out, "%s\n", status);
		fprintf(out, "[1-%d] download, n next, q quit: ", n);
		fflush(out);
		status[0] = '\0';

		k = read_choice(in, n);
		if (k == 'q') {
			rc = 1;
			break;
		}
		if (k == 'n') {
			struct wallpaper next[BROWSE_PAGE];
			struct err more = {0};
			int m;

			if (wh_pager_next(&p, next, BROWSE_PAGE, &m, &more) != 0) {
				snprintf(status, sizeof status, "could not load more: %s", more.msg);
			} else if (m == 0) {
				snprintf(status, sizeof status, "that was the last of them");
			} else {
				free_items(items, n);
				memcpy(items, next, sizeof next[0] * (size_t)m);
				n = m;
				redraw = 1;
			}
			continue;
		}
		if (k >= '1' && k <= '9') {
			int i = k - '1';

			*chosen = items[i];
			memset(&items[i], 0, sizeof items[i]);
			rc = 0;
			break;
		}
		snprintf(status, sizeof status, "type a number from 1 to %d, n or q", n);
	}

	if (graphics && t->alt_screen) {
		fputs(leave_seq, out);
		fflush(out);
		sigaction(SIGINT, &old_int, NULL);
		sigaction(SIGTERM, &old_term, NULL);
	} else {
		fputc('\n', out);
	}
	free_items(items, n);
	wh_pager_free(&p);
	free(ua);
	free(ua_hdr);
	return rc;
}
