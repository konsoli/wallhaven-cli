/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * Linux desktop backends.
 *
 * Every desktop environment has its own mechanism, so the environment is
 * detected first and the matching commands are run. Where a desktop has a
 * real lock screen setting it is set too; where it does not, the result says
 * so rather than claiming success.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wallpaper.h"

void wp_note(struct wp_result *r, const char *fmt, ...)
{
	va_list ap;

	if (r->nnotes >= WP_MAX_NOTES)
		return;
	va_start(ap, fmt);
	vsnprintf(r->notes[r->nnotes++], sizeof r->notes[0], fmt, ap);
	va_end(ap);
}

enum { OPTIONAL = 1, LOCK = 2 };

/* add appends a command; the NULL-terminated arguments are copied. */
static void add(struct backend *b, int flags, const char *arg0, ...)
{
	struct command *c;
	const char *a;
	va_list ap;
	int i = 0;

	b->cmds = xrealloc(b->cmds, sizeof *b->cmds * (size_t)(b->ncmds + 1));
	c = &b->cmds[b->ncmds++];
	memset(c, 0, sizeof *c);
	c->optional = flags & OPTIONAL;
	c->lock = (flags & LOCK) != 0;
	c->argv[i++] = xstrdup(arg0);
	va_start(ap, arg0);
	while ((a = va_arg(ap, const char *)) != NULL && i < 15)
		c->argv[i++] = xstrdup(a);
	va_end(ap);
}

void backend_free(struct backend *b)
{
	int i, j;

	for (i = 0; i < b->ncmds; i++)
		for (j = 0; b->cmds[i].argv[j]; j++)
			free(b->cmds[i].argv[j]);
	free(b->cmds);
	memset(b, 0, sizeof *b);
}

static void gnome(struct backend *b, const char *uri)
{
	b->name = "GNOME (gsettings)";
	add(b, 0, "gsettings", "set", "org.gnome.desktop.background", "picture-uri", uri, NULL);
	/* picture-uri-dark only exists from GNOME 42 on. */
	add(b, OPTIONAL, "gsettings", "set", "org.gnome.desktop.background", "picture-uri-dark", uri, NULL);
	add(b, OPTIONAL, "gsettings", "set", "org.gnome.desktop.background", "picture-options", "zoom", NULL);
	add(b, LOCK, "gsettings", "set", "org.gnome.desktop.screensaver", "picture-uri", uri, NULL);
	add(b, OPTIONAL | LOCK, "gsettings", "set", "org.gnome.desktop.screensaver", "picture-options", "zoom", NULL);
}

static void cinnamon(struct backend *b, const char *uri)
{
	b->name = "Cinnamon (gsettings)";
	add(b, 0, "gsettings", "set", "org.cinnamon.desktop.background", "picture-uri", uri, NULL);
	add(b, OPTIONAL, "gsettings", "set", "org.cinnamon.desktop.background", "picture-options", "zoom", NULL);
	add(b, OPTIONAL | LOCK, "gsettings", "set", "org.cinnamon.desktop.screensaver", "picture-uri", uri, NULL);
}

static void mate(struct backend *b, const char *path, const char *uri)
{
	b->name = "MATE (gsettings)";
	/* MATE stores a plain path here, not a URI. */
	add(b, 0, "gsettings", "set", "org.mate.desktop.background", "picture-filename", path, NULL);
	add(b, OPTIONAL, "gsettings", "set", "org.mate.desktop.background", "picture-options", "zoom", NULL);
	add(b, OPTIONAL | LOCK, "gsettings", "set", "org.mate.desktop.screensaver", "picture-uri", uri, NULL);
}

static void kde(struct backend *b, const char *path, const char *uri, has_fn has)
{
	const char *kwriteconfig = "kwriteconfig6";

	if (!has(kwriteconfig) && has("kwriteconfig5"))
		kwriteconfig = "kwriteconfig5";
	b->name = "KDE Plasma";
	add(b, 0, "plasma-apply-wallpaperimage", path, NULL);
	/* The greeter only re-reads this when the lock screen next opens. */
	add(b, LOCK, kwriteconfig, "--file", "kscreenlockerrc",
	    "--group", "Greeter", "--group", "Wallpaper",
	    "--group", "org.kde.image", "--group", "General",
	    "--key", "Image", uri, NULL);
}

/*
 * xfce sets every workspace's backdrop property. Xfce keeps one property per
 * screen, monitor and workspace, so writing them all is what makes the
 * wallpaper apply everywhere rather than on the current workspace.
 */
static int xfce(struct backend *b, const char *path, struct err *e)
{
	char *const list[] = {"xfconf-query", "-c", "xfce4-desktop", "-l", NULL};
	struct buf out = {0};
	char *line, *save;

	if (run_cmd(list, &out) != 0) {
		errorf(e, ERR_FAIL, "listing xfce4-desktop properties: %s",
		       out.data ? trim_space(out.data) : "xfconf-query failed");
		buf_free(&out);
		return -1;
	}
	b->name = "Xfce (xfconf-query)";
	b->no_lock = "Xfce has no standard lock screen image setting";
	for (line = out.data ? strtok_r(out.data, " \t\r\n", &save) : NULL; line;
	     line = strtok_r(NULL, " \t\r\n", &save)) {
		if (!has_prefix(line, "/backdrop/"))
			continue;
		if (has_suffix(line, "/last-image"))
			add(b, 0, "xfconf-query", "-c", "xfce4-desktop", "-p", line, "-s", path, NULL);
		else if (has_suffix(line, "/image-style"))
			/* 5 is "zoomed". */
			add(b, OPTIONAL, "xfconf-query", "-c", "xfce4-desktop", "-p", line, "-s", "5", NULL);
	}
	buf_free(&out);
	if (b->ncmds == 0)
		return errorf(e, ERR_FAIL,
			      "xfce4-desktop exposes no /backdrop/.../last-image property to set");
	return 0;
}

/* x11 is the last resort: whichever standalone setter is installed. */
static int x11(struct backend *b, const char *path, has_fn has, struct err *e)
{
	b->no_lock = "no lock screen mechanism for a bare X11 session";
	if (has("feh")) {
		b->name = "feh";
		add(b, 0, "feh", "--bg-fill", path, NULL);
	} else if (has("xwallpaper")) {
		b->name = "xwallpaper";
		add(b, 0, "xwallpaper", "--zoom", path, NULL);
	} else if (has("nitrogen")) {
		b->name = "nitrogen";
		add(b, 0, "nitrogen", "--set-zoom-fill", "--save", path, NULL);
	} else {
		return errorf(e, ERR_UNSUPPORTED,
			      "no supported desktop session: no desktop environment was "
			      "detected and none of feh, xwallpaper or nitrogen is installed");
	}
	return 0;
}

static int contains(const char *s, const char *sub)
{
	return strstr(s, sub) != NULL;
}

/*
 * linux_detect picks a backend from the session environment.
 *
 * A graphical session is required first: without DISPLAY or WAYLAND_DISPLAY
 * there is no desktop to draw on, and a leftover XDG_CURRENT_DESKTOP in an
 * ssh or cron environment would otherwise send us off running setters that
 * can only fail.
 *
 * The Wayland compositors are checked next because they set
 * XDG_CURRENT_DESKTOP too, then the desktop environment, then whatever
 * standalone X11 setter is installed.
 */
int linux_detect(const char *abs_path, getenv_fn env, has_fn has,
		 struct backend *b, struct err *e)
{
	const char *v, *session;
	char *desktops, *d, *save, *p, *uri;
	int rc = 0, found = 0;

	memset(b, 0, sizeof *b);
	v = env("DISPLAY");
	if (!v || !*v) {
		v = env("WAYLAND_DISPLAY");
		if (!v || !*v)
			return errorf(e, ERR_UNSUPPORTED,
				      "no supported desktop session: neither DISPLAY "
				      "nor WAYLAND_DISPLAY is set");
	}

	v = env("SWAYSOCK");
	if (v && *v) {
		b->name = "Sway (swaymsg)";
		b->no_lock = "set the lock screen separately in your swaylock configuration";
		add(b, 0, "swaymsg", "output", "*", "bg", abs_path, "fill", NULL);
		return 0;
	}
	v = env("HYPRLAND_INSTANCE_SIGNATURE");
	if (v && *v) {
		char *arg = xasprintf(",%s", abs_path);

		b->name = "Hyprland (hyprpaper)";
		b->no_lock = "set the lock screen separately in your hyprlock configuration";
		/* reload does preload, apply and unload in one step, so repeated
		 * runs do not leak preloaded images. */
		add(b, 0, "hyprctl", "hyprpaper", "reload", arg, NULL);
		free(arg);
		return 0;
	}

	/* XDG_CURRENT_DESKTOP is colon-separated and inconsistently cased,
	 * e.g. "ubuntu:GNOME" or "X-Cinnamon". */
	v = env("XDG_CURRENT_DESKTOP");
	session = env("DESKTOP_SESSION");
	desktops = xasprintf("%s:%s", v ? v : "", session ? session : "");
	for (p = desktops; *p; p++)
		*p = (char)tolower((unsigned char)*p);

	uri = file_uri(abs_path);
	for (d = strtok_r(desktops, ":", &save); d && !found; d = strtok_r(NULL, ":", &save)) {
		found = 1;
		if (contains(d, "gnome") || contains(d, "unity") ||
		    contains(d, "pantheon") || contains(d, "budgie"))
			gnome(b, uri);
		else if (contains(d, "cinnamon"))
			cinnamon(b, uri);
		else if (contains(d, "mate"))
			mate(b, abs_path, uri);
		else if (contains(d, "kde") || contains(d, "plasma"))
			kde(b, abs_path, uri, has);
		else if (contains(d, "xfce"))
			rc = xfce(b, abs_path, e);
		else if (contains(d, "lxqt")) {
			b->name = "LXQt (pcmanfm-qt)";
			b->no_lock = "LXQt has no standard lock screen image setting";
			add(b, 0, "pcmanfm-qt", "--set-wallpaper", abs_path, "--wallpaper-mode=fit", NULL);
		} else
			found = 0;
	}
	if (!found)
		rc = x11(b, abs_path, has, e);
	free(uri);
	free(desktops);
	if (rc != 0)
		backend_free(b);
	return rc;
}

int backend_run(const struct backend *b, struct wp_result *res, struct err *e)
{
	int i, lock_set = 0, failed = 0;

	memset(res, 0, sizeof *res);
	snprintf(res->backend, sizeof res->backend, "%s", b->name);
	for (i = 0; i < b->ncmds; i++) {
		const struct command *c = &b->cmds[i];
		struct buf out = {0};
		int status = run_cmd(c->argv, &out);

		if (status != 0) {
			if (!c->optional && !c->lock && !failed) {
				failed = 1;
				if (status < 0)
					errorf(e, ERR_FAIL, "%s: could not run it: %s", c->argv[0],
					       out.data ? trim_space(out.data) : "");
				else
					errorf(e, ERR_FAIL, "%s: exit status %d: %s", c->argv[0], status,
					       out.data ? trim_space(out.data) : "");
			}
		} else if (c->lock) {
			lock_set = 1;
		}
		buf_free(&out);
	}
	if (failed)
		return -1;

	wp_note(res, "desktop set on all workspaces");
	if (lock_set)
		wp_note(res, "lock screen set");
	else if (b->no_lock)
		wp_note(res, "lock screen not set: %s", b->no_lock);
	else
		wp_note(res, "lock screen not set: the desktop's lock screen setting could not be written");
	return 0;
}
