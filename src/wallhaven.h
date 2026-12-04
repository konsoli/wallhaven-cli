/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * A minimal client for the wallhaven.cc API v1.
 *
 * Reference: https://wallhaven.cc/help/api
 */
#ifndef WH_WALLHAVEN_H
#define WH_WALLHAVEN_H

#include "util.h"

/* wh_base_url is the root of the wallhaven API v1. Tests point it elsewhere. */
extern const char *wh_base_url;

/* PURITY_DEFAULT is the SFW-only purity, matching wallhaven's own default. */
#define PURITY_DEFAULT "100"

/*
 * purity_validate checks a purity bit string and reports whether it needs an
 * API key.
 *
 * The bits are [sfw][sketchy][nsfw], the same order as the toggles on the
 * site. Note that 010 is sketchy, not nsfw. Any pattern with the third bit
 * set needs a key: without one the API answers 200 and silently drops the
 * nsfw results rather than reporting an error.
 */
int purity_validate(const char *bits, int *needs_key, struct err *e);

/* purity_label renders a purity bit string in words, for help and errors.
 * The result is static and valid until the next call. */
const char *purity_label(const char *bits);

/* A source is one way of choosing a wallpaper, corresponding to one flag. */
struct source {
	const char *flag; /* the user-facing flag name, without dashes */
	const char *arg;  /* the flag's value, for the sources that take one */
};

/*
 * source_params builds the query string for a listing source into q, with
 * keys in sorted order. Fails with ERR_USAGE for an argument the API cannot
 * mean anything with.
 */
int source_params(const struct source *s, const char *purity, struct buf *q,
		  struct err *e);

/* source_is_listing reports whether s is a /search listing rather than a
 * direct /w/<id> lookup. */
int source_is_listing(const struct source *s);

/*
 * One wallpaper as returned by either /search or /w/<id>. Every string is
 * owned and may be NULL.
 *
 * The two endpoints do not return the same fields: search result items carry
 * no uploader, so that is only populated by wh_by_id. Wallhaven reports
 * removed accounts as the literal "deleted", which is passed through.
 */
struct wallpaper {
	char *id;
	char *url;
	char *path;
	char *uploader;
	char *source;
	char *category;
	char *resolution;
	char *thumb; /* thumbs.small, a 300x200 JPEG preview */
	long long file_size;
};

void wallpaper_free(struct wallpaper *w);

/* A parsed /search response. */
struct search_result {
	struct wallpaper *data;
	int n;
	long total;
	long last_page;
	char *seed;
	/* The tag name wallhaven resolved an exact tag search to, or NULL.
	 * The API returns meta.query as a string for a plain search and as an
	 * object for an exact tag search (q=id:N); only the object has one. */
	char *tag;
};

void search_result_free(struct search_result *r);

/* parse_search decodes a /search body. Exposed for tests. */
int parse_search(const char *json, struct search_result *r, struct err *e);

struct wh_client {
	const char *api_key; /* may be NULL: only SFW and sketchy are reachable */
	const char *version;
};

/* wh_user_agent returns the User-Agent string; the caller frees it. The API
 * does not require a particular value, but sending an honest one is good
 * manners for a client that runs against someone else's free service. */
char *wh_user_agent(const struct wh_client *c);

/* wh_by_id fetches a single wallpaper. This is the only endpoint that returns
 * the uploader, so it doubles as the metadata lookup for search results. */
int wh_by_id(const struct wh_client *c, const char *id, struct wallpaper *w,
	     struct err *e);

/* wh_search runs a /search query; query is an encoded query string. */
int wh_search(const struct wh_client *c, const char *query,
	      struct search_result *r, struct err *e);

/*
 * wh_pick chooses one wallpaper for the given source.
 *
 * --latest returns the single newest upload. Every other listing source picks
 * uniformly at random: fetch page 1, then if there is more than one page,
 * fetch a random page and take a random item from it.
 *
 * *note receives a human-readable remark about the pick, such as the tag name
 * wallhaven resolved, or NULL when there is nothing to add. The caller frees
 * it.
 */
int wh_pick(const struct wh_client *c, const struct source *s, const char *purity,
	    struct wallpaper *w, char **note, struct err *e);

/*
 * A wh_pager walks a listing source in the order wallhaven lists it, a few
 * wallpapers at a time, for --browse. It fetches the next page only when the
 * one in hand runs out, and carries a random listing's seed forward so the
 * pages do not repeat each other.
 */
struct wh_pager {
	const struct wh_client *c;
	char *query;
	char *seed;
	char *tag;       /* the tag name an exact tag search resolved to */
	long page;       /* the page in hand */
	long last_page;
	struct search_result cur;
	int pos;         /* the next unread item of cur */
};

/* wh_pager_open fetches page 1. An empty listing is an error that names
 * the flag the user typed. */
int wh_pager_open(struct wh_pager *p, const struct wh_client *c,
		  const struct source *s, const char *purity, struct err *e);

/*
 * wh_pager_next moves up to max wallpapers into out and stores how many in
 * *n, which is 0 once the listing is exhausted. The caller frees each with
 * wallpaper_free.
 */
int wh_pager_next(struct wh_pager *p, struct wallpaper *out, int max, int *n,
		  struct err *e);

void wh_pager_free(struct wh_pager *p);

#endif
