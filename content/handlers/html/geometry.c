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
 * Where elements are and what is scrolled, see geometry.h
 */

#include <stdlib.h>
#include <string.h>

#include "utils/corestrings.h"
#include "utils/utils.h"
#include "netsurf/types.h"
#include "netsurf/browser_window.h"
#include "netsurf/misc.h"
#include "netsurf/window.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "css/utils.h"
#include "desktop/browser_private.h"
#include "desktop/gui_internal.h"
#include "desktop/scrollbar.h"
#include "javascript/js.h"

#include "html/html.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_inspect.h"
#include "html/geometry.h"
#include "html/transform.h"

/* ── The window ───────────────────────────────────────────────────────── */

/* exported interface documented in html/geometry.h */
void html_window_size(html_content *c, int *width, int *height)
{
	unsigned int w = 0, h = 0;
	union content_msg_data msg_data = {
		.getdims = {
			.viewport_width = &w,
			.viewport_height = &h,
		},
	};

	html_update_outer_layout(c);
	content_broadcast(&c->base, CONTENT_MSG_GETDIMS, &msg_data);
	*width = w;
	*height = h;
}

/* exported interface documented in html/geometry.h */
void html_window_scrolled(html_content *c, int *x, int *y)
{
	struct browser_window *bw = c->bw;

	*x = *y = 0;
	if (bw == NULL)
		return;
	if (bw->window != NULL) {
		guit->window->get_scroll(bw->window, x, y);
	} else {
		*x = scrollbar_get_offset(bw->scroll_x);
		*y = scrollbar_get_offset(bw->scroll_y);
	}
}

/* exported interface documented in html/geometry.h */
void html_window_scroll_to(html_content *c, int x, int y)
{
	int had_x, had_y, now_x, now_y, width, height;
	union content_msg_data msg_data;

	if (c->bw == NULL || html_update_layout(c) == false)
		return;

	html_window_size(c, &width, &height);
	x = max(0, min(x, c->base.width - width));
	y = max(0, min(y, c->base.height - height));
	html_window_scrolled(c, &had_x, &had_y);
	if (x == had_x && y == had_y)
		return;

	msg_data.scroll.area = false;
	msg_data.scroll.x0 = x;
	msg_data.scroll.y0 = y;
	content_broadcast(&c->base, CONTENT_MSG_SCROLL, &msg_data);

	/* The frontend tells of the scrolling of its windows itself */
	html_window_scrolled(c, &now_x, &now_y);
	if (c->bw->window == NULL && (now_x != had_x || now_y != had_y))
		html_was_scrolled(c, NULL);
}

static bool is_tag(dom_node *element, dom_html_element_type tag)
{
	dom_html_element_type type;

	return dom_html_element_get_tag_type(element, &type) == DOM_NO_ERR &&
			type == tag;
}

static dom_node *parent_element(dom_node *n)
{
	dom_node *parent = NULL;
	dom_node_type type;

	dom_node_get_parent_node(n, &parent);
	if (parent != NULL && (dom_node_get_node_type(parent, &type) !=
			DOM_NO_ERR || type != DOM_ELEMENT_NODE)) {
		dom_node_unref(parent);
		parent = NULL;
	}
	return parent;
}

static bool is_root(html_content *c, dom_node *element)
{
	dom_node *root = NULL;
	bool same;

	dom_document_get_document_element(c->document, &root);
	same = root == element;
	if (root != NULL)
		dom_node_unref(root);
	return same;
}

/* exported interface documented in html/geometry.h */
bool html_scrolls_window(html_content *c, dom_node *element)
{
	/* CSSOM View: in quirks mode it is the body instead of the root */
	if (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL)
		return is_tag(element, DOM_HTML_ELEMENT_TYPE_BODY);
	return is_root(c, element);
}

/* ── Rectangles ───────────────────────────────────────────────────────── */

/** The box of an element, once the layout is up to date, or NULL */
static struct box *current_box(html_content *c, dom_node *element)
{
	if (html_update_layout(c) == false)
		return NULL;
	return box_for_node(element);
}

static bool is_float(const struct box *box)
{
	return box->type == BOX_FLOAT_LEFT || box->type == BOX_FLOAT_RIGHT;
}

/** The box a box is in and scrolled with */
static struct box *container(struct box *box)
{
	return is_float(box) ? box->float_container : box->parent;
}

/** Whether an inline element wraps the boxes that follow its own */
static bool is_wrapper(const struct box *box)
{
	return box->type == BOX_INLINE && box->object == NULL &&
			box->gadget == NULL &&
			(box->flags & (IS_REPLACED | REPLACE_DIM)) == 0;
}

static void border_box(struct box *box, struct rect *r)
{
	box_bounds(box, r);
	r->x0 -= box->border[LEFT].width;
	r->y0 -= box->border[TOP].width;
	r->x1 += box->border[RIGHT].width;
	r->y1 += box->border[BOTTOM].width;
}

struct rect_list {
	struct rect *r;
	unsigned int n;
};

static struct rect *add_rect(struct rect_list *list)
{
	struct rect *r = realloc(list->r, (list->n + 1) * sizeof(*r));

	if (r == NULL)
		return NULL;
	list->r = r;
	return &r[list->n++];
}

/**
 * Add the lines of an inline element, as html_redraw_box() paints them
 *
 * A block within it stands between two containers of lines, and is as good
 * as a line.
 */
static void add_lines(struct box *box, struct rect_list *list)
{
	struct box *line = box->parent, *b = box;
	struct rect *r = add_rect(list);

	if (r == NULL)
		return;
	border_box(box, r);
	if (box->inline_end == NULL)
		return;

	while (true) {
		for (; b != NULL; b = b->next) {
			struct rect at;

			if (is_float(b) || b->width == UNKNOWN_WIDTH)
				continue;
			box_bounds(b, &at);
			if (((b->flags & NEW_LINE) && b != box) || r == NULL) {
				r = add_rect(list);
				if (r == NULL)
					return;
				r->x0 = at.x0 - b->border[LEFT].width;
				r->y0 = at.y0 - box->border[TOP].width -
						box->padding[TOP];
				r->y1 = at.y0 + box->height +
						box->padding[BOTTOM] +
						box->border[BOTTOM].width;
			}
			r->x1 = at.x1 + b->border[RIGHT].width;
			if (b == box->inline_end)
				return;
		}

		for (line = line->next; line != NULL && line->type !=
				BOX_INLINE_CONTAINER; line = line->next) {
			r = add_rect(list);
			if (r == NULL)
				return;
			border_box(line, r);
		}
		if (line == NULL)
			return;
		b = line->children;
		r = NULL;
	}
}

/** The rectangles of an element, as they were laid out or as they show */
static unsigned int element_rects(html_content *c, dom_node *element,
		bool transformed, struct rect **rects)
{
	struct rect_list list = { NULL, 0 };
	struct box *box = current_box(c, element);
	unsigned int i;
	int sx, sy;

	*rects = NULL;
	if (box == NULL)
		return 0;

	if (is_wrapper(box)) {
		add_lines(box, &list);
	} else {
		struct rect *r = add_rect(&list);

		if (r != NULL)
			border_box(box, r);
	}

	for (i = 0; transformed && i < list.n; i++)
		box_transform_to_page(&c->unit_len_ctx, box, NULL, 0,
				&list.r[i]);

	/* the window's, not the page's (CSS 2.1 9.6.1) */
	if (box_in_fixed(box))
		sx = sy = 0;
	else
		html_window_scrolled(c, &sx, &sy);
	for (i = 0; i < list.n; i++) {
		list.r[i].x0 -= sx;
		list.r[i].x1 -= sx;
		list.r[i].y0 -= sy;
		list.r[i].y1 -= sy;
	}
	*rects = list.r;
	return list.n;
}

/* exported interface documented in html/geometry.h */
unsigned int html_element_rects(html_content *c, dom_node *element,
		struct rect **rects)
{
	return element_rects(c, element, true, rects);
}

/** What is around them */
static bool element_bounds(html_content *c, dom_node *element,
		bool transformed, struct rect *bounds)
{
	struct rect *r;
	unsigned int i, n = element_rects(c, element, transformed, &r);
	bool any = false;

	memset(bounds, 0, sizeof(*bounds));
	if (n == 0)
		return false;

	*bounds = r[0];
	for (i = 0; i < n; i++) {
		/* CSSOM View: empty ones do not count if another is not */
		if (r[i].x1 <= r[i].x0 || r[i].y1 <= r[i].y0)
			continue;
		if (any == false) {
			*bounds = r[i];
			any = true;
			continue;
		}
		bounds->x0 = min(bounds->x0, r[i].x0);
		bounds->y0 = min(bounds->y0, r[i].y0);
		bounds->x1 = max(bounds->x1, r[i].x1);
		bounds->y1 = max(bounds->y1, r[i].y1);
	}
	free(r);
	return true;
}

/* exported interface documented in html/geometry.h */
bool html_element_bounds(html_content *c, dom_node *element,
		struct rect *bounds)
{
	return element_bounds(c, element, true, bounds);
}

/** The room scrollbars take in a box, as html_redraw_box() makes them */
static void scrollbar_room(const struct box *box, int *right, int *bottom)
{
	enum css_overflow_e x = box_overflow_x(box), y = box_overflow_y(box);

	*right = *bottom = 0;
	if (is_wrapper(box) || box->type == BOX_TABLE || box->parent == NULL)
		return;
	if (y == CSS_OVERFLOW_SCROLL || (y == CSS_OVERFLOW_AUTO &&
			box_bar_room(box, RIGHT) != 0))
		*right = SCROLLBAR_WIDTH;
	if (x == CSS_OVERFLOW_SCROLL || (x == CSS_OVERFLOW_AUTO &&
			box_bar_room(box, BOTTOM) != 0))
		*bottom = SCROLLBAR_WIDTH;
}

static bool float_extent(const css_unit_ctx *unit_len_ctx,
		struct box *container, struct box *flt, int x, int y,
		struct rect *r);

static void add_to(struct rect *r, const struct rect *more)
{
	r->x0 = min(r->x0, more->x0);
	r->y0 = min(r->y0, more->y0);
	r->x1 = max(r->x1, more->x1);
	r->y1 = max(r->y1, more->y1);
}

/** Whether the window has a box, and not what it is in */
static bool is_in_window(const struct box *box)
{
	return box->style != NULL && css_computed_position(box->style) ==
			CSS_POSITION_FIXED && (box->flags & FIXED_WITHIN) == 0;
}

/**
 * What of the page a box and all in it cover, where they show
 *
 * \param x, y  The place of the box, in what r is to be of
 * \return false if that is nothing
 */
static bool extent(const css_unit_ctx *unit_len_ctx, struct box *box,
		int x, int y, struct rect *r)
{
	struct box_transform t;
	struct box *child;
	struct rect in, of;

	if (is_in_window(box) || (box_is_transformed(box) &&
			box_transform_is_flat(unit_len_ctx, box)))
		return false;
	r->x0 = x - box->border[LEFT].width;
	r->y0 = y - box->border[TOP].width;
	r->x1 = x + box->padding[LEFT] + box->width + box->padding[RIGHT] +
			box->border[RIGHT].width;
	r->y1 = y + box->padding[TOP] + box->height + box->padding[BOTTOM] +
			box->border[BOTTOM].width;
	in = *r;
	if (box->object != NULL) {
		in.x1 = max(in.x1, x + box->descendant_x1);
		in.y1 = max(in.y1, y + box->descendant_y1);
	}
	for (child = box->object != NULL ? NULL : box->children; child != NULL;
	     child = child->next) {
		if (is_float(child) == false && child->width != UNKNOWN_WIDTH &&
				extent(unit_len_ctx, child, x + child->x,
					y + child->y, &of))
			add_to(&in, &of);
	}
	for (child = box->object != NULL ? NULL : box->float_children;
	     child != NULL; child = child->next_float) {
		if (float_extent(unit_len_ctx, box, child, x, y, &of))
			add_to(&in, &of);
	}
	if (box_overflow_x(box) == CSS_OVERFLOW_VISIBLE) {
		r->x0 = in.x0;
		r->x1 = in.x1;
	}
	if (box_overflow_y(box) == CSS_OVERFLOW_VISIBLE) {
		r->y0 = in.y0;
		r->y1 = in.y1;
	}
	if (box_transform_rest(unit_len_ctx, box, x, y, 1, &t)) {
		struct rect flat = *r;
		bool any = false;
		int i;

		/* A corner that is behind who looks counts for nothing: what
		 * leads there goes on without end, and nobody scrolls that far
		 * (as Chrome has it) */
		for (i = 0; i < 4; i++) {
			struct rect at;
			double to_x, to_y;

			if (box_transform_point(&t, i & 1 ? flat.x1 : flat.x0,
					i & 2 ? flat.y1 : flat.y0, &to_x,
					&to_y) == false)
				continue;
			at.x0 = at.x1 = i & 1 ? flat.x1 : flat.x0;
			at.y0 = at.y1 = i & 2 ? flat.y1 : flat.y0;
			box_transform_rect(&t, &at);
			if (any)
				add_to(r, &at);
			else
				*r = at;
			any = true;
		}
		return any && r->x0 < r->x1 && r->y0 < r->y1;
	}
	return true;
}

/** That of a float, which a box between it and its container can paint */
static bool float_extent(const css_unit_ctx *unit_len_ctx,
		struct box *container, struct box *flt, int x, int y,
		struct rect *r)
{
	int page_x, page_y;

	if (extent(unit_len_ctx, flt, x + flt->x, y + flt->y, r) == false)
		return false;
	if ((flt->flags & FLOAT_WITHIN) == 0)
		return true;
	/* by where the container is in the page */
	box_coords(container, &page_x, &page_y);
	page_x -= x;
	page_y -= y;
	r->x0 += page_x;
	r->x1 += page_x;
	r->y0 += page_y;
	r->y1 += page_y;
	box_transform_to_page(unit_len_ctx, flt->parent, container, 0, r);
	r->x0 -= page_x;
	r->x1 -= page_x;
	r->y0 -= page_y;
	r->y1 -= page_y;
	return r->x0 < r->x1 && r->y0 < r->y1;
}

/** Whether a box or one within it shows elsewhere than it was laid out */
static bool any_transformed(const struct box *box)
{
	return box_is_transformed(box) || (box->flags & FLOAT_WITHIN) != 0;
}

/** The right and bottom ends of what is in a box, from its padding edge */
static void contents_end(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *x1, int *y1)
{
	struct box *child;
	struct rect r;

	for (child = box->children; child != NULL; child = child->next) {
		int x = child->x, y = child->y;

		if (is_float(child))
			continue;	/* see below */
		if (child->type == BOX_INLINE_CONTAINER) {
			int cx = 0, cy = 0;

			contents_end(unit_len_ctx, child, &cx, &cy);
			*x1 = max(*x1, x + cx);
			*y1 = max(*y1, y + max(cy, child->height));
			continue;
		}
		if (child->width == UNKNOWN_WIDTH)
			continue;
		if (any_transformed(child)) {
			if (extent(unit_len_ctx, child, x, y, &r)) {
				*x1 = max(*x1, r.x1);
				*y1 = max(*y1, r.y1);
			}
		} else if (box_overflow_x(child) == CSS_OVERFLOW_VISIBLE &&
				child->type != BOX_INLINE &&
				child->type != BOX_TEXT) {
			*x1 = max(*x1, x + child->descendant_x1);
			*y1 = max(*y1, y + child->descendant_y1);
		} else {
			*x1 = max(*x1, x + child->padding[LEFT] +
					child->width + child->padding[RIGHT] +
					child->border[RIGHT].width);
			*y1 = max(*y1, y + child->padding[TOP] +
					child->height +
					child->padding[BOTTOM] +
					child->border[BOTTOM].width);
		}
	}
	for (child = box->float_children; child != NULL;
	     child = child->next_float) {
		if (any_transformed(child)) {
			if (float_extent(unit_len_ctx, (struct box *) box,
					child, 0, 0, &r)) {
				*x1 = max(*x1, r.x1);
				*y1 = max(*y1, r.y1);
			}
			continue;
		}
		*x1 = max(*x1, child->x + child->descendant_x1);
		*y1 = max(*y1, child->y + child->descendant_y1);
	}
}

/* exported interface documented in html/geometry.h */
void html_contents_end(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *x1, int *y1)
{
	const struct box *c;
	int right, bottom;

	contents_end(unit_len_ctx, box, x1, y1);
	if (box->style == NULL ||
			(box_overflow_x(box) == CSS_OVERFLOW_VISIBLE &&
			box_overflow_y(box) == CSS_OVERFLOW_VISIBLE))
		return;

	right = box->padding[RIGHT] - box_bar_room(box, RIGHT);
	bottom = box->padding[BOTTOM] - box_bar_room(box, BOTTOM);
	for (c = box->children; c != NULL; c = c->next) {
		if (is_float(c) || c->width == UNKNOWN_WIDTH ||
				(c->style != NULL &&
				c->type != BOX_INLINE_CONTAINER &&
				(css_computed_position(c->style) ==
					CSS_POSITION_ABSOLUTE ||
				css_computed_position(c->style) ==
					CSS_POSITION_FIXED)))
			continue;
		if (c->type == BOX_INLINE_CONTAINER) {
			int cx = 0, cy = 0;

			contents_end(unit_len_ctx, c, &cx, &cy);
			*x1 = max(*x1, c->x + cx + right);
			*y1 = max(*y1, c->y + c->height + bottom);
		} else {
			*x1 = max(*x1, c->x + c->padding[LEFT] + c->width +
					c->padding[RIGHT] +
					c->border[RIGHT].width + right);
			*y1 = max(*y1, c->y + c->padding[TOP] + c->height +
					c->padding[BOTTOM] +
					c->border[BOTTOM].width +
					max(c->margin[BOTTOM], 0) + bottom);
		}
	}
}

/* exported interface documented in html/geometry.h */
void html_page_end(const css_unit_ctx *unit_len_ctx, struct box *box,
		int x, int y, int *x1, int *y1)
{
	struct box *child;
	struct rect r;
	int in_x1, in_y1;

	if (is_in_window(box) || (box_is_transformed(box) == false &&
			x + box->descendant_x1 <= *x1 &&
			y + box->descendant_y1 <= *y1))
		return;
	if (box_is_transformed(box)) {
		if (extent(unit_len_ctx, box, x, y, &r)) {
			*x1 = max(*x1, r.x1);
			*y1 = max(*y1, r.y1);
		}
		return;
	}
	if (box->object != NULL) {
		*x1 = max(*x1, x + box->descendant_x1);
		*y1 = max(*y1, y + box->descendant_y1);
		return;
	}
	*x1 = max(*x1, x + box->padding[LEFT] + box->width +
			box->padding[RIGHT] + box->border[RIGHT].width);
	*y1 = max(*y1, y + box->padding[TOP] + box->height +
			box->padding[BOTTOM] + box->border[BOTTOM].width);

	in_x1 = *x1;
	in_y1 = *y1;
	for (child = box->children; child != NULL; child = child->next) {
		if (is_float(child) == false && child->width != UNKNOWN_WIDTH)
			html_page_end(unit_len_ctx, child, x + child->x,
					y + child->y, &in_x1, &in_y1);
	}
	for (child = box->float_children; child != NULL;
	     child = child->next_float) {
		if ((child->flags & FLOAT_WITHIN) == 0) {
			html_page_end(unit_len_ctx, child, x + child->x,
					y + child->y, &in_x1, &in_y1);
		} else if (float_extent(unit_len_ctx, box, child, x, y, &r)) {
			in_x1 = max(in_x1, r.x1);
			in_y1 = max(in_y1, r.y1);
		}
	}
	if (box_overflow_x(box) == CSS_OVERFLOW_VISIBLE)
		*x1 = in_x1;
	if (box_overflow_y(box) == CSS_OVERFLOW_VISIBLE)
		*y1 = in_y1;
}

/* exported interface documented in html/geometry.h */
void html_scroll_size(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *width, int *height)
{
	int right, bottom, x1 = 0, y1 = 0;
	int w = box->padding[LEFT] + box->width + box->padding[RIGHT];
	int h = box->padding[TOP] + box->height + box->padding[BOTTOM];

	scrollbar_room(box, &right, &bottom);
	w -= right;
	h -= bottom;
	html_contents_end(unit_len_ctx, box, &x1, &y1);
	*width = max(w, x1);
	*height = max(h, y1);
}

static bool is_positioned(const struct box *box)
{
	return box->style != NULL && css_computed_position(box->style) !=
			CSS_POSITION_STATIC;
}

/** Whether a box contains what is absolute in it */
static bool contains_absolute(const struct box *box)
{
	return is_positioned(box) || box_is_transformed(box);
}

/* exported interface documented in html/geometry.h */
dom_node *html_offset_parent(html_content *c, dom_node *element)
{
	struct box *box = current_box(c, element);
	dom_node *n;
	bool in_table;

	if (box == NULL || is_root(c, element) ||
			is_tag(element, DOM_HTML_ELEMENT_TYPE_BODY) ||
			(css_computed_position(box->style) ==
					CSS_POSITION_FIXED &&
			(box->flags & FIXED_WITHIN) == 0))
		return NULL;

	in_table = is_positioned(box) == false;
	n = parent_element(element);
	while (n != NULL) {
		struct box *above = box_for_node(n);
		dom_node *next;

		if ((above != NULL && contains_absolute(above)) ||
				is_tag(n, DOM_HTML_ELEMENT_TYPE_BODY) ||
				(in_table && (is_tag(n,
					DOM_HTML_ELEMENT_TYPE_TD) ||
				is_tag(n, DOM_HTML_ELEMENT_TYPE_TH) ||
				is_tag(n, DOM_HTML_ELEMENT_TYPE_TABLE))))
			return n;
		next = parent_element(n);
		dom_node_unref(n);
		n = next;
	}
	return NULL;
}

/* exported interface documented in html/geometry.h */
void html_element_metrics(html_content *c, dom_node *element,
		struct html_metrics *m)
{
	struct box *box = current_box(c, element), *above, *b;
	struct rect bounds, *r;
	dom_node *parent;
	int sx, sy, right, bottom, x = 0, y = 0;

	memset(m, 0, sizeof(*m));
	if (box == NULL)
		return;

	/* not as transforms show it (CSSOM View 7) */
	element_bounds(c, element, false, &bounds);
	m->offset_width = bounds.x1 - bounds.x0;
	m->offset_height = bounds.y1 - bounds.y0;

	/* CSSOM View 7: from the first box of the element to the padding edge
	 * of the offset parent, or to the start of the page for a body that
	 * is not positioned */
	html_window_scrolled(c, &sx, &sy);
	parent = html_offset_parent(c, element);
	above = parent != NULL ? box_for_node(parent) : NULL;
	if (above != NULL && (contains_absolute(above) ||
			is_tag(parent, DOM_HTML_ELEMENT_TYPE_BODY) == false)) {
		box_coords(above, &x, &y);
		x -= box_scrolled_x(above);
		y -= box_scrolled_y(above);
	} else {
		above = NULL;
	}
	/* Its transform and the scrolling between the two move the element, not
	 * its offset */
	if (box_is_transformed(box)) {
		int tx, ty;

		box_transform_shift(&c->unit_len_ctx, box, &tx, &ty);
		x += tx;
		y += ty;
	}
	for (b = container(box); b != NULL && b != above; b = container(b)) {
		x -= box_scrolled_x(b);
		y -= box_scrolled_y(b);
	}
	if (is_tag(element, DOM_HTML_ELEMENT_TYPE_BODY) == false &&
			element_rects(c, element, false, &r) > 0) {
		m->offset_left = r[0].x0 + sx - x;
		m->offset_top = r[0].y0 + sy - y;
		free(r);
	}
	if (parent != NULL)
		dom_node_unref(parent);

	if (html_scrolls_window(c, element)) {
		html_window_size(c, &m->client_width, &m->client_height);
		m->scroll_width = max(m->client_width, c->base.width);
		m->scroll_height = max(m->client_height, c->base.height);
		return;
	}
	if (is_wrapper(box))
		return;

	scrollbar_room(box, &right, &bottom);
	m->client_left = box->border[LEFT].width;
	m->client_top = box->border[TOP].width;
	m->client_width = box->padding[LEFT] + box->width +
			box->padding[RIGHT] - right;
	m->client_height = box->padding[TOP] + box->height +
			box->padding[BOTTOM] - bottom;
	html_scroll_size(&c->unit_len_ctx, box, &m->scroll_width, &m->scroll_height);
}

/* exported interface documented in html/geometry.h */
void html_element_content_size(html_content *c, dom_node *element,
		int *left, int *top, int *width, int *height)
{
	struct box *box = current_box(c, element);
	int right, bottom;

	*left = *top = *width = *height = 0;
	if (box == NULL || is_wrapper(box))
		return;
	scrollbar_room(box, &right, &bottom);
	*left = box->padding[LEFT];
	*top = box->padding[TOP];
	*width = max(0, box->width - max(0, right - box->padding[RIGHT]));
	*height = max(0, box->height - max(0, bottom - box->padding[BOTTOM]));
}

/* ── Scrolling ────────────────────────────────────────────────────────── */

static bool can_scroll(const struct box *box)
{
	return is_wrapper(box) == false && box->type != BOX_TABLE &&
			(box_overflow_x(box) != CSS_OVERFLOW_VISIBLE ||
			box_overflow_y(box) != CSS_OVERFLOW_VISIBLE);
}

static void scroll_box_to(html_content *c, struct box *box, int x, int y)
{
	int right, bottom, width, height;
	int had_x = box_scrolled_x(box), had_y = box_scrolled_y(box);

	if (can_scroll(box) == false)
		return;
	scrollbar_room(box, &right, &bottom);
	html_scroll_size(&c->unit_len_ctx, box, &width, &height);
	width -= box->padding[LEFT] + box->width + box->padding[RIGHT] - right;
	height -= box->padding[TOP] + box->height + box->padding[BOTTOM] -
			bottom;
	x = box_overflow_x(box) == CSS_OVERFLOW_VISIBLE ? 0 :
			max(0, min(x, width));
	y = box_overflow_y(box) == CSS_OVERFLOW_VISIBLE ? 0 :
			max(0, min(y, height));
	if (x == had_x && y == had_y)
		return;

	/* A box that is yet to be painted has no scrollbars, nor has one
	 * that hides what does not fit */
	if (box->scroll_x != NULL)
		scrollbar_set(box->scroll_x, x, false);
	else
		box->scroll_to_x = x;
	if (box->scroll_y != NULL)
		scrollbar_set(box->scroll_y, y, false);
	else
		box->scroll_to_y = y;
	html__redraw_a_box(c, box);
	html_was_scrolled(c, box);
}

/* exported interface documented in html/geometry.h */
void html_element_scrolled(html_content *c, dom_node *element, int *x, int *y)
{
	struct box *box;

	*x = *y = 0;
	if (html_scrolls_window(c, element)) {
		html_window_scrolled(c, x, y);
		return;
	}
	box = current_box(c, element);
	if (box != NULL) {
		*x = box_scrolled_x(box);
		*y = box_scrolled_y(box);
	}
}

/* exported interface documented in html/geometry.h */
void html_element_scroll_to(html_content *c, dom_node *element, int x, int y)
{
	struct box *box;

	if (html_scrolls_window(c, element)) {
		html_window_scroll_to(c, x, y);
		return;
	}
	box = current_box(c, element);
	if (box != NULL)
		scroll_box_to(c, box, x, y);
}

/** How far to scroll for something from a to b to be in view from 0 to size */
static int distance(int a, int b, int size, enum html_align align)
{
	switch (align) {
	case HTML_ALIGN_START:
		return a;
	case HTML_ALIGN_CENTER:
		return (a + b - size) / 2;
	case HTML_ALIGN_END:
		return b - size;
	default:
		break;
	}
	/* CSSOM View 6.1: the least that shows it */
	if ((a < 0 && b > size) || (a >= 0 && b <= size))
		return 0;
	if ((a < 0 && b - a <= size) || (b > size && b - a >= size))
		return a;
	return b - size;
}

/* exported interface documented in html/geometry.h */
void html_scroll_into_view(html_content *c, dom_node *element,
		enum html_align block, enum html_align inline_align)
{
	struct box *box = current_box(c, element);
	int width, height, x, y, right, bottom;
	struct rect r;

	if (box == NULL)
		return;

	for (box = container(box); box != NULL; box = container(box)) {
		struct rect in;

		if (can_scroll(box) == false || box->parent == NULL)
			continue;
		html_element_bounds(c, element, &r);
		border_box(box, &in);
		html_window_scrolled(c, &x, &y);
		in.x0 += box->border[LEFT].width - x;
		in.y0 += box->border[TOP].width - y;
		scrollbar_room(box, &right, &bottom);
		scroll_box_to(c, box, box_scrolled_x(box) + distance(
				r.x0 - in.x0, r.x1 - in.x0,
				box->padding[LEFT] + box->width +
				box->padding[RIGHT] - right, inline_align),
				box_scrolled_y(box) + distance(
				r.y0 - in.y0, r.y1 - in.y0,
				box->padding[TOP] + box->height +
				box->padding[BOTTOM] - bottom, block));
	}

	html_element_bounds(c, element, &r);
	html_window_size(c, &width, &height);
	html_window_scrolled(c, &x, &y);
	html_window_scroll_to(c, x + distance(r.x0, r.x1, width, inline_align),
			y + distance(r.y0, r.y1, height, block));
}

/* ── What is where ────────────────────────────────────────────────────── */

/** The element whose box it is, or that the text in it belongs to */
static dom_node *element_of(const struct box *box)
{
	const struct box *b;

	if (box->text_parent != NULL)
		return box->text_parent;
	if (box->type == BOX_TEXT) {
		/* An inline element stands before the text it is around */
		int closed = 0;

		for (b = box->prev; b != NULL; b = b->prev) {
			if (b->type == BOX_INLINE_END)
				closed++;
			else if (b->type == BOX_INLINE && b->inline_end != NULL
					&& closed-- == 0)
				return b->node;
		}
	}
	if (is_float(box))
		box = box->children;
	while (box != NULL && box->node == NULL)
		box = box->parent;
	return box != NULL ? box->node : NULL;
}

/* exported interface documented in html/geometry.h */
dom_node *html_element_at(html_content *c, int x, int y)
{
	const struct box *layer;
	struct box *box;
	int width, height, sx, sy, box_x = 0, box_y = 0;
	dom_node *found;

	if (html_update_layout(c) == false)
		return NULL;
	html_window_size(c, &width, &height);
	if (x < 0 || y < 0 || x >= width || y >= height)
		return NULL;
	html_window_scrolled(c, &sx, &sy);

	x += sx;
	y += sy;
	layer = box_layer_at_point(&c->unit_len_ctx, c->layout, sx, sy, &x, &y);
	found = c->layout->node;
	for (box = c->layout; box != NULL; box = box_at_point(&c->unit_len_ctx,
			box, layer, x, y, &box_x, &box_y)) {
		dom_node *n;

		if (box_can_be_hit(box) == false)
			continue;
		n = element_of(box);
		if (n != NULL)
			found = n;
	}
	return found != NULL ? dom_node_ref(found) : NULL;
}

/* exported interface documented in html/geometry.h */
bool html_clip_to_ancestors(html_content *c, dom_node *element,
		dom_node *root, struct rect *r)
{
	dom_node *n = parent_element(element);

	while (n != NULL && n != root) {
		struct box *box = box_for_node(n);
		dom_node *next;

		if (box != NULL && box->parent != NULL && can_scroll(box)) {
			struct rect in;
			int sx, sy;

			box_bounds(box, &in);
			html_window_scrolled(c, &sx, &sy);
			r->x0 = max(r->x0, in.x0 - sx);
			r->y0 = max(r->y0, in.y0 - sy);
			r->x1 = min(r->x1, in.x1 - sx);
			r->y1 = min(r->y1, in.y1 - sy);
		}
		next = parent_element(n);
		dom_node_unref(n);
		n = next;
	}
	if (n != NULL)
		dom_node_unref(n);
	/* touching counts */
	return r->x0 <= r->x1 && r->y0 <= r->y1;
}

/* ── Events ───────────────────────────────────────────────────────────── */

/** Fire scroll at what was scrolled since the last time (scheduled callback) */
static void fire_scroll_events(void *pw)
{
	html_content *c = pw;
	unsigned int i, n = c->scrolled_count;
	dom_node **scrolled = c->scrolled;

	c->scrolled = NULL;
	c->scrolled_count = 0;
	for (i = 0; i < n; i++) {
		/* CSSOM View 13: only that of the page bubbles */
		fire_generic_dom_event(corestring_dom_scroll, scrolled[i],
				scrolled[i] == (dom_node *) c->document, false);
		dom_node_unref(scrolled[i]);
	}
	free(scrolled);
}

/* exported interface documented in html/geometry.h */
void html_was_scrolled(html_content *c, struct box *box)
{
	dom_node *n = box != NULL ? box->node : (dom_node *) c->document;
	dom_node **scrolled;
	unsigned int i;

	if (n == NULL || c->jsthread == NULL)
		return;
	js_layout_changed(c->jsthread);
	for (i = 0; i < c->scrolled_count; i++) {
		if (c->scrolled[i] == n)
			return;
	}
	scrolled = realloc(c->scrolled, (i + 1) * sizeof(*scrolled));
	if (scrolled == NULL)
		return;
	c->scrolled = scrolled;
	c->scrolled[c->scrolled_count++] = dom_node_ref(n);
	guit->misc->schedule(0, fire_scroll_events, c);
}

/* exported interface documented in html/geometry.h */
void html_scroll_events_free(html_content *c)
{
	guit->misc->schedule(-1, fire_scroll_events, c);
	while (c->scrolled_count > 0)
		dom_node_unref(c->scrolled[--c->scrolled_count]);
	free(c->scrolled);
	c->scrolled = NULL;
}

/* exported interface documented in html/geometry.h */
void html_fixed_shift(html_content *c, const struct box *box, int *x, int *y)
{
	*x = *y = 0;
	if (box_in_fixed(box))
		html_window_scrolled(c, x, y);
}

/* exported interface documented in html/geometry.h */
void html_box_coords(html_content *c, struct box *box, int *x, int *y)
{
	int sx, sy;

	html_fixed_shift(c, box, &sx, &sy);
	box_coords(box, x, y);
	*x += sx;
	*y += sy;
}

/* exported interface documented in html/geometry.h */
void html_point_into(html_content *c, struct box *box, int *x, int *y)
{
	int sx, sy;

	html_fixed_shift(c, box, &sx, &sy);
	*x -= sx;
	*y -= sy;
	box_transform_into(&c->unit_len_ctx, box, x, y);
}
