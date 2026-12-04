/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "kitty.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* QUERY_TIMEOUT_MS bounds the wait for the terminal's answer. A local
 * terminal answers in a millisecond; this leaves room for ssh. */
#define QUERY_TIMEOUT_MS 1000

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* da1_seen reports whether s holds a complete primary device attributes
 * reply, ESC [ ? ... c. */
static int da1_seen(const char *s)
{
	const char *p;

	for (p = strstr(s, "\033[?"); p; p = strstr(p + 1, "\033[?")) {
		const char *q = p + 3;

		while ((*q >= '0' && *q <= '9') || *q == ';')
			q++;
		if (*q == 'c')
			return 1;
	}
	return 0;
}

int kitty_supported(int in_fd, int out_fd)
{
	/* The documented probe: a 1x1 RGB query with an id, then DA1. */
	static const char probe[] =
		"\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\\033[c";
	struct termios saved, raw;
	char reply[512];
	size_t len = 0;
	long deadline;
	int ok = 0;

	if (!isatty(in_fd) || !isatty(out_fd) || tcgetattr(in_fd, &saved) != 0)
		return 0;
	raw = saved;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(in_fd, TCSANOW, &raw) != 0)
		return 0;

	if (write(out_fd, probe, sizeof probe - 1) == (ssize_t)(sizeof probe - 1)) {
		deadline = now_ms() + QUERY_TIMEOUT_MS;
		reply[0] = '\0';
		while (len < sizeof reply - 1) {
			struct pollfd pfd = {in_fd, POLLIN, 0};
			long left = deadline - now_ms();
			ssize_t n;

			if (left <= 0 || poll(&pfd, 1, (int)left) <= 0)
				break;
			n = read(in_fd, reply + len, sizeof reply - 1 - len);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0)
				break;
			len += (size_t)n;
			reply[len] = '\0';
			if (da1_seen(reply))
				break;
		}
		/* The answer to the query is ESC _G i=31 ; OK ESC \ when the
		 * terminal could display the image. */
		ok = strstr(reply, "\033_Gi=31;OK") != NULL;
	}
	tcsetattr(in_fd, TCSANOW, &saved);
	return ok;
}

void kitty_put_rgb(struct buf *out, const unsigned char *rgb, int w, int h,
		   int cols, int rows)
{
	struct buf b64 = {0};
	size_t off = 0;

	base64_encode(&b64, rgb, (size_t)w * (size_t)h * 3);
	do {
		size_t n = b64.len - off < KITTY_CHUNK ? b64.len - off : KITTY_CHUNK;
		int more = off + n < b64.len;

		/* Only the first chunk carries the full set of keys; the rest
		 * carry m alone. q=2 silences replies, which would otherwise
		 * arrive on stdin in the middle of the prompt. */
		if (off == 0)
			buf_printf(out, "\033_Ga=T,f=24,s=%d,v=%d,c=%d,r=%d,C=1,q=2,m=%d;",
				   w, h, cols, rows, more);
		else
			buf_printf(out, "\033_Gm=%d;", more);
		buf_append(out, b64.data + off, n);
		buf_puts(out, "\033\\");
		off += n;
	} while (off < b64.len);
	buf_free(&b64);
}

void kitty_clear(FILE *out)
{
	/* a=d with d=A: every placement on screen, and its image data. */
	fputs("\033_Ga=d,d=A,q=2\033\\", out);
}
