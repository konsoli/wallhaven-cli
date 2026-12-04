/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "wallhaven.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "http.h"

const char *wh_base_url = "https://wallhaven.cc/api/v1";

#define API_TIMEOUT_SECS 30L

/* MAX_RANDOM_PAGE caps how deep a random pick will reach. The API documents
 * pagination as "not actually infinite", and deep pages of a 500k-result
 * random listing add nothing over shallow ones. */
#define MAX_RANDOM_PAGE 20

static int purity_shape_ok(const char *bits)
{
	return bits && strlen(bits) == 3 && strspn(bits, "01") == 3;
}

int purity_validate(const char *bits, int *needs_key, struct err *e)
{
	if (!purity_shape_ok(bits))
		return errorf(e, ERR_USAGE,
			      "purity must be three bits, [sfw][sketchy][nsfw], "
			      "for example 100 or 111 (got \"%s\")", bits ? bits : "");
	if (strcmp(bits, "000") == 0)
		return errorf(e, ERR_USAGE,
			      "purity 000 excludes everything; turn on at least one "
			      "of sfw, sketchy or nsfw");
	*needs_key = bits[2] == '1';
	return 0;
}

const char *purity_label(const char *bits)
{
	static const char *const names[3] = {"sfw", "sketchy", "nsfw"};
	static char out[64];
	int i;

	if (!purity_shape_ok(bits))
		return bits ? bits : "";
	out[0] = '\0';
	for (i = 0; i < 3; i++) {
		if (bits[i] != '1')
			continue;
		if (out[0])
			strcat(out, " + ");
		strcat(out, names[i]);
	}
	return out[0] ? out : "nothing";
}

int source_is_listing(const struct source *s)
{
	return strcmp(s->flag, "id") != 0;
}

/* is_integer accepts what a strict decimal integer parser would: an optional
 * sign, then digits only, within range. */
static int is_integer(const char *s)
{
	char *end;

	if (!*s || !(isdigit((unsigned char)*s) || *s == '+' || *s == '-'))
		return 0;
	errno = 0;
	(void)strtoll(s, &end, 10);
	return errno == 0 && *end == '\0' && isdigit((unsigned char)end[-1]);
}

/* param appends key=value to q, which must be built in sorted key order. */
static void param(struct buf *q, const char *key, const char *value)
{
	if (q->len)
		buf_puts(q, "&");
	query_escape(q, key);
	buf_puts(q, "=");
	query_escape(q, value);
}

static int is_blank(const char *s)
{
	for (; *s; s++)
		if (!isspace((unsigned char)*s))
			return 0;
	return 1;
}

int source_params(const struct source *s, const char *purity, struct buf *q,
		  struct err *e)
{
	const char *arg = s->arg ? s->arg : "";

	if (strcmp(s->flag, "random") == 0) {
		param(q, "purity", purity);
		param(q, "sorting", "random");
	} else if (strcmp(s->flag, "latest") == 0) {
		param(q, "order", "desc");
		param(q, "purity", purity);
		param(q, "sorting", "date_added");
	} else if (strcmp(s->flag, "toplist") == 0) {
		param(q, "purity", purity);
		param(q, "sorting", "toplist");
		param(q, "topRange", "1M");
	} else if (strcmp(s->flag, "hotlist") == 0) {
		/* Undocumented in the API parameter table but supported by the
		 * endpoint, and the only way to reach wallhaven.cc/hot. */
		param(q, "purity", purity);
		param(q, "sorting", "hot");
	} else if (strcmp(s->flag, "tag") == 0) {
		char *v;

		if (!is_integer(arg))
			return errorf(e, ERR_USAGE,
				      "--tag takes a numeric tag id, for example 2321 "
				      "for #pixel art (got \"%s\")", arg);
		v = xasprintf("id:%s", arg);
		param(q, "purity", purity);
		param(q, "q", v);
		param(q, "sorting", "random");
		free(v);
	} else if (strcmp(s->flag, "user") == 0) {
		char *name = xstrdup(arg), *start = name, *v;

		while (isspace((unsigned char)*start))
			start++;
		trim_space(start);
		if (*start == '@')
			start++;
		if (!*start) {
			free(name);
			return errorf(e, ERR_USAGE,
				      "--user takes a wallhaven username, for example helminuri");
		}
		v = xasprintf("@%s", start);
		param(q, "purity", purity);
		param(q, "q", v);
		param(q, "sorting", "random");
		free(v);
		free(name);
	} else if (strcmp(s->flag, "search") == 0) {
		if (is_blank(arg))
			return errorf(e, ERR_USAGE,
				      "--search takes a phrase, for example \"yosemite sunset\"");
		param(q, "purity", purity);
		param(q, "q", arg);
		param(q, "sorting", "random");
	} else {
		return errorf(e, ERR_USAGE, "unknown source \"%s\"", s->flag);
	}
	return 0;
}

/* no_results explains an empty listing in terms of the flag the user typed. */
static int no_results(const struct source *s, const char *purity, struct err *e)
{
	const char *arg = s->arg ? s->arg : "";

	if (strcmp(s->flag, "user") == 0)
		return errorf(e, ERR_FAIL, "no uploads found for user \"%s\" at purity %s (%s)",
			      *arg == '@' ? arg + 1 : arg, purity, purity_label(purity));
	if (strcmp(s->flag, "tag") == 0)
		return errorf(e, ERR_FAIL, "no wallpapers found for tag id %s at purity %s (%s)",
			      arg, purity, purity_label(purity));
	if (strcmp(s->flag, "search") == 0)
		return errorf(e, ERR_FAIL, "no wallpapers found for \"%s\" at purity %s (%s)",
			      arg, purity, purity_label(purity));
	return errorf(e, ERR_FAIL, "wallhaven returned no wallpapers for --%s at purity %s (%s)",
		      s->flag, purity, purity_label(purity));
}

void wallpaper_free(struct wallpaper *w)
{
	free(w->id);
	free(w->url);
	free(w->path);
	free(w->uploader);
	free(w->source);
	free(w->category);
	free(w->resolution);
	free(w->thumb);
	memset(w, 0, sizeof *w);
}

void search_result_free(struct search_result *r)
{
	int i;

	for (i = 0; i < r->n; i++)
		wallpaper_free(&r->data[i]);
	free(r->data);
	free(r->seed);
	free(r->tag);
	memset(r, 0, sizeof *r);
}

static char *dup_string(const cJSON *obj, const char *key)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);

	return cJSON_IsString(v) && v->valuestring ? xstrdup(v->valuestring) : NULL;
}

static double get_number(const cJSON *obj, const char *key)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);

	return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

static void decode_wallpaper(const cJSON *o, struct wallpaper *w)
{
	const cJSON *up = cJSON_GetObjectItemCaseSensitive(o, "uploader");
	const cJSON *th = cJSON_GetObjectItemCaseSensitive(o, "thumbs");

	w->id = dup_string(o, "id");
	w->url = dup_string(o, "url");
	w->path = dup_string(o, "path");
	w->uploader = cJSON_IsObject(up) ? dup_string(up, "username") : NULL;
	w->source = dup_string(o, "source");
	w->category = dup_string(o, "category");
	w->resolution = dup_string(o, "resolution");
	w->thumb = cJSON_IsObject(th) ? dup_string(th, "small") : NULL;
	w->file_size = (long long)get_number(o, "file_size");
}

int parse_search(const char *json, struct search_result *r, struct err *e)
{
	const cJSON *data, *meta, *query, *item;
	cJSON *root;
	int i = 0;

	memset(r, 0, sizeof *r);
	root = cJSON_Parse(json);
	if (!root || !cJSON_IsObject(root)) {
		cJSON_Delete(root);
		return errorf(e, ERR_FAIL, "decoding wallhaven response: not a JSON object");
	}
	data = cJSON_GetObjectItemCaseSensitive(root, "data");
	if (cJSON_IsArray(data)) {
		r->data = xmalloc(sizeof *r->data * (size_t)cJSON_GetArraySize(data));
		cJSON_ArrayForEach(item, data) {
			if (!cJSON_IsObject(item))
				continue;
			decode_wallpaper(item, &r->data[i++]);
		}
		r->n = i;
	}
	meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
	if (cJSON_IsObject(meta)) {
		r->total = (long)get_number(meta, "total");
		r->last_page = (long)get_number(meta, "last_page");
		r->seed = dup_string(meta, "seed");
		query = cJSON_GetObjectItemCaseSensitive(meta, "query");
		if (cJSON_IsObject(query)) {
			r->tag = dup_string(query, "tag");
			if (r->tag && !*r->tag) {
				free(r->tag);
				r->tag = NULL;
			}
		}
	}
	cJSON_Delete(root);
	return 0;
}

char *wh_user_agent(const struct wh_client *c)
{
	return xasprintf("wallhaven-cli/%s (+https://github.com/konsoli/wallhaven-cli)",
			 c->version && *c->version ? c->version : "dev");
}

/*
 * api_get performs a GET against the API and returns the body.
 *
 * A 429 is retried once after a short pause; anything past that is reported
 * rather than hammered, since the whole tool needs at most three calls.
 */
static int api_get(const struct wh_client *c, const char *endpoint, const char *query,
		   struct buf *body, struct err *e)
{
	char *url, *ua, *ua_hdr, *key_hdr = NULL;
	const char *headers[4];
	long status = 0;
	int attempt, n = 0, rc = -1;

	url = query && *query ? xasprintf("%s%s?%s", wh_base_url, endpoint, query)
			      : xasprintf("%s%s", wh_base_url, endpoint);
	ua = wh_user_agent(c);
	ua_hdr = xasprintf("User-Agent: %s", ua);
	headers[n++] = ua_hdr;
	headers[n++] = "Accept: application/json";
	/* The key goes in a header rather than the query string so it stays
	 * out of shell history, proxy logs and crash reports. */
	if (c->api_key && *c->api_key) {
		key_hdr = xasprintf("X-API-Key: %s", c->api_key);
		headers[n++] = key_hdr;
	}
	headers[n] = NULL;

	for (attempt = 0;; attempt++) {
		body->len = 0;
		if (body->data)
			body->data[0] = '\0';
		if (http_get(url, headers, API_TIMEOUT_SECS, body, &status, e) != 0) {
			errwrapf(e, "contacting wallhaven");
			break;
		}
		if (status == 200) {
			rc = 0;
			break;
		}
		if (status == 429) {
			if (attempt == 0) {
				sleep(2);
				continue;
			}
			errorf(e, ERR_FAIL, "wallhaven rate limit reached (45 requests/minute)");
			break;
		}
		if (status == 401) {
			errorf(e, ERR_FAIL, "wallhaven rejected the API key");
			break;
		}
		if (status == 404) {
			errorf(e, ERR_FAIL, "wallhaven has no such wallpaper");
			break;
		}
		if (body->len > 512)
			body->data[512] = '\0';
		if (body->data && *trim_space(body->data))
			errorf(e, ERR_FAIL, "wallhaven returned HTTP %ld: %s", status, body->data);
		else
			errorf(e, ERR_FAIL, "wallhaven returned HTTP %ld", status);
		break;
	}
	free(url);
	free(ua);
	free(ua_hdr);
	free(key_hdr);
	return rc;
}

int wh_by_id(const struct wh_client *c, const char *id, struct wallpaper *w,
	     struct err *e)
{
	struct buf endpoint = {0}, body = {0};
	const cJSON *data;
	cJSON *root;
	int rc;

	memset(w, 0, sizeof *w);
	buf_puts(&endpoint, "/w/");
	path_segment_escape(&endpoint, id);
	rc = api_get(c, endpoint.data, NULL, &body, e);
	buf_free(&endpoint);
	if (rc != 0) {
		buf_free(&body);
		return -1;
	}
	root = cJSON_Parse(body.data ? body.data : "");
	buf_free(&body);
	data = cJSON_GetObjectItemCaseSensitive(root, "data");
	if (!cJSON_IsObject(data)) {
		cJSON_Delete(root);
		return errorf(e, ERR_FAIL, "decoding wallhaven response: no wallpaper in it");
	}
	decode_wallpaper(data, w);
	cJSON_Delete(root);
	return 0;
}

int wh_search(const struct wh_client *c, const char *query,
	      struct search_result *r, struct err *e)
{
	struct buf body = {0};
	int rc;

	memset(r, 0, sizeof *r);
	rc = api_get(c, "/search", query, &body, e);
	if (rc == 0)
		rc = parse_search(body.data ? body.data : "", r, e);
	buf_free(&body);
	return rc;
}

/* take moves item i out of r, so freeing r leaves it alone. */
static void take(struct search_result *r, int i, struct wallpaper *w)
{
	*w = r->data[i];
	memset(&r->data[i], 0, sizeof r->data[i]);
}

int wh_pick(const struct wh_client *c, const struct source *s, const char *purity,
	    struct wallpaper *w, char **note, struct err *e)
{
	struct search_result first, deeper;
	struct buf q = {0};
	long last;

	*note = NULL;
	memset(w, 0, sizeof *w);
	if (!source_is_listing(s))
		return wh_by_id(c, s->arg, w, e);

	if (source_params(s, purity, &q, e) != 0) {
		buf_free(&q);
		return -1;
	}
	if (wh_search(c, q.data, &first, e) != 0) {
		buf_free(&q);
		return -1;
	}
	/* Trust meta.total, not meta.query: for a user that exists the API
	 * returns an empty query string, while an unknown username is echoed
	 * back verbatim. */
	if (first.total == 0 || first.n == 0) {
		search_result_free(&first);
		buf_free(&q);
		return no_results(s, purity, e);
	}
	if (first.tag)
		*note = xasprintf("#%s", first.tag);

	if (strcmp(s->flag, "latest") == 0) {
		take(&first, 0, w);
		goto done;
	}

	last = first.last_page < MAX_RANDOM_PAGE ? first.last_page : MAX_RANDOM_PAGE;
	if (last > 1) {
		long page = (long)rand_below((uint32_t)last) + 1;

		if (page > 1) {
			struct err ignored = {0};
			struct buf deep = {0};

			/* A random listing paginates by seed; carrying it forward
			 * keeps the pages consistent with each other. */
			buf_puts(&deep, q.data);
			if (first.seed && *first.seed) {
				buf_puts(&deep, "&seed=");
				query_escape(&deep, first.seed);
			}
			buf_printf(&deep, "&page=%ld", page);
			/* A failed or empty deeper page is not fatal: page 1 is
			 * already in hand and is a perfectly good pool. */
			if (wh_search(c, deep.data, &deeper, &ignored) == 0 && deeper.n > 0) {
				take(&deeper, (int)rand_below((uint32_t)deeper.n), w);
				search_result_free(&deeper);
				buf_free(&deep);
				goto done;
			}
			search_result_free(&deeper);
			buf_free(&deep);
		}
	}
	take(&first, (int)rand_below((uint32_t)first.n), w);

done:
	search_result_free(&first);
	buf_free(&q);
	return 0;
}

int wh_pager_open(struct wh_pager *p, const struct wh_client *c,
		  const struct source *s, const char *purity, struct err *e)
{
	struct buf q = {0};

	memset(p, 0, sizeof *p);
	p->c = c;
	if (!source_is_listing(s))
		return errorf(e, ERR_USAGE, "--%s is a single wallpaper, not a listing to browse",
			      s->flag);
	if (source_params(s, purity, &q, e) != 0) {
		buf_free(&q);
		return -1;
	}
	p->query = q.data;
	if (wh_search(c, p->query, &p->cur, e) != 0) {
		wh_pager_free(p);
		return -1;
	}
	if (p->cur.total == 0 || p->cur.n == 0) {
		wh_pager_free(p);
		return no_results(s, purity, e);
	}
	p->page = 1;
	p->last_page = p->cur.last_page;
	if (p->cur.seed && *p->cur.seed)
		p->seed = xstrdup(p->cur.seed);
	if (p->cur.tag)
		p->tag = xstrdup(p->cur.tag);
	return 0;
}

/* pager_turn replaces the page in hand with the next one. Returns 0 with
 * nothing in hand at the end of the listing. */
static int pager_turn(struct wh_pager *p, struct err *e)
{
	struct buf q = {0};
	int rc;

	search_result_free(&p->cur);
	p->pos = 0;
	if (p->page >= p->last_page)
		return 0;
	buf_puts(&q, p->query);
	if (p->seed) {
		buf_puts(&q, "&seed=");
		query_escape(&q, p->seed);
	}
	buf_printf(&q, "&page=%ld", p->page + 1);
	rc = wh_search(p->c, q.data, &p->cur, e);
	buf_free(&q);
	if (rc != 0)
		return -1;
	p->page++;
	return 0;
}

int wh_pager_next(struct wh_pager *p, struct wallpaper *out, int max, int *n,
		  struct err *e)
{
	*n = 0;
	while (*n < max) {
		if (p->pos >= p->cur.n) {
			if (pager_turn(p, e) != 0) {
				while (*n > 0)
					wallpaper_free(&out[--*n]);
				return -1;
			}
			if (p->cur.n == 0)
				break;
		}
		take(&p->cur, p->pos++, &out[(*n)++]);
	}
	return 0;
}

void wh_pager_free(struct wh_pager *p)
{
	search_result_free(&p->cur);
	free(p->query);
	free(p->seed);
	free(p->tag);
	memset(p, 0, sizeof *p);
}
