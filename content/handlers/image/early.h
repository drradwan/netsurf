/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

/**
 * \file
 * Images that are shown while they load
 *
 * Once the size of one is known, those who use it are told as data comes
 * (CONTENT_MSG_EARLY). Only the redraw that may follow decodes what is there, so
 * that an image nobody sees costs nothing.
 */

#ifndef NETSURF_IMAGE_EARLY_H
#define NETSURF_IMAGE_EARLY_H

#include <stdbool.h>
#include <stdint.h>

struct bitmap;
struct content;
struct content_redraw_data;
struct rect;
struct redraw_context;

/** When an image that loads was drawn */
struct image_early {
	uint64_t not_before;	/**< The time of the next redraw, in ms */
};

/** More of an image came: have it drawn, a little later if it just was */
void image_early_arrived(struct content *c, const struct image_early *early);

/** It is not loading any more, or goes: nothing is drawn early from now on */
void image_early_stop(struct content *c);

/**
 * Draw an image that is still loading
 *
 * \param decode  gives a bitmap with what has come, which stays its own, or NULL
 */
bool image_early_redraw(struct content *c, struct image_early *early,
		struct bitmap *(*decode)(struct content *c),
		struct content_redraw_data *data, const struct rect *clip,
		const struct redraw_context *ctx);

#endif
