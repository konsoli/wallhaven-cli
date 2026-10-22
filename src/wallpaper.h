/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* Setting the desktop wallpaper on macOS and Linux. */
#ifndef WH_WALLPAPER_H
#define WH_WALLPAPER_H

#include "util.h"

#define WP_MAX_NOTES 8

/*
 * What a wallpaper_set call actually did, so the caller can report it
 * honestly rather than printing a blanket success message.
 */
struct wp_result {
	/* The mechanism used, e.g. "macOS wallpaper store" or
	 * "GNOME (gsettings)". */
	char backend[128];
	/* Extra lines worth showing the user: caveats, what the lock screen
	 * did, which fallback was taken. */
	char notes[WP_MAX_NOTES][512];
	int nnotes;
};

void wp_note(struct wp_result *r, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

/*
 * wallpaper_set applies abs_path as the desktop wallpaper.
 *
 * ERR_UNSUPPORTED reports that this environment has no desktop wallpaper
 * mechanism at all, as opposed to one that exists and failed.
 */
int wallpaper_set(const char *abs_path, struct wp_result *res, struct err *e);

/*
 * Linux desktop detection. It is pure argument building and is compiled on
 * every platform, so its tests run on a macOS development machine too, not
 * only in Linux CI.
 */

/* One external command to run, with its arguments already split. Nothing
 * goes through a shell, so paths containing spaces are safe. */
struct command {
	char *argv[16];
	/* A command whose failure is not fatal, used for keys that only
	 * exist on newer versions of a desktop. */
	int optional;
	/* A command that configures the lock screen. */
	int lock;
};

/* One desktop environment's way of setting a wallpaper. */
struct backend {
	const char *name;
	struct command *cmds;
	int ncmds;
	/* Why the lock screen was left alone, when there is no supported way
	 * to set it. */
	const char *no_lock;
};

typedef const char *(*getenv_fn)(const char *name);
typedef int (*has_fn)(const char *name);

int linux_detect(const char *abs_path, getenv_fn env, has_fn has,
		 struct backend *b, struct err *e);
int backend_run(const struct backend *b, struct wp_result *res, struct err *e);
void backend_free(struct backend *b);

#endif
