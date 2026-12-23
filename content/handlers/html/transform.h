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
 * CSS Transforms: what they do to a box
 *
 * Layout moves a transformed box to where its middle goes, in whole pixels.
 * What is left to do then, to scale, turn or skew it about its middle, is a
 * struct box_transform. Boxes keep the places and sizes they were laid out
 * with: painting puts the picture of the box through it, and what goes between
 * a box and the page (clicks, rectangles for script or to be painted again)
 * goes through those of all boxes around it.
 */

#ifndef NETSURF_HTML_TRANSFORM_H
#define NETSURF_HTML_TRANSFORM_H

#include <stdbool.h>
#include <libcss/libcss.h>

#include "html/box.h"

struct rect;

/** Whether the element of a box has a transform, and its box can have one
 *
 * Such a box is a layer, and contains what is absolute or fixed in it.
 */
static inline bool box_is_transformed(const struct box *box)
{
	lwc_string *functions;

	/* Text borrows the style of what it is in, and an inline box that is
	 * no picture or the like has no transform (Transforms 1, 2) */
	return box->style != NULL &&
			css_computed_transform(box->style, &functions) ==
					CSS_TRANSFORM_SET &&
			(box->type == BOX_BLOCK ||
			 box->type == BOX_INLINE_BLOCK ||
			 box->type == BOX_TABLE ||
			 box->type == BOX_FLEX ||
			 box->type == BOX_INLINE_FLEX ||
			 (box->type == BOX_INLINE && (box->object != NULL ||
			  box->gadget != NULL ||
			  (box->flags & (IS_REPLACED | REPLACE_DIM | IFRAME)) !=
					0)));
}

/** What scales, turns or skews: takes points to points, by column and row, the
 * third coordinate being what the others are divided by */
struct box_transform {
	double m[3][3];
};

/**
 * What is left of the transform of a box once layout has moved it
 *
 * \param x, y   Where the box is, as box_coords() says, in what t is to be of
 * \param scale  Of what t is to be of
 * \return false if nothing is, t is not set then
 */
bool box_transform_rest(const css_unit_ctx *unit_len_ctx,
		const struct box *box, double x, double y, double scale,
		struct box_transform *t);

/** Where a point goes; false if that is behind who looks at it */
bool box_transform_point(const struct box_transform *t, double x, double y,
		double *to_x, double *to_y);

/** The rectangle around where one goes, an empty one if that is not seen */
void box_transform_rect(const struct box_transform *t, struct rect *r);

/** What takes the points back; false if nothing does */
bool box_transform_invert(const struct box_transform *t,
		struct box_transform *back);

/**
 * Take a rectangle of the page, where a box was laid out, to where it shows
 *
 * \param within  Go no further than to what is in this, NULL for all the way
 * \param more    How many pixels to take more of on each side: 1 for what is to
 *                be painted again, as a pixel is mixed from those beside it
 */
void box_transform_to_page(const css_unit_ctx *unit_len_ctx, struct box *box,
		const struct box *within, int more, struct rect *r);

/** Take a point of the page to where a box that shows there was laid out;
 * false if none can show there */
bool box_transform_from_page(const css_unit_ctx *unit_len_ctx,
		struct box *box, int *x, int *y);

/** The same for the transform of this box alone, the point being already as if
 * those of the boxes around it were none. One that cannot show stays as it is */
void box_transform_from_around(const css_unit_ctx *unit_len_ctx,
		struct box *box, int *x, int *y);

/** Take a point of the page to one from the corner of a box, as box_coords() says
 * it, for what handles clicks in there. One that cannot show stays as it is */
void box_transform_into(const css_unit_ctx *unit_len_ctx, struct box *box,
		int *x, int *y);

/** How far layout moves a transformed box */
void box_transform_shift(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *x, int *y);

/** Whether a transformed box is seen from the side, or has no size left */
bool box_transform_is_flat(const css_unit_ctx *unit_len_ctx,
		const struct box *box);

/**
 * The computed value of transform, or of transform-origin
 *
 * \param box  The laid out box, or NULL if there is none
 * \return for the caller to free, or NULL if there is no memory
 */
char *box_transform_text(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box);
char *box_transform_origin_text(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box);

#endif
