/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#include "cli.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "browse.h"
#include "download.h"
#include "wallhaven.h"

/* Stamped by the Makefile from git; see the Build section of the README. */
#ifndef WH_VERSION
#define WH_VERSION "dev"
#endif
#ifndef WH_COMMIT
#define WH_COMMIT "none"
#endif
#ifndef WH_DATE
#define WH_DATE "unknown"
#endif

static const char usage[] =
	"wallhaven-cli \xe2\x80\x94 download wallpapers from wallhaven.cc\n"
	"\n"
	"USAGE\n"
	"  wallhaven-cli <source> [filters] [output]\n"
	"\n"
	"SOURCE (exactly one)\n"
	"  --random              a completely random wallpaper\n"
	"  --latest              the most recently uploaded wallpaper\n"
	"  --toplist             a random wallpaper from the toplist (last month)\n"
	"  --hotlist             a random wallpaper from the hotlist\n"
	"  --id <ID>             a specific wallpaper by id\n"
	"  --tag <TAGID>         a random wallpaper with an exact tag id\n"
	"  --user <USERNAME>     a random wallpaper uploaded by a user\n"
	"  --search <PHRASE>     a random wallpaper matching a search phrase\n"
	"\n"
	"FILTERS\n"
	"  --purity <bits>       [sfw][sketchy][nsfw], default 100\n"
	"\n"
	"                          100  sfw only                  (default)\n"
	"                          110  sfw + sketchy\n"
	"                          111  sfw + sketchy + nsfw    *\n"
	"                          010  sketchy only\n"
	"                          011  sketchy + nsfw          *\n"
	"                          001  nsfw only               *\n"
	"                          101  sfw + nsfw              *\n"
	"\n"
	"                        * needs an API key: set WALLHAVEN_API_KEY\n"
	"                          or pass --api-key. Without one, wallhaven\n"
	"                          silently drops nsfw results.\n"
	"\n"
	"OUTPUT\n"
	"  --dir <PATH>          where to save, default: current directory\n"
	"  --fork                write the image to stdout, keep no file\n"
	"\n"
	"OTHER\n"
	"  --browse              show the source's wallpapers nine at a time and\n"
	"                        pick one by number; previews in terminals with\n"
	"                        the kitty graphics protocol\n"
	"  --api-key <KEY>       overrides WALLHAVEN_API_KEY\n"
	"  --quiet               only print the saved file path\n"
	"  --version\n"
	"  -h, --help\n"
	"\n"
	"EXAMPLES\n"
	"  wallhaven-cli --random\n"
	"  wallhaven-cli --latest\n"
	"  wallhaven-cli --toplist\n"
	"  wallhaven-cli --hotlist\n"
	"  wallhaven-cli --id g8d9dl                    https://wallhaven.cc/w/g8d9dl\n"
	"  wallhaven-cli --tag 2321                     #pixel art\n"
	"  wallhaven-cli --user helminuri               uploads by helminuri\n"
	"  wallhaven-cli --search \"yosemite sunset\"\n"
	"  wallhaven-cli --search \"anime woman\" --purity 111\n"
	"  wallhaven-cli --toplist --browse             pick from the toplist, nine at a time\n"
	"  wallhaven-cli --search \"yosemite\" --browse   pick from search results\n"
	"  wallhaven-cli --random --fork | magick - -resize 50% small.jpg\n"
	"  wallhaven-cli --random --dir \"~/Downloads/walls\"\n"
	"  wallhaven-cli --toplist --purity 110 --dir ~/Pictures/walls\n"
	"\n"
	"wallhaven-cli is not affiliated with wallhaven.cc.\n"
	"All images remain the property of their original owners.\n";

struct opts {
	int random, latest, toplist, hotlist;
	const char *id, *tag, *user, *search;
	const char *purity, *dir, *api_key;
	int browse, fork, quiet, version, help;
};

struct flag {
	const char *name;
	int *b;          /* a boolean flag */
	const char **s;  /* a flag that takes a value */
};

/*
 * parse_flags accepts -name and --name alike, with the value either as the
 * next argument or after '='. A boolean takes an explicit =true or =false.
 * Parsing stops at "--"; anything else that is not a flag is an error, since
 * every option takes the form --flag or --flag value.
 */
static int parse_flags(int argc, char **argv, struct opts *o, struct err *e)
{
	const struct flag flags[] = {
		{"random", &o->random, NULL},   {"latest", &o->latest, NULL},
		{"toplist", &o->toplist, NULL}, {"hotlist", &o->hotlist, NULL},
		{"id", NULL, &o->id},           {"tag", NULL, &o->tag},
		{"user", NULL, &o->user},       {"search", NULL, &o->search},
		{"purity", NULL, &o->purity},   {"dir", NULL, &o->dir},
		{"fork", &o->fork, NULL},       {"browse", &o->browse, NULL},
		{"api-key", NULL, &o->api_key}, {"quiet", &o->quiet, NULL},
		{"version", &o->version, NULL}, {"h", &o->help, NULL},
		{"help", &o->help, NULL},
	};
	int i;

	for (i = 0; i < argc; i++) {
		const char *arg = argv[i], *name, *eq, *value = NULL;
		const struct flag *f = NULL;
		size_t len, k;

		if (strcmp(arg, "--") == 0) {
			if (i + 1 < argc)
				return errorf(e, ERR_USAGE,
					      "unexpected argument \"%s\"; every option takes "
					      "the form --flag or --flag value", argv[i + 1]);
			break;
		}
		if (arg[0] != '-' || arg[1] == '\0')
			return errorf(e, ERR_USAGE,
				      "unexpected argument \"%s\"; every option takes the "
				      "form --flag or --flag value", arg);
		name = arg + (arg[1] == '-' ? 2 : 1);
		eq = strchr(name, '=');
		len = eq ? (size_t)(eq - name) : strlen(name);
		for (k = 0; k < sizeof flags / sizeof *flags; k++)
			if (strlen(flags[k].name) == len && strncmp(flags[k].name, name, len) == 0)
				f = &flags[k];
		if (!f)
			return errorf(e, ERR_USAGE, "flag provided but not defined: %.*s",
				      (int)(len + (size_t)(name - arg)), arg);
		if (eq)
			value = eq + 1;

		if (f->b) {
			if (!value || strcmp(value, "true") == 0 || strcmp(value, "1") == 0)
				*f->b = 1;
			else if (strcmp(value, "false") == 0 || strcmp(value, "0") == 0)
				*f->b = 0;
			else
				return errorf(e, ERR_USAGE, "invalid boolean value \"%s\" for -%s",
					      value, f->name);
			continue;
		}
		if (!value) {
			if (i + 1 >= argc)
				return errorf(e, ERR_USAGE, "flag needs an argument: -%s", f->name);
			value = argv[++i];
		}
		*f->s = value;
	}
	return 0;
}

/* select_source enforces that exactly one source flag was given. The
 * candidates are listed in alphabetical order so the message is stable. */
static int select_source(const struct opts *o, struct source *out, struct err *e)
{
	const struct source all[] = {
		{"hotlist", o->hotlist ? "" : NULL},
		{"id", o->id && *o->id ? o->id : NULL},
		{"latest", o->latest ? "" : NULL},
		{"random", o->random ? "" : NULL},
		{"search", o->search && *o->search ? o->search : NULL},
		{"tag", o->tag && *o->tag ? o->tag : NULL},
		{"toplist", o->toplist ? "" : NULL},
		{"user", o->user && *o->user ? o->user : NULL},
	};
	struct buf names = {0};
	size_t i;
	int n = 0;

	for (i = 0; i < sizeof all / sizeof *all; i++) {
		if (!all[i].arg)
			continue;
		if (n++ == 0)
			*out = all[i];
		buf_printf(&names, "%s--%s", names.len ? " and " : "", all[i].flag);
	}
	if (n == 1) {
		buf_free(&names);
		return 0;
	}
	if (n == 0)
		errorf(e, ERR_USAGE,
		       "pick a source: one of --random, --latest, --toplist, --hotlist, "
		       "--id, --tag, --user or --search");
	else
		errorf(e, ERR_USAGE, "pick one source, not %s", names.data);
	buf_free(&names);
	return -1;
}

static void row(FILE *out, const char *label, const char *value)
{
	fprintf(out, "%-9s %s\n", label, value ? value : "");
}

/*
 * print_wallpaper reports what was fetched. Uploader, category and URL are
 * always shown: wallhaven's rules ask that the author be attributed wherever
 * possible, and these are what make that possible at the point of use.
 */
static void print_wallpaper(FILE *out, const struct wallpaper *w,
			    const struct fetch_result *res, const char *note)
{
	row(out, res->reused ? "Have" : "Saved", res->path);
	row(out, "Uploader", w->uploader && *w->uploader ? w->uploader : "unknown");
	row(out, "Category", w->category);
	row(out, "URL", w->url);
	if (w->resolution && *w->resolution)
		row(out, "Size", w->resolution);
	if (w->source && *w->source)
		row(out, "Source", w->source);
	if (note)
		row(out, "Tag", note);
}

/*
 * deliver does everything after the pick: download w and report it. --fork
 * streams the image to out instead.
 */
static int deliver(const struct opts *o, const struct wh_client *client,
		   struct wallpaper *w, const char *note, FILE *out, struct err *e)
{
	struct fetch_result fetched = {0};
	char *ua;
	int rc = -1;

	if (!w->path || !*w->path)
		return errorf(e, ERR_FAIL, "wallhaven returned a wallpaper with no download URL");

	/* Search results carry no uploader, so fill it in from /w/<id>. A
	 * failure here is cosmetic; the download is still worth doing. --fork
	 * reports nothing, so it can skip the request entirely. */
	if (!o->fork && (!w->uploader || !*w->uploader) && w->id) {
		struct wallpaper full;
		struct err ignored = {0};

		if (wh_by_id(client, w->id, &full, &ignored) == 0 && full.path) {
			wallpaper_free(w);
			*w = full;
		} else {
			wallpaper_free(&full);
		}
	}

	ua = wh_user_agent(client);

	/* A pipeline wants the image and nothing else, so --fork prints no
	 * report: stdout is the file, and only errors reach stderr. */
	if (o->fork) {
		rc = download_stream(w->path, ua, out, w->file_size, e);
		goto out;
	}

	if (download_fetch(w->path, ua, o->dir, w->file_size, &fetched, e) != 0)
		goto out;
	if (o->quiet)
		fprintf(out, "%s\n", fetched.path);
	else
		print_wallpaper(out, w, &fetched, note);

	rc = 0;

out:
	free(fetched.path);
	free(ua);
	return rc;
}

int cli_run(int argc, char **argv, FILE *out, struct err *e)
{
	struct opts o = {.purity = PURITY_DEFAULT};
	struct wallpaper w = {0};
	struct wh_client client;
	struct source source;
	char *note = NULL;
	const char *key;
	int needs_key, rc = -1;

	/* No arguments at all is a request for help, not an error. */
	if (argc == 0) {
		fputs(usage, out);
		return 0;
	}
	if (parse_flags(argc, argv, &o, e) != 0)
		return -1;
	if (o.help) {
		fputs(usage, out);
		return 0;
	}
	if (o.version) {
		fprintf(out, "wallhaven-cli %s (commit %s, built %s)\n", WH_VERSION, WH_COMMIT, WH_DATE);
		return 0;
	}
	if (select_source(&o, &source, e) != 0)
		return -1;

	/* Checked before the first request, so a command line that cannot mean
	 * anything never costs an API call. --fork --quiet is left alone: both
	 * ask for silence, so together they are a no-op rather than a mistake. */
	if (o.fork && o.dir && *o.dir)
		return errorf(e, ERR_USAGE, "--fork writes the image to stdout; --dir has nothing to save");
	if (o.browse) {
		if (o.fork)
			return errorf(e, ERR_USAGE, "--browse draws on the terminal; it cannot share stdout with --fork");
		if (o.quiet)
			return errorf(e, ERR_USAGE, "--browse is interactive; it cannot be --quiet");
		if (!source_is_listing(&source))
			return errorf(e, ERR_USAGE, "--id names one wallpaper; --browse needs a listing source");
		if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
			return errorf(e, ERR_USAGE, "--browse needs a terminal on stdin and stdout");
	}

	key = o.api_key && *o.api_key ? o.api_key : getenv("WALLHAVEN_API_KEY");
	if (purity_validate(o.purity, &needs_key, e) != 0)
		return -1;
	if (needs_key && (!key || !*key))
		/* Worth failing on rather than warning about: wallhaven answers
		 * 200 and quietly returns nothing (or only sfw) for an nsfw purity
		 * without a key, so an unchecked run looks like "no results". */
		return errorf(e, ERR_USAGE,
			      "purity %s (%s) needs a wallhaven API key.\n"
			      "  Get one at https://wallhaven.cc/settings/account, then either\n"
			      "    export WALLHAVEN_API_KEY=...\n"
			      "  or pass --api-key <KEY>",
			      o.purity, purity_label(o.purity));

	client.api_key = key;
	client.version = WH_VERSION;
	if (o.browse) {
		struct browse_term term;

		browse_term_detect(&term);
		rc = browse(&client, &source, o.purity, &term, stdin, out, &w, &note, e);
		if (rc != 0) {
			/* Quitting without a pick is not a failure. */
			rc = rc > 0 ? 0 : -1;
			goto out;
		}
	} else if (wh_pick(&client, &source, o.purity, &w, &note, e) != 0) {
		goto out;
	}
	rc = deliver(&o, &client, &w, note, out, e);

out:
	free(note);
	wallpaper_free(&w);
	return rc;
}
