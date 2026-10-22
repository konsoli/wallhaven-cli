/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

#ifndef WH_CLI_H
#define WH_CLI_H

#include <stdio.h>

#include "util.h"

/*
 * cli_run is the whole program short of exiting: it parses args (without
 * argv[0]), does the work, and writes to out and errout. A malformed command
 * line fails with ERR_USAGE before any request is made.
 */
int cli_run(int argc, char **argv, FILE *out, FILE *errout, struct err *e);

#endif
