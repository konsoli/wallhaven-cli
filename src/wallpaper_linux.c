/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include <stdlib.h>

#include "wallpaper.h"

static const char *real_getenv(const char *name)
{
	return getenv(name);
}

/* wallpaper_set dispatches to the backends in wallpaper_linuxdesktop.c. */
int wallpaper_set(const char *abs_path, struct wp_result *res, struct err *e)
{
	struct backend b;
	int rc;

	if (linux_detect(abs_path, real_getenv, look_path, &b, e) != 0)
		return -1;
	rc = backend_run(&b, res, e);
	backend_free(&b);
	return rc;
}
