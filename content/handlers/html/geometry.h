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
 * Where elements are and what is scrolled, for script (CSSOM View)
 *
 * Every function first brings the boxes up to date with the document.
 * Places are relative to the top left of the window, unless they say
 * otherwise, in CSS pixels.
 */

#ifndef NETSURF_HTML_GEOMETRY_H
#define NETSURF_HTML_GEOMETRY_H

#include <stdbool.h>
#include <dom/dom.h>
#include <libcss/libcss.h>

struct box;
struct html_content;
struct rect;

/**
 * The border boxes of an element, one for each line of an inline element
 *
 * \param rects  Updated with an array for the caller to free, or NULL
 * \return their number, 0 if the element is not shown
 */
unsigned int html_element_rects(struct html_content *c, dom_node *element,
		struct rect **rects);

/** The rectangle around them all; false if the element is not shown */
bool html_element_bounds(struct html_content *c, dom_node *element,
		struct rect *bounds);

/** The size of an element's content, as ResizeObserver tells it */
void html_element_content_size(struct html_content *c, dom_node *element,
		int *left, int *top, int *width, int *height);

/** The numbers that HTMLElement and Element have for a box */
struct html_metrics {
	int offset_left, offset_top, offset_width, offset_height;
	int client_left, client_top, client_width, client_height;
	int scroll_width, scroll_height;
};

void html_element_metrics(struct html_content *c, dom_node *element,
		struct html_metrics *m);

/** What offsetLeft is relative to, with a reference, or NULL */
dom_node *html_offset_parent(struct html_content *c, dom_node *element);

/** Size of the window that the page is seen through */
void html_window_size(struct html_content *c, int *width, int *height);

/** How far the page is scrolled */
void html_window_scrolled(struct html_content *c, int *x, int *y);

/** Scroll the page, as far as it goes */
void html_window_scroll_to(struct html_content *c, int x, int y);

/** Whether scrolling an element means the page (CSSOM View 6, step "root") */
bool html_scrolls_window(struct html_content *c, dom_node *element);

/** How far what is in an element is scrolled */
void html_element_scrolled(struct html_content *c, dom_node *element,
		int *x, int *y);

void html_element_scroll_to(struct html_content *c, dom_node *element,
		int x, int y);

/** Where to bring an element in what scrolls it */
enum html_align {
	HTML_ALIGN_START, HTML_ALIGN_CENTER, HTML_ALIGN_END, HTML_ALIGN_NEAREST
};

/** Scroll everything that an element is in to show it */
void html_scroll_into_view(struct html_content *c, dom_node *element,
		enum html_align block, enum html_align inline_align);

/** The topmost element at a place, with a reference, or NULL */
dom_node *html_element_at(struct html_content *c, int x, int y);

/** The part of a rectangle that what an element is in lets through */
bool html_clip_to_ancestors(struct html_content *c, dom_node *element,
		dom_node *root, struct rect *r);

/** The user or script scrolled a box, or the page if it is NULL */
void html_was_scrolled(struct html_content *c, struct box *box);

/** Forget what is yet to be told of scrolling */
void html_scroll_events_free(struct html_content *c);

/**
 * Move the ends of the page to what a box and all in it reach
 *
 * What is fixed is no part of what scrolls (CSS Overflow 3, 2.2), so this is
 * not by the box's descendant_x1, which has all that is to be drawn.
 *
 * \param x, y    The place of the box in the page
 * \param x1, y1  Updated
 */
void html_page_end(const css_unit_ctx *unit_len_ctx, struct box *box,
		int x, int y, int *x1, int *y1);

/**
 * Find the right and bottom ends of what is in a box, from its padding edge
 *
 * In one that scrolls its padding is around what is in flow (CSS Overflow 3,
 * 2.2).
 *
 * \param x1, y1  Updated if that is further
 */
void html_contents_end(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *x1, int *y1);

/** Find width and height of all that can be scrolled to in a box */
void html_scroll_size(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *width, int *height);

/**
 * How far from its place in the layout a box shows on the page
 *
 * That is as far as the page is scrolled for what is fixed, else nothing.
 */
void html_fixed_shift(struct html_content *c, const struct box *box, int *x,
		int *y);

/** box_coords(), where the box shows */
void html_box_coords(struct html_content *c, struct box *box, int *x, int *y);

/** box_transform_into() of a point of the page */
void html_point_into(struct html_content *c, struct box *box, int *x, int *y);

#endif
