/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * Small pieces shared by every part of the tool: error reporting, a growable
 * string buffer, URL escaping, randomness and running external commands.
 */
#ifndef WH_UTIL_H
#define WH_UTIL_H

#include <stddef.h>
#include <stdint.h>

/* What kind of failure an error is. The distinction decides the exit
 * status. */
enum err_kind {
	ERR_OK = 0,
	ERR_FAIL,        /* a well formed request that failed: exit 1 */
	ERR_USAGE,       /* a malformed command line: exit 2 */
};

struct err {
	enum err_kind kind;
	char msg[2048];
};

/* errorf records an error in e and returns -1, so callers can write
 * `return errorf(e, ERR_FAIL, ...)`. */
int errorf(struct err *e, enum err_kind kind, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));

/* errwrapf prefixes an error already recorded in e, keeping its kind. */
int errwrapf(struct err *e, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

/* A growable, always NUL-terminated byte buffer. */
struct buf {
	char *data;
	size_t len;
	size_t cap;
};

void buf_append(struct buf *b, const void *p, size_t n);
void buf_puts(struct buf *b, const char *s);
void buf_printf(struct buf *b, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
void buf_free(struct buf *b);

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int has_prefix(const char *s, const char *prefix);

/* query_escape escapes s for a query string the way HTML forms do: space
 * becomes '+', and everything but unreserved characters is percent-encoded. */
void query_escape(struct buf *b, const char *s);

/* path_segment_escape escapes s for use as a single URL path segment. */
void path_segment_escape(struct buf *b, const char *s);

/* base64_encode appends the standard, padded base64 encoding of p to b. */
void base64_encode(struct buf *b, const void *p, size_t n);

/* rand_below returns a uniformly distributed integer in [0, n). */
uint32_t rand_below(uint32_t n);

/* trim_space strips trailing whitespace in place and returns s. */
char *trim_space(char *s);

#endif
