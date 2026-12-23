/*
 * Ranges of a document that follow its changes (DOM 5.5, "live range")
 *
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <stdlib.h>

#include "utils/corestrings.h"
#include "utils/utils.h"
#include "html/page_selection.h"
#include "html/range.h"

static struct html_range *ranges;	/* of all documents */
static dom_node *told_text;		/* html_ranges_text_is_told() */

/* ── Nodes, as borrowed: what they are in holds them ───────────────────── */

static dom_node *borrow(dom_node *n)
{
	if (n != NULL)
		dom_node_unref(n);
	return n;
}

static dom_node *parent_of(dom_node *n)
{
	dom_node *parent = NULL;

	dom_node_get_parent_node(n, &parent);
	return borrow(parent);
}

static dom_node *previous_of(dom_node *n)
{
	dom_node *previous = NULL;

	dom_node_get_previous_sibling(n, &previous);
	return borrow(previous);
}

/** The parent, or the host of a shadow root */
static dom_node *above(dom_node *n, bool composed)
{
	struct dom_shadow_root *root = composed ? dom_node_as_shadow_root(n) :
			NULL;

	return root != NULL ? (dom_node *) dom_shadow_root_host(root) :
			parent_of(n);
}

static uint32_t units(const char *text, size_t len)
{
	uint32_t n = 0;
	size_t i;

	for (i = 0; i < len; i++) {
		uint8_t c = text[i];

		if ((c & 0xc0) != 0x80)
			n += c >= 0xf0 ? 2 : 1;
	}
	return n;
}

/* exported interface documented in html/range.h */
uint32_t html_node_length(dom_node *node)
{
	dom_node_type type;
	dom_node *child = NULL;
	dom_string *data = NULL;
	uint32_t n = 0;

	if (dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
			type == DOM_DOCUMENT_TYPE_NODE)
		return 0;
	if (type == DOM_TEXT_NODE || type == DOM_COMMENT_NODE ||
			type == DOM_CDATA_SECTION_NODE ||
			type == DOM_PROCESSING_INSTRUCTION_NODE) {
		dom_node_get_node_value(node, &data);
		if (data != NULL) {
			n = units(dom_string_data(data),
					dom_string_byte_length(data));
			dom_string_unref(data);
		}
		return n;
	}
	dom_node_get_last_child(node, &child);
	return child == NULL ? 0 : html_node_index(borrow(child)) + 1;
}

/* exported interface documented in html/range.h */
uint32_t html_node_index(dom_node *node)
{
	uint32_t i = 0;

	while ((node = previous_of(node)) != NULL)
		i++;
	return i;
}

static bool is_in(dom_node *node, dom_node *top)
{
	while (node != NULL && node != top)
		node = parent_of(node);
	return node != NULL;
}

/** The nodes from the root of its tree to a node; NULL without memory */
static dom_node **path_of(dom_node *node, bool composed, uint32_t *length)
{
	dom_node **path, *n;
	uint32_t i = 0;

	for (n = node; n != NULL; n = above(n, composed))
		i++;
	*length = i;
	path = malloc(i * sizeof(*path));
	for (n = node; path != NULL && n != NULL; n = above(n, composed))
		path[--i] = n;
	return path;
}

static int compare(uint32_t a, uint32_t b)
{
	return a < b ? -1 : a > b;
}

/** As html_point_compare(), of what is at i in the paths, where they part */
static int compare_paths(dom_node **a, uint32_t na, uint32_t a_offset,
		dom_node **b, uint32_t nb, uint32_t b_offset, uint32_t i)
{
	dom_node *n;

	if (i == na)
		return a_offset <= html_node_index(b[i]) ? -1 : 1;
	if (i == nb)
		return html_node_index(a[i]) < b_offset ? -1 : 1;
	/* a shadow root is no child, and comes before them */
	if (parent_of(a[i]) == NULL)
		return -1;
	for (n = b[i]; n != NULL; n = previous_of(n))
		if (n == a[i])
			return -1;
	return 1;
}

/* exported interface documented in html/range.h */
int html_point_compare(struct html_point a, struct html_point b, bool composed)
{
	dom_node **pa, **pb;
	uint32_t na, nb, i = 0;
	int result = HTML_POINT_UNRELATED;

	if (a.node == b.node)
		return compare(a.offset, b.offset);

	pa = path_of(a.node, composed, &na);
	pb = path_of(b.node, composed, &nb);
	if (pa != NULL && pb != NULL && pa[0] == pb[0]) {
		while (i < na && i < nb && pa[i] == pb[i])
			i++;
		result = compare_paths(pa, na, a.offset, pb, nb, b.offset, i);
	}
	free(pa);
	free(pb);
	return result;
}

/* exported interface documented in html/range.h */
dom_node *html_next(dom_node *node)
{
	dom_node *next = NULL;

	dom_node_get_next_sibling(node, &next);
	return borrow(next);
}

/* exported interface documented in html/range.h */
dom_node *html_child_at(dom_node *node, uint32_t index)
{
	dom_node *child = NULL;

	dom_node_get_first_child(node, &child);
	for (borrow(child); child != NULL && index != 0; index--)
		child = html_next(child);
	return child;
}

/** The child of a node that another is or is in; NULL for the node itself */
static dom_node *branch_to(dom_node *top, dom_node *node)
{
	dom_node *below = NULL;

	for (; node != top; node = parent_of(node))
		below = node;
	return below;
}

/* exported interface documented in html/range.h */
bool html_span_of(struct html_point start, struct html_point end,
		struct html_span *span)
{
	dom_node *n = start.node;

	while (n != NULL && is_in(end.node, n) == false)
		n = parent_of(n);
	if (n == NULL)
		return false;
	span->around = n;
	span->first = branch_to(n, start.node);
	span->last = branch_to(n, end.node);
	if (span->first != NULL && span->first == span->last)
		return false;	/* n would not be the nearest */
	span->begin = span->first != NULL ? html_next(span->first) :
			html_child_at(n, start.offset);
	span->stop = span->last != NULL ? span->last :
			html_child_at(n, end.offset);
	if (span->begin == span->stop)
		span->begin = NULL;	/* none, also if both are the end */
	return true;
}

/* ── Ranges ────────────────────────────────────────────────────────────── */

/* exported interface documented in html/range.h */
struct html_range *html_range_create(struct html_point start,
		struct html_point end)
{
	struct html_range *r = calloc(1, sizeof(*r));

	if (r == NULL)
		return NULL;
	r->users = 1;
	r->start = start;
	r->end = end;
	dom_node_ref(start.node);
	dom_node_ref(end.node);
	r->next = ranges;
	r->at = &ranges;
	if (ranges != NULL)
		ranges->at = &r->next;
	ranges = r;
	return r;
}

/* exported interface documented in html/range.h */
struct html_range *html_range_ref(struct html_range *r)
{
	r->users++;
	return r;
}

/* exported interface documented in html/range.h */
void html_range_unref(struct html_range *r)
{
	if (--r->users != 0)
		return;
	*r->at = r->next;
	if (r->next != NULL)
		r->next->at = r->at;
	dom_node_unref(r->start.node);
	dom_node_unref(r->end.node);
	free(r);
}

static bool move(struct html_point *p, struct html_point to)
{
	dom_node *had = p->node;

	if (had == to.node && p->offset == to.offset)
		return false;
	dom_node_ref(to.node);
	*p = to;
	dom_node_unref(had);
	return true;
}

static void set(struct html_range *r, struct html_point start,
		struct html_point end, void (*tell)(struct html_content *))
{
	bool moved;

	/* one may be what only the other end holds */
	dom_node_ref(end.node);
	moved = move(&r->start, start);
	if ((move(&r->end, end) || moved) && r->selected_in != NULL)
		tell(r->selected_in);
	dom_node_unref(end.node);
}

/* exported interface documented in html/range.h */
void html_range_set(struct html_range *r, struct html_point start,
		struct html_point end)
{
	set(r, start, end, html_selection_changed);
}

/* exported interface documented in html/range.h */
void html_range_moved(struct html_range *r, struct html_point start,
		struct html_point end)
{
	set(r, start, end, html_selection_moved);
}

/* exported interface documented in html/range.h */
bool html_ranges_any(void)
{
	return ranges != NULL;
}

/* ── What the changes do to them ───────────────────────────────────────── */

/** Where a place is once the change was made */
typedef struct html_point (*mover)(struct html_point p, const void *change);

static void move_all(mover where, const void *change)
{
	struct html_range *r;

	for (r = ranges; r != NULL; r = r->next)
		html_range_moved(r, where(r->start, change),
				where(r->end, change));
}

struct child_change {
	dom_node *parent, *child;
	uint32_t index;
};

static struct html_point after_adding(struct html_point p, const void *change)
{
	const struct child_change *c = change;

	if (p.node == c->parent && p.offset > c->index)
		p.offset++;
	return p;
}

static struct html_point after_removing(struct html_point p,
		const void *change)
{
	const struct child_change *c = change;

	if (p.node == c->parent) {
		if (p.offset > c->index)
			p.offset--;
	} else if (is_in(p.node, c->child)) {
		p.node = c->parent;
		p.offset = c->index;
	}
	return p;
}

/* exported interface documented in html/range.h */
void html_ranges_child_added(dom_node *parent, dom_node *child)
{
	struct child_change c = { parent, child, 0 };
	struct html_range *r;

	/* Finding the index takes long among many children. What comes last is
	 * after every place */
	for (r = ranges; r != NULL; r = r->next)
		if ((r->start.node == parent && r->start.offset != 0) ||
				(r->end.node == parent && r->end.offset != 0))
			break;
	if (r == NULL || html_next(child) == NULL)
		return;
	c.index = html_node_index(child);
	move_all(after_adding, &c);
}

/* exported interface documented in html/range.h */
void html_ranges_child_going(dom_node *parent, dom_node *child)
{
	struct child_change c = { parent, child, 0 };
	struct html_range *r;

	for (r = ranges; r != NULL; r = r->next)
		if (r->start.node == parent || r->end.node == parent ||
				is_in(r->start.node, child) ||
				is_in(r->end.node, child))
			break;
	if (r == NULL)
		return;
	c.index = html_node_index(child);
	move_all(after_removing, &c);
}

struct text_change {
	dom_node *text, *to;
	uint32_t offset, count, added;
};

static struct html_point after_replacing(struct html_point p,
		const void *change)
{
	const struct text_change *c = change;

	if (p.node != c->text || p.offset <= c->offset)
		return p;
	if (p.offset - c->offset <= c->count)
		p.offset = c->offset;
	else
		p.offset += c->added - c->count;
	return p;
}

static struct html_point after_moving(struct html_point p, const void *change)
{
	const struct text_change *c = change;

	if (p.node == c->text && p.offset >= c->offset &&
			p.offset - c->offset <= c->count) {
		p.node = c->to;
		p.offset = p.offset - c->offset + c->added;
	}
	return p;
}

/* exported interface documented in html/range.h */
void html_ranges_text_changing(dom_node *text, uint32_t offset, uint32_t count,
		uint32_t added)
{
	struct text_change c = { text, NULL, offset, count, added };

	move_all(after_replacing, &c);
}

/* exported interface documented in html/range.h */
void html_ranges_text_moves(dom_node *text, uint32_t from, dom_node *to,
		uint32_t at)
{
	struct text_change c = { text, to, from, UINT32_MAX, at };

	move_all(after_moving, &c);
}

/* exported interface documented in html/range.h */
void html_ranges_place_moves(dom_node *parent, uint32_t index, dom_node *to,
		uint32_t at)
{
	struct text_change c = { parent, to, index, 0, at };

	move_all(after_moving, &c);
}

/* exported interface documented in html/range.h */
void html_ranges_text_is_told(dom_node *text)
{
	told_text = text;
}

/* exported interface documented in html/range.h */
void html_ranges_data_changing(dom_node *text, dom_string *old)
{
	if (ranges == NULL || text == told_text)
		return;
	/* all of it is replaced, so every place is at its start then */
	html_ranges_text_changing(text, 0, old != NULL ? units(
			dom_string_data(old), dom_string_byte_length(old)) : 0,
			0);
}

/* ── Documents that are no page ────────────────────────────────────────── */

static void document_changed(struct dom_event *evt, void *pw)
{
	dom_event_target *node = NULL;
	dom_node *parent = NULL;
	dom_string *type = NULL, *old = NULL;
	dom_node_type node_type;

	if (ranges == NULL || dom_event_get_target(evt, &node) != DOM_NO_ERR ||
			node == NULL)
		return;
	dom_event_get_type(evt, &type);
	if (dom_string_isequal(type, corestring_dom_DOMCharacterDataModified)) {
		dom_mutation_event_get_prev_value(evt, &old);
		html_ranges_data_changing((dom_node *) node, old);
		if (old != NULL)
			dom_string_unref(old);
	} else if (dom_node_get_node_type(node, &node_type) == DOM_NO_ERR &&
			node_type != DOM_ATTRIBUTE_NODE) {
		dom_mutation_event_get_related_node(evt, &parent);
		if (parent != NULL) {
			if (dom_string_isequal(type,
					corestring_dom_DOMNodeInserted))
				html_ranges_child_added(parent,
						(dom_node *) node);
			else
				html_ranges_child_going(parent,
						(dom_node *) node);
			dom_node_unref(parent);
		}
	}
	dom_string_unref(type);
	dom_node_unref(node);
}

/* exported interface documented in html/range.h */
dom_default_action_callback html_ranges_event_fetcher(dom_string *type,
		dom_default_action_phase phase, void **pw)
{
	if (phase == DOM_DEFAULT_ACTION_END && (dom_string_isequal(type,
			corestring_dom_DOMNodeInserted) ||
			dom_string_isequal(type,
			corestring_dom_DOMNodeRemoved) ||
			dom_string_isequal(type,
			corestring_dom_DOMCharacterDataModified)))
		return document_changed;
	return NULL;
}

/* exported interface documented in html/range.h */
bool html_ranges_want_mutation(dom_mutation_what what,
		struct dom_node *target, void *pw)
{
	return ranges != NULL && (what == DOM_MUTATION_OF_CHILD ||
			what == DOM_MUTATION_OF_TEXT);
}
