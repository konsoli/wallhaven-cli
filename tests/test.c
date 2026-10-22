/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * The test suite. It needs no network, no API key and no desktop session:
 * the HTTP paths run against a throwaway server on 127.0.0.1 and the Linux
 * backends are exercised through a fake environment.
 */
#include <arpa/inet.h>
#include <curl/curl.h>
#include <dirent.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"
#include "download.h"
#include "wallhaven.h"
#include "wallpaper.h"

#ifdef __APPLE__
#include "wallpaper_darwin.h"
#endif

static int failures, checks;

#define CHECK(cond, ...)                                                      \
	do {                                                                  \
		checks++;                                                     \
		if (!(cond)) {                                                \
			failures++;                                           \
			fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);  \
			fprintf(stderr, __VA_ARGS__);                         \
			fputc('\n', stderr);                                  \
		}                                                             \
	} while (0)

static int contains(const char *s, const char *sub)
{
	return s && strstr(s, sub) != NULL;
}

/* --- a throwaway HTTP server ------------------------------------------- */

static const char body_ok[] = "not really a jpeg, but the right number of bytes";
static pid_t server_pid;
static char server[64];

static void respond(int fd, const char *path)
{
	const char *status = "200 OK", *body = body_ok;
	char head[256];

	if (has_prefix(path, "/short/"))
		body = "short";
	else if (has_prefix(path, "/missing/"))
		status = "404 Not Found", body = "gone";
	else if (has_prefix(path, "/api/v1/w/g8d9dl"))
		body = "{\"data\":{\"id\":\"g8d9dl\",\"url\":\"https://wallhaven.cc/w/g8d9dl\","
		       "\"path\":\"https://w.wallhaven.cc/full/g8/wallhaven-g8d9dl.jpg\","
		       "\"uploader\":{\"username\":\"helminuri\"},\"file_size\":48}}";
	else if (has_prefix(path, "/api/v1/w/"))
		status = "404 Not Found", body = "{\"error\":\"Nothing here\"}";
	else if (has_prefix(path, "/api/v1/search"))
		status = "401 Unauthorized", body = "{\"error\":\"Unauthorized\"}";

	snprintf(head, sizeof head,
		 "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		 status, strlen(body));
	(void)!write(fd, head, strlen(head));
	(void)!write(fd, body, strlen(body));
}

static void serve(int ls)
{
	for (;;) {
		char req[4096], path[1024] = "/";
		ssize_t n;
		int fd = accept(ls, NULL, NULL);

		if (fd < 0)
			continue;
		n = read(fd, req, sizeof req - 1);
		if (n > 0) {
			req[n] = '\0';
			sscanf(req, "GET %1023s", path);
			respond(fd, path);
		}
		close(fd);
	}
}

static void start_server(void)
{
	struct sockaddr_in a = {0};
	socklen_t len = sizeof a;
	int ls = socket(AF_INET, SOCK_STREAM, 0);

	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof a) != 0 || listen(ls, 16) != 0 ||
	    getsockname(ls, (struct sockaddr *)&a, &len) != 0) {
		perror("test server");
		exit(1);
	}
	snprintf(server, sizeof server, "http://127.0.0.1:%d", ntohs(a.sin_port));
	server_pid = fork();
	if (server_pid == 0)
		serve(ls);
	close(ls);
}

static void stop_server(void)
{
	kill(server_pid, SIGTERM);
	waitpid(server_pid, NULL, 0);
}

static char *temp_dir(void)
{
	const char *base = getenv("TMPDIR");
	char *t;
	int n;

	if (!base || !*base)
		base = "/tmp";
	/* macOS sets TMPDIR with a trailing slash. */
	n = (int)strlen(base);
	while (n > 1 && base[n - 1] == '/')
		n--;
	t = xasprintf("%.*s/wallhaven-test.XXXXXX", n, base);
	if (!mkdtemp(t)) {
		perror("mkdtemp");
		exit(1);
	}
	return t;
}

static int count_entries(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *ent;
	int n = 0;

	while (d && (ent = readdir(d)))
		if (strcmp(ent->d_name, ".") && strcmp(ent->d_name, ".."))
			n++;
	if (d)
		closedir(d);
	return n;
}

static void remove_tree(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *ent;

	while (d && (ent = readdir(d))) {
		char *p;

		if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
			continue;
		p = xasprintf("%s/%s", dir, ent->d_name);
		unlink(p);
		free(p);
	}
	if (d)
		closedir(d);
	rmdir(dir);
}

/* --- purity and sources ------------------------------------------------- */

static void test_purity(void)
{
	static const struct {
		const char *bits;
		int key, err;
	} cases[] = {
		{"100", 0, 0}, {"110", 0, 0}, {"010", 0, 0}, {"111", 1, 0},
		{"011", 1, 0}, {"001", 1, 0}, {"101", 1, 0}, {"000", 0, 1},
		{"1001", 0, 1}, {"abc", 0, 1}, {"", 0, 1}, {"1", 0, 1}, {"sfw", 0, 1},
	};
	static const char *const labels[][2] = {
		{"100", "sfw"}, {"110", "sfw + sketchy"}, {"111", "sfw + sketchy + nsfw"},
		{"010", "sketchy"}, {"001", "nsfw"}, {"101", "sfw + nsfw"},
	};
	size_t i;

	for (i = 0; i < sizeof cases / sizeof *cases; i++) {
		struct err e = {0};
		int key = -1, rc = purity_validate(cases[i].bits, &key, &e);

		CHECK((rc != 0) == cases[i].err, "purity_validate(%s) rc = %d", cases[i].bits, rc);
		if (rc == 0)
			CHECK(key == cases[i].key, "purity_validate(%s) needs_key = %d", cases[i].bits, key);
		else
			CHECK(e.kind == ERR_USAGE, "purity_validate(%s) is not a usage error", cases[i].bits);
	}
	for (i = 0; i < sizeof labels / sizeof *labels; i++)
		CHECK(strcmp(purity_label(labels[i][0]), labels[i][1]) == 0,
		      "purity_label(%s) = %s", labels[i][0], purity_label(labels[i][0]));
}

static void test_source_params(void)
{
	static const struct {
		struct source s;
		const char *want;
	} cases[] = {
		{{"random", NULL}, "purity=100&sorting=random"},
		{{"latest", NULL}, "order=desc&purity=100&sorting=date_added"},
		{{"toplist", NULL}, "purity=100&sorting=toplist&topRange=1M"},
		{{"hotlist", NULL}, "purity=100&sorting=hot"},
		{{"tag", "2321"}, "purity=100&q=id%3A2321&sorting=random"},
		{{"user", "helminuri"}, "purity=100&q=%40helminuri&sorting=random"},
		{{"user", "@helminuri"}, "purity=100&q=%40helminuri&sorting=random"},
		{{"search", "yosemite sunset"}, "purity=100&q=yosemite+sunset&sorting=random"},
	};
	static const struct source bad[] = {
		{"tag", "pixel art"}, {"tag", ""}, {"user", "@"}, {"user", "  "},
		{"search", "   "}, {"nope", NULL},
	};
	const struct source anime = {"search", "anime woman"};
	struct buf q = {0};
	struct err e = {0};
	size_t i;

	for (i = 0; i < sizeof cases / sizeof *cases; i++) {
		q.len = 0;
		CHECK(source_params(&cases[i].s, PURITY_DEFAULT, &q, &e) == 0, "params(%s): %s",
		      cases[i].s.flag, e.msg);
		CHECK(q.data && strcmp(q.data, cases[i].want) == 0, "params(%s) = %s, want %s",
		      cases[i].s.flag, q.data, cases[i].want);
	}

	q.len = 0;
	source_params(&anime, "111", &q, &e);
	CHECK(contains(q.data, "purity=111"), "purity was not passed through: %s", q.data);

	for (i = 0; i < sizeof bad / sizeof *bad; i++) {
		q.len = 0;
		CHECK(source_params(&bad[i], PURITY_DEFAULT, &q, &e) != 0,
		      "params(%s, \"%s\") accepted bad input", bad[i].flag, bad[i].arg);
	}
	buf_free(&q);

	{
		const struct source id = {"id", "g8d9dl"};
		static const char *const listing[] = {"random", "latest", "toplist", "hotlist",
						      "tag", "user", "search"};

		CHECK(!source_is_listing(&id), "--id must not be treated as a listing source");
		for (i = 0; i < sizeof listing / sizeof *listing; i++) {
			struct source s = {listing[i], NULL};

			CHECK(source_is_listing(&s), "--%s must be a listing source", listing[i]);
		}
	}
}

/* The API returns meta.query as a string for a plain search and as an
 * object for an exact tag search, so the decoder has to tolerate both. */
static void test_resolved_tag(void)
{
	struct search_result r;
	struct err e = {0};

	parse_search("{\"data\":[],\"meta\":{\"total\":1550,\"query\":{\"id\":2321,\"tag\":\"pixel art\"}}}", &r, &e);
	CHECK(r.tag && strcmp(r.tag, "pixel art") == 0, "tag = %s", r.tag);
	CHECK(r.total == 1550, "total = %ld", r.total);
	search_result_free(&r);

	parse_search("{\"data\":[],\"meta\":{\"total\":45,\"query\":\"yosemite sunset\"}}", &r, &e);
	CHECK(r.tag == NULL, "a string query produced a tag");
	search_result_free(&r);

	parse_search("{\"data\":[],\"meta\":{\"total\":0,\"query\":null}}", &r, &e);
	CHECK(r.tag == NULL, "a null query produced a tag");
	search_result_free(&r);

	parse_search("{\"data\":[{\"id\":\"a\",\"path\":\"p\",\"file_size\":12345678901}],"
		     "\"meta\":{\"total\":1,\"last_page\":1,\"seed\":\"Xy7\"}}", &r, &e);
	CHECK(r.n == 1 && strcmp(r.data[0].id, "a") == 0, "data not decoded");
	CHECK(r.n == 1 && r.data[0].file_size == 12345678901LL, "file_size lost precision");
	CHECK(r.seed && strcmp(r.seed, "Xy7") == 0, "seed = %s", r.seed);
	search_result_free(&r);
}

/* --- the command line ---------------------------------------------------- */

struct run {
	char *out, *err;
	int rc;
	struct err e;
};

/* run_cli exercises the command line. Every case here must fail (or print
 * help) before any request is made. */
static struct run run_cli(const char *first, ...)
{
	char *argv[32];
	const char *a;
	struct run r = {0};
	size_t outn, errn;
	FILE *out = open_memstream(&r.out, &outn), *err = open_memstream(&r.err, &errn);
	va_list ap;
	int argc = 0;

	if (first) {
		argv[argc++] = (char *)first;
		va_start(ap, first);
		while ((a = va_arg(ap, const char *)) != NULL)
			argv[argc++] = (char *)a;
		va_end(ap);
	}
	argv[argc] = NULL;
	r.rc = cli_run(argc, argv, out, err, &r.e);
	fclose(out);
	fclose(err);
	return r;
}

static void run_free(struct run *r)
{
	free(r->out);
	free(r->err);
}

static int is_usage(const struct run *r)
{
	return r->rc != 0 && r->e.kind == ERR_USAGE;
}

static void test_help(void)
{
	static const char *const in_help[] = {
		"USAGE", "SOURCE (exactly one)", "--random", "--purity", "EXAMPLES",
		"not affiliated with wallhaven.cc", "WALLHAVEN_API_KEY",
		"100", "110", "111", "010", "011", "001", "101",
		"--latest", "--toplist", "--hotlist", "--id", "--tag", "--user", "--search",
		"--try-set", "--fork", "--dir",
		/* Every source needs a worked example, not just a mention. */
		"wallhaven-cli --id g8d9dl", "wallhaven-cli --tag 2321",
		"wallhaven-cli --user helminuri", "wallhaven-cli --search \"yosemite sunset\"",
		"--dir \"~/Downloads/walls\"",
	};
	struct run none = run_cli(NULL), help = run_cli("--help", NULL), h = run_cli("-h", NULL);
	size_t i;

	CHECK(none.rc == 0, "no arguments: %s", none.e.msg);
	CHECK(help.rc == 0 && h.rc == 0, "--help failed");
	CHECK(strcmp(none.out, help.out) == 0, "no arguments did not print the help");
	CHECK(strcmp(h.out, help.out) == 0, "-h did not print the help");
	for (i = 0; i < sizeof in_help / sizeof *in_help; i++)
		CHECK(contains(help.out, in_help[i]), "help is missing %s", in_help[i]);
	run_free(&none);
	run_free(&help);
	run_free(&h);
}

static void test_version(void)
{
	struct run r = run_cli("--version", NULL);

	CHECK(r.rc == 0 && has_prefix(r.out, "wallhaven-cli "), "version output = %s", r.out);
	run_free(&r);
}

static void test_usage_errors(void)
{
	struct run r;

	r = run_cli("--purity", "110", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--random"), "no source: %s", r.e.msg);
	run_free(&r);

#define MULTI(...)                                                                        \
	do {                                                                              \
		r = run_cli(__VA_ARGS__, NULL);                                           \
		CHECK(is_usage(&r) && contains(r.e.msg, "pick one source"), "%s", r.e.msg); \
		run_free(&r);                                                             \
	} while (0)
	MULTI("--random", "--latest");
	MULTI("--toplist", "--hotlist");
	MULTI("--id", "g8d9dl", "--random");
	MULTI("--tag", "2321", "--search", "sunset");
	MULTI("--user", "helminuri", "--tag", "2321");
	MULTI("--random", "--latest", "--toplist");
#undef MULTI

	{
		static const char *const bad[] = {"000", "1001", "abc", "11", "222", "sfw"};
		size_t i;

		for (i = 0; i < sizeof bad / sizeof *bad; i++) {
			r = run_cli("--random", "--purity", bad[i], NULL);
			CHECK(is_usage(&r), "--purity %s: %s", bad[i], r.e.msg);
			run_free(&r);
		}
	}

	/* Without a key wallhaven answers 200 and silently drops nsfw results,
	 * so the tool has to refuse before it makes the request. */
	{
		static const char *const nsfw[] = {"001", "011", "101", "111"};
		size_t i;

		unsetenv("WALLHAVEN_API_KEY");
		for (i = 0; i < sizeof nsfw / sizeof *nsfw; i++) {
			r = run_cli("--random", "--purity", nsfw[i], NULL);
			CHECK(is_usage(&r) && contains(r.e.msg, "API key"), "--purity %s: %s",
			      nsfw[i], r.e.msg);
			run_free(&r);
		}
	}

	/* --fork keeps no file, so the flags that need one cannot come with it. */
	r = run_cli("--random", "--fork", "--try-set", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--fork"), "--fork --try-set: %s", r.e.msg);
	run_free(&r);
	r = run_cli("--random", "--fork", "--dir", "/tmp/walls", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--fork"), "--fork --dir: %s", r.e.msg);
	run_free(&r);

	/* Downloading is the default, so the flag that used to ask for it is
	 * gone rather than quietly accepted. */
	r = run_cli("--random", "--dl-only", NULL);
	CHECK(is_usage(&r), "--dl-only was accepted");
	run_free(&r);

	r = run_cli("--random", "sunset", NULL);
	CHECK(is_usage(&r), "a stray argument was accepted");
	run_free(&r);

	r = run_cli("--id", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "needs an argument"), "--id: %s", r.e.msg);
	run_free(&r);
}

/* --- downloading --------------------------------------------------------- */

/* The --dir example in the help text is quoted, so the shell never expands
 * the tilde and this code has to. */
static void test_expand_dir(void)
{
	const char *home = getenv("HOME");
	char cwd[PATH_MAX];
	struct err e = {0};
	struct {
		const char *in;
		char *want;
	} cases[6];
	size_t i;

	if (!home || !getcwd(cwd, sizeof cwd))
		return;
	cases[0].in = "~/Downloads/walls", cases[0].want = xasprintf("%s/Downloads/walls", home);
	cases[1].in = "~", cases[1].want = xstrdup(home);
	cases[2].in = "", cases[2].want = xstrdup(cwd);
	cases[3].in = "/tmp/walls", cases[3].want = xstrdup("/tmp/walls");
	cases[4].in = "walls", cases[4].want = xasprintf("%s/walls", cwd);
	/* Only a leading ~ is a home reference; a literal one stays put. */
	cases[5].in = "/tmp/~walls", cases[5].want = xstrdup("/tmp/~walls");

	for (i = 0; i < sizeof cases / sizeof *cases; i++) {
		char *got = expand_dir(cases[i].in, &e);

		CHECK(got && strcmp(got, cases[i].want) == 0, "expand_dir(%s) = %s, want %s",
		      cases[i].in, got, cases[i].want);
		free(got);
		free(cases[i].want);
	}
	{
		char *got = expand_dir("/tmp/a/../b/./c/", &e);

		CHECK(got && strcmp(got, "/tmp/b/c") == 0, "expand_dir did not clean: %s", got);
		free(got);
	}
}

static void test_fetch(void)
{
	char *dir = temp_dir(), *url, *want, *again;
	struct fetch_result res;
	struct err e = {0};
	long long size = (long long)strlen(body_ok);
	FILE *f;
	char got[256] = "";

	url = xasprintf("%s/ok/full/g8/wallhaven-g8d9dl.jpg", server);
	CHECK(download_fetch(url, "test", dir, size, &res, &e) == 0, "fetch: %s", e.msg);
	want = xasprintf("%s/wallhaven-g8d9dl.jpg", dir);
	CHECK(res.path && strcmp(res.path, want) == 0, "path = %s, want %s", res.path, want);
	CHECK(!res.reused, "reused on a first download");
	f = fopen(want, "rb");
	if (f) {
		got[fread(got, 1, sizeof got - 1, f)] = '\0';
		fclose(f);
	}
	CHECK(strcmp(got, body_ok) == 0, "file contents = %s", got);
	free(res.path);

	/* A second run with a matching size must not re-download. The URL now
	 * points at a 404 with the same file name, so a request would fail. */
	again = xasprintf("%s/missing/wallhaven-g8d9dl.jpg", server);
	CHECK(download_fetch(again, "test", dir, size, &res, &e) == 0, "second fetch: %s", e.msg);
	CHECK(res.reused, "reused = 0 when the file was already present");
	free(res.path);
	free(again);
	free(url);
	free(want);
	remove_tree(dir);
	free(dir);

	/* A truncated response must not leave a partial image behind for the
	 * wallpaper setter to pick up. */
	dir = temp_dir();
	url = xasprintf("%s/short/wallhaven-x.jpg", server);
	CHECK(download_fetch(url, "test", dir, 9999, &res, &e) != 0, "a truncated body was accepted");
	CHECK(count_entries(dir) == 0, "%d leftover files", count_entries(dir));
	free(url);

	url = xasprintf("%s/missing/wallhaven-x.jpg", server);
	CHECK(download_fetch(url, "test", dir, 0, &res, &e) != 0, "a 404 was accepted");
	CHECK(contains(e.msg, "404"), "404 error = %s", e.msg);
	CHECK(count_entries(dir) == 0, "%d leftover files after a 404", count_entries(dir));
	free(url);

	/* A missing --dir is created, parents included. */
	{
		char *nested = xasprintf("%s/a", dir), *deeper = xasprintf("%s/a/b", dir);

		url = xasprintf("%s/ok/wallhaven-y.jpg", server);
		CHECK(download_fetch(url, "test", deeper, 0, &res, &e) == 0, "nested dir: %s", e.msg);
		if (res.path)
			unlink(res.path);
		free(res.path);
		rmdir(deeper);
		rmdir(nested);
		free(nested);
		free(deeper);
		free(url);
	}
	remove_tree(dir);
	free(dir);
}

/* --fork pipes the image, so the bytes have to arrive unchanged; a short or
 * failed download has to fail loudly, and a failed one must write nothing. */
static void test_stream(void)
{
	char *out = NULL, *url;
	size_t n = 0;
	struct err e = {0};
	FILE *f;

	url = xasprintf("%s/ok/wallhaven-g8d9dl.jpg", server);
	f = open_memstream(&out, &n);
	CHECK(download_stream(url, "test", f, (long long)strlen(body_ok), &e) == 0, "stream: %s", e.msg);
	fclose(f);
	CHECK(n == strlen(body_ok) && memcmp(out, body_ok, n) == 0, "streamed %zu bytes", n);
	free(out);
	free(url);

	url = xasprintf("%s/short/wallhaven-x.jpg", server);
	f = open_memstream(&out, &n);
	CHECK(download_stream(url, "test", f, 9999, &e) != 0, "a truncated stream was accepted");
	fclose(f);
	free(out);
	free(url);

	url = xasprintf("%s/missing/wallhaven-x.jpg", server);
	f = open_memstream(&out, &n);
	CHECK(download_stream(url, "test", f, 0, &e) != 0, "a 404 stream was accepted");
	fclose(f);
	CHECK(n == 0, "wrote %zu bytes for a failed request", n);
	free(out);
	free(url);
}

static void test_api(void)
{
	const char *saved = wh_base_url;
	struct wh_client c = {NULL, "test"};
	struct search_result r;
	struct wallpaper w;
	struct err e = {0};
	char *base = xasprintf("%s/api/v1", server);

	wh_base_url = base;
	CHECK(wh_by_id(&c, "g8d9dl", &w, &e) == 0, "by_id: %s", e.msg);
	CHECK(w.uploader && strcmp(w.uploader, "helminuri") == 0, "uploader = %s", w.uploader);
	CHECK(w.file_size == 48, "file_size = %lld", w.file_size);
	wallpaper_free(&w);

	CHECK(wh_by_id(&c, "nope", &w, &e) != 0 && contains(e.msg, "no such wallpaper"),
	      "by_id 404: %s", e.msg);
	CHECK(wh_search(&c, "q=x", &r, &e) != 0 && contains(e.msg, "API key"),
	      "search 401: %s", e.msg);
	wh_base_url = saved;
	free(base);
}

/* --- Linux desktop detection --------------------------------------------- */

static const char *const *fake_env;

/* fake_getenv reads fake_env, a NULL-terminated list of name, value pairs.
 * Every case is a live graphical session unless it names a display variable
 * of its own, so DISPLAY is filled in by default. */
static const char *fake_getenv(const char *name)
{
	const char *const *p;
	int has_display = 0;

	for (p = fake_env; *p; p += 2)
		if (!strcmp(p[0], "DISPLAY") || !strcmp(p[0], "WAYLAND_DISPLAY"))
			has_display = 1;
	for (p = fake_env; *p; p += 2)
		if (!strcmp(p[0], name))
			return p[1];
	if (!strcmp(name, "DISPLAY") && !has_display)
		return ":0";
	return NULL;
}

static const char *headless_getenv(const char *name)
{
	return !strcmp(name, "XDG_CURRENT_DESKTOP") ? "GNOME" : NULL;
}

static const char *only_installed;
static int has_all(const char *n) { (void)n; return 1; }
static int has_none(const char *n) { (void)n; return 0; }
static int has_only(const char *n) { return !strcmp(n, only_installed); }

#define WALL "/home/pme/Pictures/wallhaven-g8d9dl.jpg"
#define WALL_URI "file://" WALL

static int detect_with(const char *const *env, has_fn has, struct backend *b, struct err *e)
{
	fake_env = env;
	return linux_detect(WALL, fake_getenv, has, b, e);
}

/* argv_is compares one command to a NULL-terminated expected argv. */
static int argv_is(const struct command *c, const char *const *want)
{
	int i;

	for (i = 0; want[i] || c->argv[i]; i++)
		if (!want[i] || !c->argv[i] || strcmp(want[i], c->argv[i]))
			return 0;
	return 1;
}

static void test_detect_names(void)
{
	static const struct {
		const char *env[6];
		const char *want;
	} cases[] = {
		{{"XDG_CURRENT_DESKTOP", "ubuntu:GNOME", NULL}, "GNOME (gsettings)"},
		{{"XDG_CURRENT_DESKTOP", "GNOME", NULL}, "GNOME (gsettings)"},
		{{"DESKTOP_SESSION", "gnome-xorg", NULL}, "GNOME (gsettings)"},
		{{"XDG_CURRENT_DESKTOP", "Budgie:GNOME", NULL}, "GNOME (gsettings)"},
		{{"XDG_CURRENT_DESKTOP", "KDE", NULL}, "KDE Plasma"},
		{{"XDG_CURRENT_DESKTOP", "KDE", "WAYLAND_DISPLAY", "wayland-0", NULL}, "KDE Plasma"},
		{{"XDG_CURRENT_DESKTOP", "X-Cinnamon", NULL}, "Cinnamon (gsettings)"},
		{{"XDG_CURRENT_DESKTOP", "MATE", NULL}, "MATE (gsettings)"},
		{{"XDG_CURRENT_DESKTOP", "LXQt", NULL}, "LXQt (pcmanfm-qt)"},
		/* A compositor sets XDG_CURRENT_DESKTOP too, so its own marker
		 * has to win. */
		{{"SWAYSOCK", "/run/user/1000/sway-ipc.sock", "XDG_CURRENT_DESKTOP", "sway", NULL}, "Sway (swaymsg)"},
		{{"HYPRLAND_INSTANCE_SIGNATURE", "abc123", "XDG_CURRENT_DESKTOP", "Hyprland", NULL}, "Hyprland (hyprpaper)"},
		{{NULL}, "feh"},
	};
	size_t i;

	for (i = 0; i < sizeof cases / sizeof *cases; i++) {
		struct backend b;
		struct err e = {0};

		CHECK(detect_with(cases[i].env, has_all, &b, &e) == 0, "detect %s: %s", cases[i].want, e.msg);
		CHECK(b.name && !strcmp(b.name, cases[i].want), "backend = %s, want %s", b.name, cases[i].want);
		backend_free(&b);
	}
}

static void test_detect_argv(void)
{
	static const char *const gnome_env[] = {"XDG_CURRENT_DESKTOP", "GNOME", NULL};
	static const char *const gnome[][8] = {
		{"gsettings", "set", "org.gnome.desktop.background", "picture-uri", WALL_URI, NULL},
		{"gsettings", "set", "org.gnome.desktop.background", "picture-uri-dark", WALL_URI, NULL},
		{"gsettings", "set", "org.gnome.desktop.background", "picture-options", "zoom", NULL},
		{"gsettings", "set", "org.gnome.desktop.screensaver", "picture-uri", WALL_URI, NULL},
		{"gsettings", "set", "org.gnome.desktop.screensaver", "picture-options", "zoom", NULL},
	};
	static const char *const mate_env[] = {"XDG_CURRENT_DESKTOP", "MATE", NULL};
	static const char *const mate[][8] = {
		{"gsettings", "set", "org.mate.desktop.background", "picture-filename", WALL, NULL},
		{"gsettings", "set", "org.mate.desktop.background", "picture-options", "zoom", NULL},
		{"gsettings", "set", "org.mate.desktop.screensaver", "picture-uri", WALL_URI, NULL},
	};
	static const char *const kde_env[] = {"XDG_CURRENT_DESKTOP", "KDE", NULL};
	static const char *const kde[][16] = {
		{"plasma-apply-wallpaperimage", WALL, NULL},
		{"kwriteconfig6", "--file", "kscreenlockerrc", "--group", "Greeter", "--group",
		 "Wallpaper", "--group", "org.kde.image", "--group", "General", "--key", "Image",
		 WALL_URI, NULL},
	};
	static const char *const sway_env[] = {"SWAYSOCK", "/run/sway", NULL};
	static const char *const sway[] = {"swaymsg", "output", "*", "bg", WALL, "fill", NULL};
	static const char *const hypr_env[] = {"HYPRLAND_INSTANCE_SIGNATURE", "sig", NULL};
	static const char *const hypr[] = {"hyprctl", "hyprpaper", "reload", "," WALL, NULL};
	struct backend b;
	struct err e = {0};
	int i;

	detect_with(gnome_env, has_all, &b, &e);
	CHECK(b.ncmds == 5, "gnome: %d commands", b.ncmds);
	for (i = 0; i < b.ncmds && i < 5; i++)
		CHECK(argv_is(&b.cmds[i], gnome[i]), "gnome command %d differs", i);
	backend_free(&b);

	detect_with(mate_env, has_all, &b, &e);
	CHECK(b.ncmds == 3, "mate: %d commands", b.ncmds);
	for (i = 0; i < b.ncmds && i < 3; i++)
		CHECK(argv_is(&b.cmds[i], mate[i]), "mate command %d differs", i);
	backend_free(&b);

	detect_with(kde_env, has_all, &b, &e);
	CHECK(b.ncmds == 2, "kde: %d commands", b.ncmds);
	for (i = 0; i < b.ncmds && i < 2; i++)
		CHECK(argv_is(&b.cmds[i], kde[i]), "kde command %d differs", i);
	backend_free(&b);

	detect_with(sway_env, has_all, &b, &e);
	CHECK(b.ncmds == 1 && argv_is(&b.cmds[0], sway), "sway command differs");
	backend_free(&b);

	detect_with(hypr_env, has_all, &b, &e);
	CHECK(b.ncmds == 1 && argv_is(&b.cmds[0], hypr), "hyprland command differs");
	backend_free(&b);

	/* Plasma 5 systems only have kwriteconfig5. */
	only_installed = "kwriteconfig5";
	detect_with(kde_env, has_only, &b, &e);
	CHECK(b.ncmds == 2 && !strcmp(b.cmds[1].argv[0], "kwriteconfig5"),
	      "lock screen command = %s", b.ncmds == 2 ? b.cmds[1].argv[0] : "?");
	backend_free(&b);
}

static void test_detect_fallbacks(void)
{
	static const char *const none[] = {NULL};
	static const char *const setters[] = {"feh", "xwallpaper", "nitrogen"};
	struct backend b;
	struct err e = {0};
	size_t i;

	for (i = 0; i < 3; i++) {
		only_installed = setters[i];
		CHECK(detect_with(none, has_only, &b, &e) == 0, "only %s: %s", setters[i], e.msg);
		CHECK(b.name && !strcmp(b.name, setters[i]), "backend = %s, want %s", b.name, setters[i]);
		backend_free(&b);
	}

	CHECK(detect_with(none, has_none, &b, &e) != 0 && e.kind == ERR_UNSUPPORTED,
	      "nothing installed: kind %d", e.kind);
	for (i = 0; i < 3; i++)
		CHECK(contains(e.msg, setters[i]), "error does not name %s: %s", setters[i], e.msg);

	/* An ssh or cron environment can still carry XDG_CURRENT_DESKTOP from
	 * a login shell, so the display check has to come before detection. */
	e = (struct err){0};
	CHECK(linux_detect(WALL, headless_getenv, has_all, &b, &e) != 0 &&
	      e.kind == ERR_UNSUPPORTED && contains(e.msg, "DISPLAY"),
	      "headless: %s", e.msg);
}

/* A path with spaces must survive: nothing goes through a shell, and file
 * URIs are percent-encoded. */
static void test_spaces_in_path(void)
{
	static const char *const gnome_env[] = {"XDG_CURRENT_DESKTOP", "GNOME", NULL};
	static const char *const sway_env[] = {"SWAYSOCK", "/run/sway", NULL};
	const char *p = "/home/pme/My Walls/wallhaven-g8d9dl.jpg";
	struct backend b;
	struct err e = {0};

	fake_env = gnome_env;
	linux_detect(p, fake_getenv, has_all, &b, &e);
	CHECK(b.ncmds > 0 && !strcmp(b.cmds[0].argv[4], "file:///home/pme/My%20Walls/wallhaven-g8d9dl.jpg"),
	      "file URI = %s", b.ncmds ? b.cmds[0].argv[4] : "?");
	backend_free(&b);

	fake_env = sway_env;
	linux_detect(p, fake_getenv, has_all, &b, &e);
	CHECK(b.ncmds > 0 && !strcmp(b.cmds[0].argv[4], p), "swaymsg path = %s",
	      b.ncmds ? b.cmds[0].argv[4] : "?");
	backend_free(&b);
}

/* --- macOS store ---------------------------------------------------------- */

#ifdef __APPLE__
static CFStringRef cfs(const char *s)
{
	return CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
}

static CFTypeRef at(CFTypeRef d, const char *key)
{
	CFStringRef k;
	CFTypeRef v;

	if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID())
		return NULL;
	k = cfs(key);
	v = CFDictionaryGetValue(d, k);
	CFRelease(k);
	return v;
}

static void put(CFMutableDictionaryRef d, const char *key, CFTypeRef v)
{
	CFStringRef k = cfs(key);

	CFDictionarySetValue(d, k, v);
	CFRelease(k);
	CFRelease(v);
}

static CFMutableDictionaryRef dict(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
					 &kCFTypeDictionaryValueCallBacks);
}

static int string_is(CFTypeRef v, const char *want)
{
	char got[1024];

	return v && CFGetTypeID(v) == CFStringGetTypeID() &&
	       CFStringGetCString(v, got, sizeof got, kCFStringEncodingUTF8) && !strcmp(got, want);
}

static CFTypeRef config_url(CFDataRef config)
{
	CFPropertyListRef cfg = CFPropertyListCreateWithData(NULL, config, 0, NULL, NULL);
	CFTypeRef url = at(at(cfg, "url"), "relative");

	if (url)
		CFRetain(url);
	if (cfg)
		CFRelease(cfg);
	return url;
}

/* A store whose desktop entry macOS has removed must be rebuilt, not
 * skipped. After the AppleScript fallback runs, macOS rewrites
 * AllSpacesAndDisplays with no Desktop key at all and a Type of "idle". */
static void test_apply_image_rebuilds_missing_desktop(void)
{
	static const char *const keys[] = {"AllSpacesAndDisplays", "SystemDefault"};
	CFMutableDictionaryRef root = dict(), all = dict(), idle = dict(), sys = dict(),
			       desktop = dict(), content = dict(), old = dict();
	CFDataRef options = CFDataCreate(NULL, (const UInt8 *)"encoded-option-values", 21), config;
	CFTypeRef choices = NULL;
	struct err e = {0};
	size_t i;

	put(idle, "Content", dict());
	put(all, "Type", cfs("idle"));
	put(all, "Idle", idle);
	put(old, "Provider", cfs("old"));
	{
		const void *one[] = {old};

		put(content, "Choices", CFArrayCreate(NULL, one, 1, &kCFTypeArrayCallBacks));
	}
	CFRelease(old);
	CFRetain(options);
	put(content, "EncodedOptionValues", options);
	put(desktop, "Content", content);
	put(sys, "Type", cfs("individual"));
	put(sys, "Desktop", desktop);
	put(root, "AllSpacesAndDisplays", all);
	put(root, "SystemDefault", sys);

	config = image_configuration("/Users/pme/Pictures/wallhaven-g8d9dl.jpg");
	CHECK(existing_option_values(root) && CFEqual(existing_option_values(root), options),
	      "existing_option_values did not find the SystemDefault options");
	for (i = 0; i < 2; i++)
		apply_image(root, keys[i], config, options);

	for (i = 0; i < 2; i++) {
		CFTypeRef section = at(root, keys[i]), d = at(section, "Desktop"), c = at(d, "Content");
		CFTypeRef ev = at(c, "EncodedOptionValues"), choice, url;

		CHECK(string_is(at(section, "Type"), "individual"), "%s Type is not individual", keys[i]);
		CHECK(d != NULL, "%s has no Desktop entry", keys[i]);
		CHECK(ev && CFEqual(ev, options), "%s lost the user's placement options", keys[i]);
		choices = at(c, "Choices");
		CHECK(choices && CFArrayGetCount(choices) == 1, "%s does not have one choice", keys[i]);
		if (!choices || CFArrayGetCount(choices) != 1)
			continue;
		choice = CFArrayGetValueAtIndex(choices, 0);
		CHECK(string_is(at(choice, "Provider"), IMAGE_PROVIDER), "%s Provider is wrong", keys[i]);
		url = config_url(at(choice, "Configuration"));
		CHECK(string_is(url, "file:///Users/pme/Pictures/wallhaven-g8d9dl.jpg"), "%s image URL is wrong", keys[i]);
		if (url)
			CFRelease(url);
	}
	/* The Idle entry, which is the screen saver, must survive untouched. */
	CHECK(at(at(root, "AllSpacesAndDisplays"), "Idle") != NULL, "the screen saver entry was dropped");
	CHECK(check_round_trip(root, &e) == 0, "round trip: %s", e.msg);

	CFRelease(config);
	CFRelease(options);
	CFRelease(root);
}

/* Paths with spaces have to be percent-encoded in the file URL. */
static void test_image_configuration_encodes_path(void)
{
	CFDataRef config = image_configuration("/Users/pme/My Walls/wallhaven-g8d9dl.jpg");
	CFPropertyListRef cfg = CFPropertyListCreateWithData(NULL, config, 0, NULL, NULL);
	CFTypeRef url = config_url(config);

	CHECK(string_is(at(cfg, "type"), "imageFile"), "type is not imageFile");
	CHECK(string_is(url, "file:///Users/pme/My%20Walls/wallhaven-g8d9dl.jpg"), "url is not encoded");
	if (url)
		CFRelease(url);
	CFRelease(cfg);
	CFRelease(config);
}
#endif

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	curl_global_init(CURL_GLOBAL_DEFAULT);
	start_server();

	test_purity();
	test_source_params();
	test_resolved_tag();
	test_help();
	test_version();
	test_usage_errors();
	test_expand_dir();
	test_fetch();
	test_stream();
	test_api();
	test_detect_names();
	test_detect_argv();
	test_detect_fallbacks();
	test_spaces_in_path();
#ifdef __APPLE__
	test_apply_image_rebuilds_missing_desktop();
	test_image_configuration_encodes_path();
#endif

	stop_server();
	curl_global_cleanup();
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
