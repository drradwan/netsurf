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
 * Layout moves a transformed box to where its middle goes, so that painting,
 * clicks and script all find it there. Boxes are not painted scaled, turned or
 * skewed: only what a transform leaves nothing of is not painted at all.
 */

#ifndef NETSURF_HTML_TRANSFORM_H
#define NETSURF_HTML_TRANSFORM_H

#include <stdbool.h>
#include <libcss/libcss.h>

#include "html/box.h"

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
