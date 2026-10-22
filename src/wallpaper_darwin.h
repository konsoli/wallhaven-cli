/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 github.com/konsoli */

/* The pieces of the macOS backend that the tests reach into. */
#ifndef WH_WALLPAPER_DARWIN_H
#define WH_WALLPAPER_DARWIN_H

#include <CoreFoundation/CoreFoundation.h>

#include "util.h"

#define IMAGE_PROVIDER "com.apple.wallpaper.choice.image"

/* image_configuration builds the nested binary plist macOS stores for an
 * image choice: {type: "imageFile", url: {relative: "file:///..."}}. */
CFDataRef image_configuration(const char *abs_path);

/* existing_option_values returns the encoded placement and fill-colour
 * options from whichever desktop entry still carries them, or NULL. The
 * result is borrowed from root. */
CFDataRef existing_option_values(CFDictionaryRef root);

/* apply_image points root[key].Desktop at the given image configuration,
 * creating the section or its desktop entry when macOS has removed them. */
void apply_image(CFMutableDictionaryRef root, const char *key, CFDataRef config,
		 CFDataRef options);

/* check_round_trip verifies that encoding and decoding root loses nothing. */
int check_round_trip(CFPropertyListRef root, struct err *e);

#endif
