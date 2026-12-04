/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * The test suite. It needs no network and no API key: the HTTP paths run
 * against a throwaway server on 127.0.0.1.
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

#include "browse.h"
#include "cli.h"
#include "download.h"
#include "image.h"
#include "kitty.h"
#include "wallhaven.h"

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

/* A real 1x1 red PNG, so the thumbnail path decodes something. */
static const char thumb_png[] =
	"\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52"
	"\x00\x00\x00\x01\x00\x00\x00\x01\x08\x02\x00\x00\x00\x90\x77\x53"
	"\xde\x00\x00\x00\x0c\x49\x44\x41\x54\x78\x9c\x63\xf8\xcf\xc0\x00"
	"\x00\x03\x01\x01\x00\xc9\xfe\x92\xef\x00\x00\x00\x00\x49\x45\x4e"
	"\x44\xae\x42\x60\x82";

/* browse_listing renders a /search page for q=browse: 24 wallpapers on
 * page 1 and 3 on page 2, numbered b01 to b27 across both. Page 2 is only
 * served to a request that carries page 1's seed. */
static char *browse_listing(const char *path)
{
	struct buf b = {0};
	int first = 1, count = 24, i;

	if (contains(path, "page=2")) {
		if (!contains(path, "seed=abc123"))
			return xstrdup("{\"data\":[],\"meta\":{\"total\":0}}");
		first = 25, count = 3;
	}
	buf_puts(&b, "{\"data\":[");
	for (i = first; i < first + count; i++)
		buf_printf(&b, "%s{\"id\":\"b%02d\",\"url\":\"https://wallhaven.cc/w/b%02d\","
			   "\"path\":\"%s/full/wallhaven-b%02d.jpg\",\"resolution\":\"1920x1080\","
			   "\"category\":\"general\",\"thumbs\":{\"small\":\"%s/thumb/b%02d.png\"}}",
			   i > first ? "," : "", i, i, server, i, server, i);
	buf_puts(&b, "],\"meta\":{\"total\":27,\"last_page\":2,\"seed\":\"abc123\"}}");
	return b.data;
}

static void respond(int fd, const char *path)
{
	const char *status = "200 OK", *body = body_ok;
	char head[256], *owned = NULL;
	size_t len = 0;

	if (has_prefix(path, "/thumb/"))
		body = thumb_png, len = sizeof thumb_png - 1;
	else if (has_prefix(path, "/api/v1/search") && contains(path, "q=browse"))
		body = owned = browse_listing(path);
	else if (has_prefix(path, "/short/"))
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

	if (!len)
		len = strlen(body);
	snprintf(head, sizeof head,
		 "HTTP/1.1 %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		 status, len);
	(void)!write(fd, head, strlen(head));
	(void)!write(fd, body, len);
	free(owned);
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
	char *out;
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
	size_t outn;
	FILE *out = open_memstream(&r.out, &outn);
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
	r.rc = cli_run(argc, argv, out, &r.e);
	fclose(out);
	return r;
}

static void run_free(struct run *r)
{
	free(r->out);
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
		"--browse", "--fork", "--dir",
		/* Every source needs a worked example, not just a mention. */
		"wallhaven-cli --id g8d9dl", "wallhaven-cli --tag 2321",
		"wallhaven-cli --user helminuri", "wallhaven-cli --search \"yosemite sunset\"",
		"--dir \"~/Downloads/walls\"",
		"wallhaven-cli --toplist --browse",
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
	r = run_cli("--random", "--fork", "--dir", "/tmp/walls", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--fork"), "--fork --dir: %s", r.e.msg);
	run_free(&r);

	/* Downloading is the default, so the flag that used to ask for it is
	 * gone rather than quietly accepted. */
	r = run_cli("--random", "--dl-only", NULL);
	CHECK(is_usage(&r), "--dl-only was accepted");
	run_free(&r);

	/* Setting the wallpaper is another tool's job. */
	r = run_cli("--random", "--try-set", NULL);
	CHECK(is_usage(&r), "--try-set was accepted");
	run_free(&r);

	/* --browse is interactive and needs a listing to page through. */
	r = run_cli("--toplist", "--browse", "--fork", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--browse"), "--browse --fork: %s", r.e.msg);
	run_free(&r);
	r = run_cli("--toplist", "--browse", "--quiet", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--browse"), "--browse --quiet: %s", r.e.msg);
	run_free(&r);
	r = run_cli("--id", "g8d9dl", "--browse", NULL);
	CHECK(is_usage(&r) && contains(r.e.msg, "--browse"), "--browse --id: %s", r.e.msg);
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

	/* A truncated response must not leave a partial image behind. */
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

/* --- browsing ------------------------------------------------------------ */

static void test_base64(void)
{
	static const struct {
		const char *in, *want;
	} cases[] = {
		{"", ""}, {"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"},
		{"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="}, {"foobar", "Zm9vYmFy"},
	};
	size_t i;

	for (i = 0; i < sizeof cases / sizeof *cases; i++) {
		struct buf b = {0};

		base64_encode(&b, cases[i].in, strlen(cases[i].in));
		CHECK(strcmp(b.data ? b.data : "", cases[i].want) == 0, "base64(%s) = %s",
		      cases[i].in, b.data ? b.data : "");
		buf_free(&b);
	}
}

/* count_chunks checks the protocol's chunking rules on the escape codes in
 * s: payloads of at most 4096 bytes, all but the last a multiple of 4, the
 * full set of keys on the first chunk only, and m=0 on the last alone. */
static int count_chunks(const char *s, int *bad)
{
	const char *p = s;
	int n = 0;

	*bad = 0;
	while ((p = strstr(p, "\033_G")) != NULL) {
		const char *semi = strchr(p, ';'), *end = strstr(p, "\033\\");
		size_t len;
		int more;

		if (!semi || !end || semi > end) {
			(*bad)++;
			break;
		}
		len = (size_t)(end - semi - 1);
		more = semi - p >= 3 && strncmp(semi - 3, "m=1", 3) == 0;
		if (len > KITTY_CHUNK || (more && len % 4) ||
		    (n == 0) != (strncmp(p, "\033_Ga=T,", 7) == 0))
			(*bad)++;
		n++;
		p = end + 2;
		if (!more && strstr(p, "\033_G"))
			(*bad)++;
	}
	return n;
}

static void test_kitty_put(void)
{
	/* 50x50 RGB is 7500 bytes, 10000 in base64: three chunks. */
	unsigned char *rgb = calloc(50 * 50, 3), *px;
	struct buf b = {0};
	struct err e = {0};
	int bad, w, h;

	kitty_put_rgb(&b, rgb, 50, 50, 20, 6);
	CHECK(has_prefix(b.data, "\033_Ga=T,f=24,s=50,v=50,c=20,r=6,C=1,q=2,m=1;"),
	      "first chunk keys: %.60s", b.data);
	CHECK(count_chunks(b.data, &bad) == 3 && bad == 0, "chunks: %d, %d bad",
	      count_chunks(b.data, &bad), bad);
	buf_free(&b);

	kitty_put_rgb(&b, rgb, 1, 1, 4, 2);
	CHECK(strcmp(b.data, "\033_Ga=T,f=24,s=1,v=1,c=4,r=2,C=1,q=2,m=0;AAAA\033\\") == 0,
	      "single chunk: %s", b.data);
	buf_free(&b);
	free(rgb);

	CHECK(image_decode_rgb(thumb_png, sizeof thumb_png - 1, &px, &w, &h, &e) == 0 &&
	      w == 1 && h == 1 && px[0] == 0xff && px[1] == 0 && px[2] == 0,
	      "decode png: %s", e.msg);
	free(px);
	CHECK(image_decode_rgb("not an image", 12, &px, &w, &h, &e) != 0 && !px,
	      "decoding garbage succeeded");
}

static void test_thumbs_parsed(void)
{
	struct search_result r;
	struct err e = {0};

	CHECK(parse_search("{\"data\":[{\"id\":\"x\",\"thumbs\":{\"small\":"
			   "\"https://th.wallhaven.cc/small/x.jpg\"}}]}", &r, &e) == 0,
	      "parse: %s", e.msg);
	CHECK(r.n == 1 && r.data[0].thumb &&
	      strcmp(r.data[0].thumb, "https://th.wallhaven.cc/small/x.jpg") == 0,
	      "thumb = %s", r.n ? r.data[0].thumb : "(none)");
	search_result_free(&r);
}

struct browsed {
	int rc;
	char *out;
	struct wallpaper w;
	struct err e;
};

static struct browsed browse_with(const struct browse_term *t, const char *input)
{
	const struct source s = {"search", "browse"};
	struct wh_client c = {NULL, "test"};
	struct browsed b = {0};
	size_t outn;
	char *note = NULL;
	FILE *in = fmemopen((void *)input, strlen(input), "r");
	FILE *out = open_memstream(&b.out, &outn);

	/* fmemopen of an empty buffer is not portable; /dev/null reads EOF. */
	if (!*input) {
		fclose(in);
		in = fopen("/dev/null", "r");
	}
	b.rc = browse(&c, &s, "100", t, in, out, &b.w, &note, &b.e);
	fclose(in);
	fclose(out);
	free(note);
	return b;
}

static void browsed_free(struct browsed *b)
{
	free(b->out);
	wallpaper_free(&b->w);
}

static int picked(const struct browsed *b, const char *id)
{
	return b->rc == 0 && b->w.id && strcmp(b->w.id, id) == 0;
}

static void test_browse(void)
{
	const struct browse_term text = {0, 0, 80, 24, 0, 0};
	const struct browse_term kitty = {1, 0, 120, 40, 0, 0};
	const char *saved = wh_base_url;
	char *base = xasprintf("%s/api/v1", server);
	struct browsed b;

	wh_base_url = base;

	b = browse_with(&text, "3\n");
	CHECK(picked(&b, "b03"), "pick 3: rc %d id %s %s", b.rc, b.w.id, b.e.msg);
	CHECK(contains(b.out, "1  b01") && contains(b.out, "9  b09") && !contains(b.out, "b10"),
	      "first page:\n%s", b.out);
	browsed_free(&b);

	b = browse_with(&text, "n\n2\n");
	CHECK(picked(&b, "b11"), "next then 2: rc %d id %s", b.rc, b.w.id);
	browsed_free(&b);

	/* The third page straddles wallhaven's pages: b19..b24 from page 1,
	 * b25..b27 from page 2, fetched with page 1's seed. */
	b = browse_with(&text, "n\nn\nn\n9\n");
	CHECK(picked(&b, "b27"), "across pages: rc %d id %s %s", b.rc, b.w.id, b.e.msg);
	CHECK(contains(b.out, "last of them"), "end of listing not reported:\n%s", b.out);
	browsed_free(&b);

	b = browse_with(&text, "x\n10\n1\n");
	CHECK(picked(&b, "b01"), "after bad input: rc %d id %s", b.rc, b.w.id);
	CHECK(contains(b.out, "from 1 to 9"), "bad input not explained:\n%s", b.out);
	browsed_free(&b);

	b = browse_with(&text, "q\n");
	CHECK(b.rc == 1 && !b.w.id, "q: rc %d", b.rc);
	browsed_free(&b);

	b = browse_with(&text, "");
	CHECK(b.rc == 1 && !b.w.id, "EOF: rc %d", b.rc);
	browsed_free(&b);

	b = browse_with(&kitty, "5\n");
	CHECK(picked(&b, "b05"), "kitty pick: rc %d id %s", b.rc, b.w.id);
	CHECK(contains(b.out, "\033_Ga=T,f=24,s=1,v=1,"), "no image drawn:\n%.200s", b.out);
	CHECK(contains(b.out, "5  1920x1080  general"), "no label:\n%.200s", b.out);
	browsed_free(&b);

	wh_base_url = saved;
	free(base);
}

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
	test_base64();
	test_kitty_put();
	test_thumbs_parsed();
	test_browse();

	stop_server();
	curl_global_cleanup();
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
