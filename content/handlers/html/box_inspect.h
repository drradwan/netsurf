/*
 * Copyright 2020 Vincent Sanders <vince@netsurf-browser.org>
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * HTML Box tree inspection interface.
 */

#ifndef NETSURF_HTML_BOX_INSPECT_H
#define NETSURF_HTML_BOX_INSPECT_H

#include "desktop/scrollbar.h"
#include "html/box.h"

/**
 * How far the contents of a box are scrolled
 *
 * There are no scrollbars before the box is painted, nor if it hides what does
 * not fit.
 */
static inline int box_scrolled_x(const struct box *box)
{
	return box->scroll_x != NULL ? scrollbar_get_offset(box->scroll_x) :
			box->scroll_to_x;
}

static inline int box_scrolled_y(const struct box *box)
{
	return box->scroll_y != NULL ? scrollbar_get_offset(box->scroll_y) :
			box->scroll_to_y;
}


/**
 * Find the absolute coordinates of a box.
 *
 * A box in a position: fixed one is where it is at a scroll of the page
 * of 0, and no box around the fixed one scrolls it: add the page's scroll
 * where box_in_fixed() says so.
 *
 * \param  box  the box to calculate coordinates of
 * \param  x    updated to x coordinate
 * \param  y    updated to y coordinate
 */
void box_coords(struct box *box, int *x, int *y);

/**
 * Whether a box is a position: fixed one or in one, which stays where the
 * window has it when the page or a box around it scrolls.
 */
bool box_in_fixed(const struct box *box);


/**
 * Find the bounds of a box.
 *
 * \param  box  the box to calculate bounds of
 * \param  r    receives bounds
 */
void box_bounds(struct box *box, struct rect *r);


/** Whether a box is painted after what is in the flow around it, in a layer
 * (CSS 2.1 Appendix E) */
bool box_makes_layer(const struct box *box);

/** Whether a box is seen through a mask, also if its image is not there */
bool box_has_mask(const struct box *box);

/** Whether that is at the window, and painted by the root */
bool box_is_at_window(const struct box *box);

/** The z-index of a box that makes a layer */
int32_t box_layer_z(const struct box *box);

/**
 * The z-index a box has among those that are painted in a layer
 *
 * A fixed box may be painted in a layer further out than those it is written
 * in: it goes with the outermost of these, unless its own z-index counts there.
 */
int32_t box_z_within(const struct box *box, const struct box *layer);

/**
 * The box whose layer a fixed one is painted in: the one it is written in, or
 * if it has a z-index, the nearest that has one too. It is the root's if a box
 * around it would cut it off or fade it as a part of itself.
 */
const struct box *box_fixed_layer(const struct box *box);

/** Whether a box comes before another in the tree; one it is in does */
bool box_is_before(const struct box *a, const struct box *b);

/** Whether a pointer can hit a box, by its style */
bool box_can_be_hit(const struct box *box);

/**
 * Find the layer on top of what a pointer can hit at a point
 *
 * \param root    Of all boxes
 * \param sx, sy  How far the page is scrolled
 * \param x, y    The point, in global document coordinates; updated with where
 *                it is in the layout, which has fixed boxes where they are
 *                when the page is not scrolled
 * \return the box that makes it, for box_at_point()
 */
const struct box *box_layer_at_point(const css_unit_ctx *unit_len_ctx,
		struct box *root, int sx, int sy, int *x, int *y);

/**
 * Find the boxes at a point.
 *
 * \param  unit_len_ctx  CSS length conversion context for document.
 * \param  box      box to search children of
 * \param  layer    only those in this layer or around it, or NULL for all
 * \param  x        point to find, in global document coordinates
 * \param  y        point to find, in global document coordinates
 * \param  box_x    position of box, in global document coordinates, updated
 *                  to position of returned box, if any
 * \param  box_y    position of box, in global document coordinates, updated
 *                  to position of returned box, if any
 * \return  box at given point, or 0 if none found
 *
 * To find all the boxes in the hierarchy at a certain point, use code like
 * this:
 * \code
 *	struct box *box = top_of_document_to_search;
 *	int box_x = 0, box_y = 0;
 *	const struct box *layer = box_layer_at_point(unit_len_ctx, box,
 *			scrolled_x, scrolled_y, &x, &y);
 *
 *	while ((box = box_at_point(unit_len_ctx, box, layer, x, y, &box_x, &box_y))) {
 *		// process box
 *	}
 * \endcode
 */
struct box *box_at_point(const css_unit_ctx *unit_len_ctx, struct box *box, const struct box *layer, const int x, const int y, int *box_x, int *box_y);


/**
 * Find a box based upon its id attribute.
 *
 * \param  box  box tree to search
 * \param  id   id to look for
 * \return  the box or 0 if not found
 */
struct box *box_find_by_id(struct box *box, lwc_string *id);


/**
 * Determine if a box is visible when the tree is rendered.
 *
 * \param  box  box to check
 * \return  true iff the box is rendered
 */
bool box_visible(struct box *box);


/**
 * Print a box tree to a file.
 */
void box_dump(FILE *stream, struct box *box, unsigned int depth, bool style);


/**
 * Determine if a box has a vertical scrollbar.
 *
 * \param  box  scrolling box
 * \return the box has a vertical scrollbar
 */
bool box_vscrollbar_present(const struct box *box);


/**
 * Determine if a box has a horizontal scrollbar.
 *
 * \param  box  scrolling box
 * \return the box has a horizontal scrollbar
 */
bool box_hscrollbar_present(const struct box *box);


/**
 * The room that layout leaves in a box for a scrollbar
 *
 * It is within the padding on that side.
 *
 * \param side  RIGHT or BOTTOM
 */
int box_bar_room(const struct box *box, enum box_side side);


/**
 * Note which scrollbars the contents of a box need, now that it is laid out
 *
 * \param unit_len_ctx  Length conversion context
 * \param only_more  Leave those that are no longer needed
 * \return whether layout left room for other ones than that
 */
bool box_note_bars(const css_unit_ctx *unit_len_ctx, struct box *box,
		bool only_more);


/**
 * Peform pick text on browser window contents to locate the box under
 * the mouse pointer, or nearest in the given direction if the pointer is
 * not over a text box.
 *
 * \param html	an HTML content
 * \param x	coordinate of mouse
 * \param y	coordinate of mouse
 * \param dir	direction to search (-1 = above-left, +1 = below-right)
 * \param dx	receives x ordinate of mouse relative to text box
 * \param dy	receives y ordinate of mouse relative to text box
 */
struct box *box_pick_text_box(struct html_content *html, int x, int y, int dir, int *dx, int *dy);


/**
 * The overflow a box is laid out and drawn with
 *
 * The scrolling of the root element, or of <body> if the root has none, is the
 * window's, which has scrollbars of its own; the element itself is as if it
 * were visible (CSS Overflow 3, 3.3). What they hide stays hidden in them, since
 * the window's scrolling cannot be turned off.
 */
enum css_overflow_e box_overflow_x(const struct box *box);
enum css_overflow_e box_overflow_y(const struct box *box);

/** Whether size containment has an effect: not on tables and what is of them
 * (Containment 2, 3.1) */
bool box_can_be_contained(const struct box *box);

/**
 * Check if layout box is a first child.
 *
 * \param[in] b  Box to check.
 * \return true iff box is first child.
 */
static inline bool box_is_first_child(struct box *b)
{
	return (b->parent == NULL || b == b->parent->children);
}

static inline unsigned box_count_children(const struct box *b)
{
	const struct box *c = b->children;
	unsigned count = 0;

	while (c != NULL) {
		count++;
		c = c->next;
	}

	return count;
}

/**
 * The box that paints a float: the nearest one between it and its float
 * container that is painted whole, as a layer or with an opacity of its own
 *
 * \return NULL if there is none, so that its container does
 */
struct box *box_float_painter(const struct box *flt);

#endif
