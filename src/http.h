/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* Thin wrappers over libcurl for the two kinds of request the tool makes. */
#ifndef WH_HTTP_H
#define WH_HTTP_H

#include <stdio.h>

#include "util.h"

/*
 * http_get fetches url into body and stores the final HTTP status in status,
 * whatever it is. headers is a NULL-terminated list of "Name: value" lines.
 * Only a transport failure is an error.
 */
int http_get(const char *url, const char *const *headers, long timeout_secs,
	     struct buf *body, long *status, struct err *e);

/*
 * http_download streams url to dst and stores the number of bytes written.
 * Anything but a 200 is an error, and in that case nothing reaches dst, so a
 * 404 page can never end up saved as an image or piped as one.
 */
int http_download(const char *url, const char *user_agent, FILE *dst,
		  long long *written, struct err *e);

#endif
