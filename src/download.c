/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "download.h"

#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "http.h"

static const char *home_dir(void)
{
	const char *home = getenv("HOME");
	struct passwd *pw;

	if (home && *home)
		return home;
	pw = getpwuid(getuid());
	return pw ? pw->pw_dir : NULL;
}

/*
 * clean_path tidies an absolute path lexically: repeated slashes, "." and
 * ".." elements and a trailing slash go. It does not touch the file system,
 * so a directory that does not exist yet still has a well-defined name.
 */
static char *clean_path(const char *in)
{
	char *out = xmalloc(strlen(in) + 2), *seg, *save, *copy = xstrdup(in);
	size_t len = 0;

	out[0] = '\0';
	for (seg = strtok_r(copy, "/", &save); seg; seg = strtok_r(NULL, "/", &save)) {
		if (strcmp(seg, ".") == 0)
			continue;
		if (strcmp(seg, "..") == 0) {
			while (len > 0 && out[len - 1] != '/')
				len--;
			if (len > 0)
				len--;
			out[len] = '\0';
			continue;
		}
		out[len++] = '/';
		strcpy(out + len, seg);
		len += strlen(seg);
	}
	if (len == 0)
		strcpy(out, "/");
	free(copy);
	return out;
}

char *expand_dir(const char *dir, struct err *e)
{
	char cwd[PATH_MAX], *joined, *clean;
	const char *home;

	if (!getcwd(cwd, sizeof cwd)) {
		errorf(e, ERR_FAIL, "finding the current directory: %s", strerror(errno));
		return NULL;
	}
	if (!dir || !*dir)
		return xstrdup(cwd);

	if (strcmp(dir, "~") == 0 || has_prefix(dir, "~/")) {
		home = home_dir();
		if (!home) {
			errorf(e, ERR_FAIL, "expanding ~ in \"%s\": no home directory", dir);
			return NULL;
		}
		joined = xasprintf("%s/%s", home, dir + 1);
	} else if (dir[0] == '/') {
		joined = xstrdup(dir);
	} else {
		joined = xasprintf("%s/%s", cwd, dir);
	}
	clean = clean_path(joined);
	free(joined);
	return clean;
}

static int mkdir_all(const char *path, struct err *e)
{
	char *p = xstrdup(path), *s;
	struct stat st;
	int rc = 0;

	for (s = p + 1; *p && p[1]; s++) {
		if (*s != '/' && *s != '\0')
			continue;
		char c = *s;

		*s = '\0';
		if (stat(p, &st) != 0 && mkdir(p, 0755) != 0 && errno != EEXIST) {
			rc = errorf(e, ERR_FAIL, "creating %s: %s", p, strerror(errno));
			break;
		}
		*s = c;
		if (c == '\0')
			break;
	}
	if (rc == 0 && (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)))
		rc = errorf(e, ERR_FAIL, "creating %s: not a directory", path);
	free(p);
	return rc;
}

/* base_name returns the last element of a URL's path, or NULL. */
static const char *base_name(const char *url)
{
	const char *slash = strrchr(url, '/');
	const char *name = slash ? slash + 1 : url;

	if (!*name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return NULL;
	return name;
}

int download_fetch(const char *src_url, const char *user_agent, const char *dir,
		   long long expected_size, struct fetch_result *res, struct err *e)
{
	char *out_dir, *dest = NULL, *tmp = NULL;
	const char *name;
	long long written = 0;
	struct stat st;
	FILE *f;
	int fd, rc = -1;

	memset(res, 0, sizeof *res);
	out_dir = expand_dir(dir, e);
	if (!out_dir)
		return -1;
	if (mkdir_all(out_dir, e) != 0)
		goto out;

	name = base_name(src_url);
	if (!name) {
		errorf(e, ERR_FAIL, "cannot derive a filename from \"%s\"", src_url);
		goto out;
	}
	dest = strcmp(out_dir, "/") == 0 ? xasprintf("/%s", name)
					 : xasprintf("%s/%s", out_dir, name);

	if (expected_size > 0 && stat(dest, &st) == 0 && st.st_size == expected_size) {
		res->path = dest;
		res->reused = 1;
		dest = NULL;
		rc = 0;
		goto out;
	}

	tmp = xasprintf("%s.XXXXXX.part", dest);
	fd = mkstemps(tmp, 5);
	if (fd < 0) {
		errorf(e, ERR_FAIL, "creating temporary file in %s: %s", out_dir, strerror(errno));
		free(tmp);
		tmp = NULL;
		goto out;
	}
	f = fdopen(fd, "wb");
	if (!f) {
		close(fd);
		errorf(e, ERR_FAIL, "writing %s: %s", tmp, strerror(errno));
		goto out;
	}
	rc = http_download(src_url, user_agent, f, &written, e);
	if (fclose(f) != 0 && rc == 0)
		rc = errorf(e, ERR_FAIL, "writing %s: %s", tmp, strerror(errno));
	if (rc != 0)
		goto out;

	rc = -1;
	if (expected_size > 0 && written != expected_size) {
		errorf(e, ERR_FAIL, "incomplete download: got %lld bytes, expected %lld",
		       written, expected_size);
		goto out;
	}
	if (chmod(tmp, 0644) != 0) {
		errorf(e, ERR_FAIL, "chmod %s: %s", tmp, strerror(errno));
		goto out;
	}
	if (rename(tmp, dest) != 0) {
		errorf(e, ERR_FAIL, "saving to %s: %s", dest, strerror(errno));
		goto out;
	}
	res->path = dest;
	dest = NULL;
	rc = 0;

out:
	if (tmp) {
		unlink(tmp); /* already renamed on success, so this is a no-op */
		free(tmp);
	}
	free(dest);
	free(out_dir);
	return rc;
}

int download_stream(const char *src_url, const char *user_agent, FILE *dst,
		    long long expected_size, struct err *e)
{
	long long written = 0;

	if (http_download(src_url, user_agent, dst, &written, e) != 0)
		return -1;
	if (fflush(dst) != 0)
		return errorf(e, ERR_FAIL, "writing %s to stdout: %s", src_url, strerror(errno));
	if (expected_size > 0 && written != expected_size)
		return errorf(e, ERR_FAIL, "incomplete download: wrote %lld bytes, expected %lld",
			      written, expected_size);
	return 0;
}
