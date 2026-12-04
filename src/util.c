/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/random.h>
#endif

int errorf(struct err *e, enum err_kind kind, const char *fmt, ...)
{
	va_list ap;

	e->kind = kind;
	va_start(ap, fmt);
	vsnprintf(e->msg, sizeof e->msg, fmt, ap);
	va_end(ap);
	return -1;
}

int errwrapf(struct err *e, const char *fmt, ...)
{
	char prefix[1024], old[sizeof e->msg];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(prefix, sizeof prefix, fmt, ap);
	va_end(ap);
	memcpy(old, e->msg, sizeof old);
	snprintf(e->msg, sizeof e->msg, "%s: %s", prefix, old);
	return -1;
}

void *xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (!p) {
		fputs("wallhaven-cli: out of memory\n", stderr);
		exit(1);
	}
	return p;
}

void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p) {
		fputs("wallhaven-cli: out of memory\n", stderr);
		exit(1);
	}
	return p;
}

char *xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;

	return memcpy(xmalloc(n), s, n);
}

char *xasprintf(const char *fmt, ...)
{
	va_list ap;
	char *s;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	s = xmalloc((size_t)n + 1);
	va_start(ap, fmt);
	vsnprintf(s, (size_t)n + 1, fmt, ap);
	va_end(ap);
	return s;
}

static void buf_grow(struct buf *b, size_t extra)
{
	size_t need = b->len + extra + 1;

	if (need <= b->cap)
		return;
	if (b->cap == 0)
		b->cap = 64;
	while (b->cap < need)
		b->cap *= 2;
	b->data = xrealloc(b->data, b->cap);
}

void buf_append(struct buf *b, const void *p, size_t n)
{
	buf_grow(b, n);
	memcpy(b->data + b->len, p, n);
	b->len += n;
	b->data[b->len] = '\0';
}

void buf_puts(struct buf *b, const char *s)
{
	buf_append(b, s, strlen(s));
}

void buf_printf(struct buf *b, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	buf_grow(b, (size_t)n);
	va_start(ap, fmt);
	vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
	va_end(ap);
	b->len += (size_t)n;
}

void buf_free(struct buf *b)
{
	free(b->data);
	b->data = NULL;
	b->len = b->cap = 0;
}

int has_prefix(const char *s, const char *prefix)
{
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int unreserved(unsigned char c)
{
	return isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
}

static void percent(struct buf *b, unsigned char c)
{
	static const char hex[] = "0123456789ABCDEF";
	char enc[3] = {'%', hex[c >> 4], hex[c & 15]};

	buf_append(b, enc, 3);
}

void query_escape(struct buf *b, const char *s)
{
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (unreserved(c))
			buf_append(b, s, 1);
		else if (c == ' ')
			buf_puts(b, "+");
		else
			percent(b, c);
	}
}

void path_segment_escape(struct buf *b, const char *s)
{
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		if (unreserved(c))
			buf_append(b, s, 1);
		else
			percent(b, c);
	}
}

void base64_encode(struct buf *b, const void *p, size_t n)
{
	static const char abc[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char *s = p;
	char quad[4];
	size_t i;

	for (i = 0; i + 2 < n; i += 3) {
		quad[0] = abc[s[i] >> 2];
		quad[1] = abc[(s[i] & 3) << 4 | s[i + 1] >> 4];
		quad[2] = abc[(s[i + 1] & 15) << 2 | s[i + 2] >> 6];
		quad[3] = abc[s[i + 2] & 63];
		buf_append(b, quad, 4);
	}
	if (i < n) {
		quad[0] = abc[s[i] >> 2];
		if (i + 1 < n) {
			quad[1] = abc[(s[i] & 3) << 4 | s[i + 1] >> 4];
			quad[2] = abc[(s[i + 1] & 15) << 2];
		} else {
			quad[1] = abc[(s[i] & 3) << 4];
			quad[2] = '=';
		}
		quad[3] = '=';
		buf_append(b, quad, 4);
	}
}

uint32_t rand_below(uint32_t n)
{
	uint32_t r, limit;

	if (n <= 1)
		return 0;
	/* Reject the values that would make the modulo uneven. */
	limit = UINT32_MAX - UINT32_MAX % n;
	do {
		if (getentropy(&r, sizeof r) != 0) {
			fputs("wallhaven-cli: getentropy failed\n", stderr);
			exit(1);
		}
	} while (r >= limit);
	return r % n;
}

char *trim_space(char *s)
{
	size_t n = strlen(s);

	while (n > 0 && isspace((unsigned char)s[n - 1]))
		s[--n] = '\0';
	return s;
}
