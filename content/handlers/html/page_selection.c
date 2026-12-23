/*
 * The selection of a page, as places in its document (Selection API)
 *
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <stdio.h>
#include <stdlib.h>
#include <dom/dom.h>

#include "utils/corestrings.h"
#include "utils/utils.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "netsurf/plot_style.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "desktop/gui_internal.h"
#include "desktop/selection.h"

#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/font.h"
#include "html/geometry.h"
#include "html/html.h"
#include "html/interaction.h"
#include "html/page_selection.h"
#include "html/range.h"
#include "html/textselection.h"
#include "html/transform.h"

static bool is_laid_out(const html_content *c)
{
	return c->layout != NULL && c->reflowing == false &&
			c->dom_changed == false && c->layout_wanted == false;
}

/** Remember what html->sel is, to see when the user changes it */
static void look(html_content *c)
{
	selection_get_position(c->sel, &c->selection_seen[0],
			&c->selection_seen[1]);
}

/** What is selected, also where the page is not told of */
static const struct html_range *chosen(const html_content *c)
{
	return c->selection_within != NULL ? c->selection_within :
			c->selection_range;
}

/** Have html->sel be what the range is in these boxes */
static void show(html_content *c)
{
	const struct html_range *r = chosen(c);
	const bool dragging = selection_dragging(c->sel);
	union html_selection_owner owner = { .none = false };
	unsigned int start, end;

	c->selection_to_show = false;
	c->selection_showing = true;
	if (r != NULL && c->selection_hidden == false && html_textselection_find(c, r->start, r->end, &start,
			&end) && (start != end || dragging)) {
		selection_set_position(c->sel, start, end);
	} else {
		selection_clear(c->sel, true);
		/* else it would go on from the start of the page */
		selection_drag_end(c->sel);
	}
	look(c);
	if (selection_active(c->sel) &&
			c->selection_type == HTML_SELECTION_TEXTAREA) {
		/* the field keeps its own */
		c->selection_type = HTML_SELECTION_SELF;
		c->selection_owner = owner;
	} else if (selection_active(c->sel)) {
		html_set_selection(c, HTML_SELECTION_SELF, owner, true);
	} else if (c->selection_type == HTML_SELECTION_SELF) {
		owner.none = true;
		html_set_selection(c, HTML_SELECTION_NONE, owner, true);
	}
	c->selection_showing = false;
}

/** Show it, and tell the page (scheduled callback) */
static void selection_task(void *pw)
{
	html_content *c = pw;

	html_selection_settle(c);
	if (c->selection_to_tell) {
		c->selection_to_tell = false;
		fire_generic_dom_event(corestring_dom_selectionchange,
				(dom_node *) c->document, false, false);
	}
}

static void drop_within(html_content *c)
{
	if (c->selection_within == NULL)
		return;
	c->selection_within->selected_in = NULL;
	html_range_unref(c->selection_within);
	c->selection_within = NULL;
}

/** The page hears of it once, however often it changes until then */
static void tell(html_content *c)
{
	if (c->jsthread != NULL)
		c->selection_to_tell = true;
	guit->misc->schedule(0, selection_task, c);
}

/* exported interface documented in html/page_selection.h */
void html_selection_moved(html_content *c)
{
	c->selection_to_show = true;
	tell(c);
}

/* exported interface documented in html/page_selection.h */
void html_selection_changed(html_content *c)
{
	if (c->selection_within != NULL)
		drop_within(c);
	c->selection_hidden = false;
	html_selection_moved(c);
}

/* exported interface documented in html/page_selection.h */
void html_selection_settle(html_content *c)
{
	if (c->selection_to_show && is_laid_out(c))
		show(c);
}

/* exported interface documented in html/page_selection.h */
void html_selection_laid_out(html_content *c)
{
	if (c->selection_range != NULL || c->selection_to_show)
		show(c);
}

/** Have another range be the selected one */
static void take(html_content *c, struct html_range *r)
{
	struct html_range *had = c->selection_range;

	drop_within(c);
	if (r != NULL) {
		html_range_ref(r);
		r->selected_in = c;
	}
	c->selection_range = r;
	if (had != NULL) {
		if (had != r)
			had->selected_in = NULL;
		html_range_unref(had);
	}
}

/* exported interface documented in html/page_selection.h */
void html_selection_set(html_content *c, struct html_range *r, bool backwards)
{
	if (r == c->selection_range && backwards == c->selection_backwards)
		return;
	take(c, r);
	c->selection_backwards = backwards;
	html_selection_changed(c);
}

/** Bring a place in a shadow tree out to before, or after, its host */
static struct html_point out_of_shadow(struct html_point p, bool after)
{
	dom_node *root = p.node, *up;
	struct dom_shadow_root *shadow;

	while (root != NULL) {
		shadow = dom_node_as_shadow_root(root);
		if (shadow != NULL) {
			dom_node *host = dom_shadow_root_host(shadow);

			up = NULL;
			if (host != NULL)
				dom_node_get_parent_node(host, &up);
			if (up == NULL)
				break;
			p.node = up;
			p.offset = html_node_index(host) + after;
		} else if (dom_node_get_parent_node(root, &up) != DOM_NO_ERR ||
				up == NULL) {
			break;
		}
		dom_node_unref(up);	/* what is in it holds it */
		root = up;
	}
	return p;
}

/** The user selected this; a range that script has stays as it is */
static void put(html_content *c, struct html_point start,
		struct html_point end, bool backwards)
{
	struct html_range *r = c->selection_range, *within;
	const struct html_range *now = chosen(c);
	const bool caret = start.node == end.node && start.offset == end.offset;

	if (html_point_compare(start, end, true) == 1) {
		/* laid out in another order than in the document */
		struct html_point first = end;

		end = start;
		start = first;
		backwards = !backwards;
	}
	if (now != NULL && now->start.node == start.node &&
			now->start.offset == start.offset &&
			now->end.node == end.node &&
			now->end.offset == end.offset &&
			backwards == c->selection_backwards)
		return;

	within = html_range_create(start, end);
	r = html_range_create(out_of_shadow(start, false),
			out_of_shadow(end, caret == false));
	if (within == NULL || r == NULL) {
		if (within != NULL)
			html_range_unref(within);
		if (r != NULL)
			html_range_unref(r);
		return;
	}
	take(c, r);
	if (r->start.node != start.node || r->end.node != end.node) {
		within->selected_in = c;
		c->selection_within = within;
	} else {
		html_range_unref(within);
	}
	html_range_unref(r);
	c->selection_backwards = backwards;
	c->selection_hidden = false;
	tell(c);
}

/** Leave only one end of it */
static void collapse(html_content *c)
{
	const struct html_range *r = c->selection_range;
	struct html_point at;

	if (r == NULL)
		return;
	at = c->selection_backwards ? r->start : r->end;
	put(c, at, at, false);
}

/* exported interface documented in html/page_selection.h */
void html_selection_by_user(html_content *c)
{
	const unsigned int seen_start = c->selection_seen[0];
	const unsigned int seen_end = c->selection_seen[1];
	struct html_point start, end;
	unsigned int from, to;

	look(c);
	from = c->selection_seen[0];
	to = c->selection_seen[1];
	if (from == seen_start && to == seen_end)
		return;

	if (selection_active(c->sel) == false &&
			selection_dragging(c->sel) == false) {
		collapse(c);
	} else if (html_textselection_point(c, from, true, &start)) {
		if (from == to || html_textselection_point(c, to, false,
				&end) == false ||
				html_point_compare(start, end, true) == 1)
			end = start;	/* only what the page does not have */
		put(c, start, end, from != to &&
				selection_dragging_start(c->sel));
	}
}

/* exported interface documented in html/page_selection.h */
void html_selection_caret(html_content *c, const struct box *box,
		size_t offset)
{
	struct html_point at;

	look(c);
	if (box != NULL && html_textselection_point_in(box, offset, &at))
		put(c, at, at, false);
	else if (c->selection_range != NULL)
		html_selection_set(c, NULL, false);
}

/* exported interface documented in html/page_selection.h */
void html_selection_left(html_content *c, dom_node *field)
{
	struct html_point at = { NULL, 0 };

	if (c->selection_showing || c->selection_range == NULL)
		return;
	look(c);
	if (field != NULL)
		dom_node_get_parent_node(field, &at.node);
	if (at.node == NULL) {
		collapse(c);
		return;
	}
	at.offset = html_node_index(field);
	put(c, at, at, false);
	dom_node_unref(at.node);
}

/* exported interface documented in html/page_selection.h */
void html_selection_hide(html_content *c)
{
	look(c);
	c->selection_hidden = true;
}

/* exported interface documented in html/page_selection.h */
bool html_selection_text(html_content *c, char **text)
{
	const struct html_range *r;
	unsigned int start, end;

	*text = NULL;
	if (c->selection_range == NULL)
		return true;
	if (html_update_layout(c) == false)
		return c->selection_range == NULL;
	r = chosen(c);		/* a frame that was taken away has none now */
	if (r != NULL && html_textselection_find(c, r->start, r->end, &start, &end) &&
			start != end)
		*text = selection_text_between(&c->base, start, end,
				html_textselection_copy_document);
	return true;
}

/* exported interface documented in html/page_selection.h */
void html_selection_free(html_content *c)
{
	guit->misc->schedule(-1, selection_task, c);
	c->selection_to_show = c->selection_to_tell = false;
	take(c, NULL);
}

/* ── Where a range is ──────────────────────────────────────────────────── */

struct rects {
	struct rect *list;
	unsigned int n;
};

static void add(struct rects *to, const struct rect *r, unsigned int n)
{
	struct rect *list = realloc(to->list, (to->n + n) * sizeof(*list));
	unsigned int i;

	if (list == NULL)
		return;
	to->list = list;
	for (i = 0; i < n; i++)
		list[to->n++] = r[i];
}

/** Add those of the elements that are whole within two places */
static void add_elements(html_content *c, struct html_point start,
		struct html_point end, struct rects *to)
{
	struct html_span span;
	dom_node *n;

	if (html_span_of(start, end, &span) == false)
		return;
	if (span.first != NULL) {
		struct html_point last = { span.first,
				html_node_length(span.first) };

		add_elements(c, start, last, to);
	}
	for (n = span.begin; n != NULL && n != span.stop; n = html_next(n)) {
		dom_node_type type;
		struct rect *r;
		unsigned int count;

		if (dom_node_get_node_type(n, &type) != DOM_NO_ERR ||
				type != DOM_ELEMENT_NODE)
			continue;
		count = html_element_rects(c, n, &r);
		if (count != 0)
			add(to, r, count);
		free(r);
	}
	if (span.last != NULL) {
		struct html_point first = { span.last, 0 };

		add_elements(c, first, end, to);
	}
}

struct text_rects {
	html_content *c;
	struct rects *to;
	int sx, sy;
};

/** Add the place of a part of a text box */
static void add_text(struct box *box, size_t from, size_t to, void *pw)
{
	struct text_rects *t = pw;
	plot_font_style_t style;
	struct rect r;
	int left = 0, width = 0;

	font_plot_style_from_css(&t->c->unit_len_ctx, box->style, &style);
	t->c->font_func->width(&style, box->text, from, &left);
	t->c->font_func->width(&style, box->text, to, &width);
	if ((box->flags & HYPHENATED) && to == box->length) {
		int hyphen = 0;

		t->c->font_func->width(&style, "-", 1, &hyphen);
		width += hyphen;
	}
	box_bounds(box, &r);
	r.x1 = r.x0 + width;
	r.x0 += left;
	box_transform_to_page(&t->c->unit_len_ctx, box, NULL, 0, &r);
	if (box_in_fixed(box) == false) {
		r.x0 -= t->sx;
		r.x1 -= t->sx;
		r.y0 -= t->sy;
		r.y1 -= t->sy;
	}
	add(t->to, &r, 1);
}

/* exported interface documented in html/page_selection.h */
unsigned int html_range_rects(html_content *c, const struct html_range *r,
		struct rect **rects)
{
	struct rects to = { NULL, 0 };
	struct text_rects text = { c, &to, 0, 0 };

	if (html_update_layout(c)) {
		html_window_scrolled(c, &text.sx, &text.sy);
		html_textselection_parts(c, r->start, r->end, add_text, &text);
		add_elements(c, r->start, r->end, &to);
	}
	*rects = to.list;
	return to.n;
}
