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
 * Pictures at another size than their own
 */

#ifndef NETSURF_FB_SCALE_H
#define NETSURF_FB_SCALE_H

#include <stdbool.h>
#include <libnsfb.h>
#include <libnsfb_plot.h>

/**
 * Scale the pixels of a picture, or of a part of it
 *
 * Where it gets smaller, a pixel is the average of those it stands for; where it
 * gets larger, it lies between the two next to it.
 *
 * \param from         its pixels, as nsfb_colour_t
 * \param from_width   its size
 * \param from_height
 * \param from_stride  pixels from one row to the next
 * \param alpha        whether their top byte says how opaque they are
 * \param width        the size to scale it to
 * \param height
 * \param part         what is wanted of that
 * \param to           filled with the pixels of the part
 * \param to_stride    pixels from one row of these to the next
 * \return false if memory ran out
 */
bool fb_scale(const nsfb_colour_t *from, int from_width, int from_height,
		int from_stride, bool alpha, int width, int height,
		const nsfb_bbox_t *part, nsfb_colour_t *to, int to_stride);

#endif
