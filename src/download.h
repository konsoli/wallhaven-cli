/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* Saving a wallpaper file to disk, or streaming it to stdout. */
#ifndef WH_DOWNLOAD_H
#define WH_DOWNLOAD_H

#include <stdio.h>

#include "util.h"

/*
 * expand_dir resolves a user-supplied output directory to an absolute path.
 * NULL or "" means the current directory.
 *
 * A leading ~ is expanded here rather than by the shell, because the flag is
 * commonly quoted: --dir "~/Downloads/walls". Returns a string the caller
 * frees, or NULL with e set.
 */
char *expand_dir(const char *dir, struct err *e);

struct fetch_result {
	char *path; /* absolute path of the saved file; the caller frees it */
	int reused; /* an identical file was already present */
};

/*
 * download_fetch downloads src_url into dir.
 *
 * The remote name is already wallhaven-<id>.<ext>, so it is used as-is. The
 * download goes to a .part file that is renamed on success, so an
 * interrupted run can never leave a truncated image behind for the wallpaper
 * setter to pick up. expected_size may be 0 when unknown.
 */
int download_fetch(const char *src_url, const char *user_agent, const char *dir,
		   long long expected_size, struct fetch_result *res, struct err *e);

/*
 * download_stream copies the wallpaper to dst without touching the disk, so
 * the tool can sit in a pipeline.
 *
 * Nothing is cached, so a repeated run downloads again, and a short download
 * can only be reported once the bytes have already left: the consumer may be
 * holding a truncated image, which is why that is an error and not a
 * warning. expected_size may be 0 when unknown.
 */
int download_stream(const char *src_url, const char *user_agent, FILE *dst,
		    long long expected_size, struct err *e);

#endif
