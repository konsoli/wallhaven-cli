/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "wallpaper.h"

/* wallpaper_set is not implemented on this platform. */
int wallpaper_set(const char *abs_path, struct wp_result *res, struct err *e)
{
	(void)abs_path;
	(void)res;
	return errorf(e, ERR_UNSUPPORTED,
		      "no supported desktop session: this platform has no supported "
		      "wallpaper mechanism");
}
