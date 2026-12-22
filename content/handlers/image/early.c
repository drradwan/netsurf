/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <nsutils/time.h>

#include "utils/errors.h"
#include "utils/utils.h"
#include "netsurf/content.h"
#include "netsurf/plotters.h"
#include "content/content.h"
#include "content/content_protected.h"

#include "image/early.h"
#include "image/image.h"

/* How many times longer than an early redraw took the next one waits: a quarter
 * of the time at most goes into them, as into layouts (html_reformat()) */
#define WAITS 3

/* exported interface documented in image/early.h */
void image_early_arrived(struct content *c, const struct image_early *early)
{
	union content_msg_data data;
	uint64_t now;

	if (c->width <= 0 || c->height <= 0)
		return;
	nsu_getmonotonic_ms(&now);
	if (now < early->not_before)
		return;		/* what comes next tells of this too */
	data.redraw.x = data.redraw.y = 0;
	data.redraw.width = c->width;
	data.redraw.height = c->height;
	content_broadcast(c, CONTENT_MSG_EARLY, &data);
}

/* exported interface documented in image/early.h */
bool image_early_redraw(struct content *c, struct image_early *early,
		struct bitmap *(*decode)(struct content *c),
		struct content_redraw_data *data, const struct rect *clip,
		const struct redraw_context *ctx)
{
	struct bitmap *bitmap;
	uint64_t began, now;
	bool ok = true;

	nsu_getmonotonic_ms(&began);
	bitmap = decode(c);
	if (bitmap != NULL)
		ok = image_bitmap_plot(bitmap, data, clip, ctx);
	nsu_getmonotonic_ms(&now);
	early->not_before = now + WAITS * (now - began);
	return ok;
}
