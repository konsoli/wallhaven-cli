/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * macOS wallpaper support.
 *
 * Apple publishes no API for setting the wallpaper on every Space. Since
 * macOS 14 the wallpaper lives in a binary property list:
 *
 *	~/Library/Application Support/com.apple.wallpaper/Store/Index.plist
 *
 * Its shape was established by reading the file on macOS 27, not from any
 * documentation, so every assumption about it is re-checked at runtime and
 * the code falls back to AppleScript if anything looks unfamiliar. The
 * original file is backed up to Index.plist.wallhaven-cli.bak before the
 * first write.
 *
 * The file is read and written with CoreFoundation's own property list
 * functions, the same ones macOS uses for it.
 *
 * The older ~/Library/Application Support/Dock/desktoppicture.db that most
 * scripts on the web still manipulate no longer exists on macOS 26 and later.
 */
#include "wallpaper_darwin.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wallpaper.h"

#define STORE_REL_PATH "Library/Application Support/com.apple.wallpaper/Store/Index.plist"
#define BACKUP_SUFFIX ".wallhaven-cli.bak"
#define AGENT_PROCESS "WallpaperAgent"

static CFStringRef str(const char *s)
{
	return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
}

static CFMutableDictionaryRef new_dict(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
					 &kCFTypeDictionaryValueCallBacks);
}

/* set stores value under a C string key; the dictionary retains it. */
static void set(CFMutableDictionaryRef d, const char *key, CFTypeRef value)
{
	CFStringRef k = str(key);

	CFDictionarySetValue(d, k, value);
	CFRelease(k);
}

/* set_owned is set for a value the caller has just created. */
static void set_owned(CFMutableDictionaryRef d, const char *key, CFTypeRef value)
{
	set(d, key, value);
	CFRelease(value);
}

/* get returns d[key] when it has the given type, or NULL. */
static CFTypeRef get(CFDictionaryRef d, const char *key, CFTypeID type)
{
	CFStringRef k;
	CFTypeRef v;

	if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID())
		return NULL;
	k = str(key);
	v = CFDictionaryGetValue(d, k);
	CFRelease(k);
	return v && CFGetTypeID(v) == type ? v : NULL;
}

static CFDataRef encode(CFPropertyListRef pl)
{
	return CFPropertyListCreateData(NULL, pl, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
}

CFDataRef image_configuration(const char *abs_path)
{
	CFMutableDictionaryRef cfg = new_dict(), url = new_dict();
	char *uri = file_uri(abs_path);
	CFDataRef data;

	set_owned(cfg, "type", str("imageFile"));
	set_owned(url, "relative", str(uri));
	set_owned(cfg, "url", url);
	data = encode(cfg);
	CFRelease(cfg);
	free(uri);
	return data;
}

int check_round_trip(CFPropertyListRef root, struct err *e)
{
	CFPropertyListRef again;
	CFDataRef encoded;
	int same;

	/* A binary plist is not byte-stable across encoders, so the check is
	 * semantic: encode, decode, compare. If a future macOS stores
	 * something CoreFoundation cannot represent, this catches it while the
	 * file on disk is still untouched. */
	encoded = encode(root);
	if (!encoded)
		return errorf(e, ERR_FAIL, "the wallpaper store cannot be re-encoded safely");
	again = CFPropertyListCreateWithData(NULL, encoded, kCFPropertyListImmutable, NULL, NULL);
	CFRelease(encoded);
	if (!again)
		return errorf(e, ERR_FAIL, "the wallpaper store cannot be re-encoded safely");
	same = CFEqual(root, again);
	CFRelease(again);
	if (!same)
		return errorf(e, ERR_FAIL,
			      "the wallpaper store did not survive a round trip; refusing to rewrite it");
	return 0;
}

CFDataRef existing_option_values(CFDictionaryRef root)
{
	static const char *const keys[] = {"AllSpacesAndDisplays", "SystemDefault"};
	CFTypeID dict = CFDictionaryGetTypeID();
	size_t i;

	for (i = 0; i < sizeof keys / sizeof *keys; i++) {
		CFDictionaryRef section = get(root, keys[i], dict);
		CFDictionaryRef desktop = get(section, "Desktop", dict);
		CFDictionaryRef content = get(desktop, "Content", dict);
		CFDataRef v = get(content, "EncodedOptionValues", CFDataGetTypeID());

		if (v && CFDataGetLength(v) > 0)
			return v;
	}
	return NULL;
}

/* child returns parent[key] as a mutable dictionary, replacing whatever is
 * there when it is missing or not a dictionary. */
static CFMutableDictionaryRef child(CFMutableDictionaryRef parent, const char *key)
{
	CFMutableDictionaryRef d = (CFMutableDictionaryRef)get(parent, key, CFDictionaryGetTypeID());

	if (d) {
		/* The store is read with mutable containers, so this is already
		 * mutable; copying keeps that true for any caller. */
		d = CFDictionaryCreateMutableCopy(NULL, 0, d);
	} else {
		d = new_dict();
	}
	set_owned(parent, key, d);
	return d;
}

/*
 * Removal of the desktop entry is not hypothetical: after the AppleScript
 * path runs, macOS rewrites AllSpacesAndDisplays with no Desktop entry at
 * all and a Type of "idle", which leaves only the screen saver choice
 * behind. Skipping that case would mean reporting an all-spaces success
 * while only SystemDefault actually carried the image.
 */
void apply_image(CFMutableDictionaryRef root, const char *key, CFDataRef config,
		 CFDataRef options)
{
	CFMutableDictionaryRef section, desktop, content, choice;
	CFArrayRef choices;
	CFMutableArrayRef list;
	CFDateRef now;
	int had_content;

	section = child(root, key);
	/* "individual" is the mode that uses the Desktop entry. */
	set_owned(section, "Type", str("individual"));

	desktop = child(section, "Desktop");
	had_content = get(desktop, "Content", CFDictionaryGetTypeID()) != NULL;
	content = child(desktop, "Content");
	if (!had_content)
		set_owned(content, "Shuffle", str("$null"));
	if (!get(content, "EncodedOptionValues", CFDataGetTypeID()) && options &&
	    CFDataGetLength(options) > 0)
		set(content, "EncodedOptionValues", options);

	/* Replace the first choice in place so any sibling keys the running
	 * macOS version added are preserved. */
	choices = get(content, "Choices", CFArrayGetTypeID());
	if (choices && CFArrayGetCount(choices) > 0 &&
	    CFGetTypeID(CFArrayGetValueAtIndex(choices, 0)) == CFDictionaryGetTypeID())
		choice = CFDictionaryCreateMutableCopy(NULL, 0, CFArrayGetValueAtIndex(choices, 0));
	else
		choice = new_dict();
	set_owned(choice, "Provider", str(IMAGE_PROVIDER));
	set(choice, "Configuration", config);
	set_owned(choice, "Files", CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks));

	list = CFArrayCreateMutable(NULL, 1, &kCFTypeArrayCallBacks);
	CFArrayAppendValue(list, choice);
	CFRelease(choice);
	set_owned(content, "Choices", list);

	now = CFDateCreate(NULL, CFAbsoluteTimeGetCurrent());
	set(desktop, "LastSet", now);
	set(desktop, "LastUse", now);
	CFRelease(now);
}

static int read_file(const char *path, CFDataRef *out, struct err *e)
{
	struct buf b = {0};
	char chunk[65536];
	size_t n;
	FILE *f = fopen(path, "rb");

	if (!f)
		return errorf(e, ERR_FAIL, "reading the wallpaper store: %s", strerror(errno));
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		buf_append(&b, chunk, n);
	if (ferror(f)) {
		fclose(f);
		buf_free(&b);
		return errorf(e, ERR_FAIL, "reading the wallpaper store: %s", strerror(errno));
	}
	fclose(f);
	*out = CFDataCreate(NULL, (const UInt8 *)b.data, (CFIndex)b.len);
	buf_free(&b);
	return 0;
}

static int write_all(const char *path, const UInt8 *p, size_t n, int fd_hint,
		     struct err *e)
{
	int fd = fd_hint >= 0 ? fd_hint : open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	ssize_t w;

	if (fd < 0)
		return errorf(e, ERR_FAIL, "writing %s: %s", path, strerror(errno));
	while (n > 0) {
		w = write(fd, p, n);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return errorf(e, ERR_FAIL, "writing %s: %s", path, strerror(errno));
		}
		p += w;
		n -= (size_t)w;
	}
	if (close(fd) != 0)
		return errorf(e, ERR_FAIL, "writing %s: %s", path, strerror(errno));
	return 0;
}

/* backup_once keeps the first store this tool ever saw, so there is always a
 * known-good file to restore. Later runs do not overwrite it. */
static int backup_once(const char *store, CFDataRef raw, struct err *e)
{
	char *backup = xasprintf("%s%s", store, BACKUP_SUFFIX);
	struct stat st;
	int rc = 0;

	if (stat(backup, &st) != 0 &&
	    write_all(backup, CFDataGetBytePtr(raw), (size_t)CFDataGetLength(raw), -1, e) != 0)
		rc = errwrapf(e, "backing up the wallpaper store");
	free(backup);
	return rc;
}

/* write_store replaces the store atomically, so a crash mid-write cannot
 * leave macOS with a half-written wallpaper database. */
static int write_store(const char *store, CFPropertyListRef root, struct err *e)
{
	CFDataRef encoded = encode(root);
	char *tmp;
	int fd, rc = -1;

	if (!encoded)
		return errorf(e, ERR_FAIL, "encoding the wallpaper store failed");
	tmp = xasprintf("%s.XXXXXX.tmp", store);
	fd = mkstemps(tmp, 4);
	if (fd < 0) {
		errorf(e, ERR_FAIL, "writing the wallpaper store: %s", strerror(errno));
		goto out;
	}
	if (write_all(tmp, CFDataGetBytePtr(encoded), (size_t)CFDataGetLength(encoded), fd, e) != 0) {
		errwrapf(e, "writing the wallpaper store");
		goto out;
	}
	if (chmod(tmp, 0644) != 0 || rename(tmp, store) != 0) {
		errorf(e, ERR_FAIL, "writing the wallpaper store: %s", strerror(errno));
		goto out;
	}
	rc = 0;
out:
	unlink(tmp);
	free(tmp);
	CFRelease(encoded);
	return rc;
}

/* set_via_store rewrites the wallpaper store so one image applies to every
 * Space and every display. */
static int set_via_store(const char *store, const char *abs_path,
			 struct wp_result *res, struct err *e)
{
	CFMutableDictionaryRef root = NULL;
	CFPropertyListRef pl;
	CFDataRef raw = NULL, config = NULL, options;
	struct buf out = {0};
	int rc = -1;

	if (read_file(store, &raw, e) != 0)
		return -1;
	pl = CFPropertyListCreateWithData(NULL, raw, kCFPropertyListMutableContainers, NULL, NULL);
	if (!pl || CFGetTypeID(pl) != CFDictionaryGetTypeID()) {
		if (pl)
			CFRelease(pl);
		errorf(e, ERR_FAIL, "decoding the wallpaper store failed");
		goto out;
	}
	root = (CFMutableDictionaryRef)pl;

	if (check_round_trip(root, e) != 0)
		goto out;

	config = image_configuration(abs_path);
	if (!config) {
		errorf(e, ERR_FAIL, "encoding the image configuration failed");
		goto out;
	}

	/* AllSpacesAndDisplays is what the Wallpaper settings pane calls "Show
	 * on all spaces". SystemDefault is what a newly created Space
	 * inherits. Both have to carry the image for the choice to survive.
	 *
	 * Keep the placement and fill colour from whichever entry still has
	 * them, so a rebuilt entry does not silently reset the user's choice. */
	options = existing_option_values(root);
	if (options)
		CFRetain(options);
	apply_image(root, "AllSpacesAndDisplays", config, options);
	apply_image(root, "SystemDefault", config, options);
	if (options)
		CFRelease(options);

	/* Per-Space and per-display overrides take precedence over
	 * AllSpacesAndDisplays, so leaving them in place is exactly what makes
	 * a wallpaper change land on the current Space only. */
	set_owned(root, "Spaces", new_dict());
	set_owned(root, "Displays", new_dict());

	if (backup_once(store, raw, e) != 0 || write_store(store, root, e) != 0)
		goto out;

	snprintf(res->backend, sizeof res->backend, "macOS wallpaper store");
	wp_note(res, "desktop set on all spaces and all displays");
	/* There is no separate lock screen image on macOS. Since macOS 14 the
	 * Lock Screen shows the desktop picture, so setting one sets the
	 * other. */
	wp_note(res, "lock screen follows the desktop picture on macOS");

	/* WallpaperAgent caches the store; it re-reads it on relaunch and
	 * launchd restarts it immediately. */
	{
		char *const argv[] = {"killall", AGENT_PROCESS, NULL};
		int status = run_cmd(argv, &out);

		if (status != 0)
			wp_note(res, "could not restart %s (%s); log out and back in if the "
				"wallpaper does not change", AGENT_PROCESS,
				out.data ? trim_space(out.data) : "killall failed");
	}
	rc = 0;
out:
	buf_free(&out);
	if (config)
		CFRelease(config);
	if (root)
		CFRelease(root);
	CFRelease(raw);
	return rc;
}

/*
 * set_via_applescript is the fallback for macOS versions without the
 * wallpaper store, or a store this code does not understand.
 *
 * System Events only writes the active Space of each display, and on macOS 26
 * and later doing so makes macOS create per-Space entries, which turns "Show
 * on all spaces" off.
 */
static int set_via_applescript(const char *abs_path, struct wp_result *res,
			       struct err *e)
{
	struct buf script = {0}, out = {0};
	const char *p;
	int status;

	buf_puts(&script, "tell application \"System Events\" to tell every desktop "
			  "to set picture to POSIX file \"");
	for (p = abs_path; *p; p++) {
		if (*p == '"' || *p == '\\')
			buf_puts(&script, "\\");
		buf_append(&script, p, 1);
	}
	buf_puts(&script, "\"");
	{
		char *const argv[] = {"osascript", "-e", script.data, NULL};

		status = run_cmd(argv, &out);
	}
	if (status != 0) {
		errorf(e, ERR_FAIL, "osascript: %s", out.data ? trim_space(out.data) : "failed");
		buf_free(&script);
		buf_free(&out);
		return -1;
	}
	buf_free(&script);
	buf_free(&out);
	snprintf(res->backend, sizeof res->backend, "macOS AppleScript");
	wp_note(res, "desktop set on the current space of each display only");
	wp_note(res, "lock screen follows the desktop picture on macOS");
	return 0;
}

int wallpaper_set(const char *abs_path, struct wp_result *res, struct err *e)
{
	const char *home = getenv("HOME");
	struct err store_err = {0}, script_err = {0};
	char *store;
	int rc;

	memset(res, 0, sizeof *res);
	if (!home || !*home)
		return errorf(e, ERR_FAIL, "HOME is not set");
	store = xasprintf("%s/%s", home, STORE_REL_PATH);
	rc = set_via_store(store, abs_path, res, &store_err);
	free(store);
	if (rc == 0)
		return 0;

	/* The store is missing, malformed, or shaped in a way this code does
	 * not recognise. AppleScript still works; it just cannot reach other
	 * Spaces. */
	memset(res, 0, sizeof *res);
	if (set_via_applescript(abs_path, res, &script_err) != 0)
		return errorf(e, ERR_FAIL, "%s (AppleScript fallback also failed: %s)",
			      store_err.msg, script_err.msg);
	wp_note(res, "fell back to AppleScript: %s", store_err.msg);
	return 0;
}
