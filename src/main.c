/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/*
 * wallhaven-cli downloads a wallpaper from wallhaven.cc and, with --try-set,
 * applies it as the desktop wallpaper.
 *
 * wallhaven-cli is not affiliated with wallhaven.cc.
 * All images remain the property of their original owners.
 */
#include <curl/curl.h>
#include <stdio.h>

#include "cli.h"

/* EXIT_USAGE is the status for a malformed command line, distinct from the
 * status for a request that was well formed but failed. */
#define EXIT_USAGE 2

int main(int argc, char **argv)
{
	struct err e = {0};
	int rc;

	if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
		fputs("wallhaven-cli: could not initialise libcurl\n", stderr);
		return 1;
	}
	rc = cli_run(argc - 1, argv + 1, stdout, stderr, &e);
	if (fflush(stdout) != 0 && rc == 0) {
		perror("wallhaven-cli: writing to stdout");
		rc = -1, e.kind = ERR_FAIL;
	}
	curl_global_cleanup();
	if (rc == 0)
		return 0;
	if (e.kind == ERR_USAGE) {
		fprintf(stderr, "wallhaven-cli: %s\n\nRun wallhaven-cli --help for the full list of options.\n", e.msg);
		return EXIT_USAGE;
	}
	if (e.msg[0])
		fprintf(stderr, "wallhaven-cli: %s\n", e.msg);
	return 1;
}
