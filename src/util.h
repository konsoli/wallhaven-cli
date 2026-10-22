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

/*
 * What kind of failure an error is. The distinction decides the exit status
 * and, for ERR_UNSUPPORTED, whether a failure is a failure at all:
 * --try-set is best effort, so a session that cannot show a wallpaper is not
 * a failed run.
 */
enum err_kind {
	ERR_OK = 0,
	ERR_FAIL,        /* a well formed request that failed: exit 1 */
	ERR_USAGE,       /* a malformed command line: exit 2 */
	ERR_UNSUPPORTED, /* no desktop wallpaper mechanism at all */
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
int has_suffix(const char *s, const char *suffix);

/* query_escape escapes s for a query string the way HTML forms do: space
 * becomes '+', and everything but unreserved characters is percent-encoded. */
void query_escape(struct buf *b, const char *s);

/* path_segment_escape escapes s for use as a single URL path segment. */
void path_segment_escape(struct buf *b, const char *s);

/* file_uri returns "file://" plus abs_path with each byte that cannot appear
 * in a URL path percent-encoded. The caller frees it. */
char *file_uri(const char *abs_path);

/* rand_below returns a uniformly distributed integer in [0, n). */
uint32_t rand_below(uint32_t n);

/* look_path reports whether name is an executable on PATH. */
int look_path(const char *name);

/*
 * run_cmd runs argv[0] with argv, searching PATH and never involving a shell,
 * so arguments containing spaces are safe. stdout and stderr are captured
 * together into out, when out is not NULL. Returns the exit status, or -1
 * when the program could not be started or did not exit normally.
 */
int run_cmd(char *const argv[], struct buf *out);

/* trim_space strips trailing whitespace in place and returns s. */
char *trim_space(char *s);

#endif
