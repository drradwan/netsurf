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

#ifndef NETSURF_HTML_RANGE_H
#define NETSURF_HTML_RANGE_H

#include <stdbool.h>
#include <stdint.h>
#include <dom/dom.h>

struct html_content;

/** A place in a document: before a child, or in a text in UTF-16 units */
struct html_point {
	dom_node *node;
	uint32_t offset;
};

/**
 * A range, whose ends stay where they are when the document changes
 *
 * Its nodes have references. It is freed with its last user.
 */
struct html_range {
	struct html_point start, end;
	unsigned int users;
	/** The page whose selection it is, which is told of changes; or NULL */
	struct html_content *selected_in;
	/** Script's object for it, or NULL; that is one of the users */
	void *object;
	struct html_range *next, **at;
};

/** \return a range with one user, or NULL */
struct html_range *html_range_create(struct html_point start,
		struct html_point end);
struct html_range *html_range_ref(struct html_range *r);
void html_range_unref(struct html_range *r);

/** The document moved them: as html_range_set(), but nobody chose that */
void html_range_moved(struct html_range *r, struct html_point start,
		struct html_point end);

/** Move both ends, which are in order and within their nodes */
void html_range_set(struct html_range *r, struct html_point start,
		struct html_point end);

/** Whether changes of documents are to be told */
bool html_ranges_any(void);

/** How many children a node has, or units its text (DOM 4.2, "length") */
uint32_t html_node_length(dom_node *node);

/** Which child of its parent it is */
uint32_t html_node_index(dom_node *node);

/** What html_point_compare() says of two trees that are not one */
#define HTML_POINT_UNRELATED 2

/**
 * -1, 0 or 1 as a is before, at or after b
 *
 * \param composed  what is in a shadow root counts as in its host, before the
 *                  children of that; else the two are unrelated
 */
int html_point_compare(struct html_point a, struct html_point b,
		bool composed);

/** The children of the node around two places, as DOM 5.5 has them */
struct html_span {
	dom_node *around;	/**< The nearest that has both */
	/** The child that only the start, or the end, is in; or NULL */
	dom_node *first, *last;
	/** The children that are whole between them: from begin up to, but
	 * without, stop, which is NULL for the last one */
	dom_node *begin, *stop;
};

/** Nodes are borrowed; false if the places have nothing in common */
bool html_span_of(struct html_point start, struct html_point end,
		struct html_span *span);

/** The next sibling and the child at an index, borrowed */
dom_node *html_next(dom_node *node);
dom_node *html_child_at(dom_node *node, uint32_t index);

/** A child came, or is about to go */
void html_ranges_child_added(dom_node *parent, dom_node *child);
void html_ranges_child_going(dom_node *parent, dom_node *child);

/** Units of a text from offset are about to be replaced by others */
void html_ranges_text_changing(dom_node *text, uint32_t offset, uint32_t count,
		uint32_t added);

/**
 * Whoever changes the data of a text says so himself, by
 * html_ranges_text_changing(): the document's event has not where in it
 *
 * \param text  the node, or NULL when it is done
 */
void html_ranges_text_is_told(dom_node *text);

/** The data of a node is about to be another (DOMCharacterDataModified) */
void html_ranges_data_changing(dom_node *text, dom_string *old);

/** All places in a text from an offset go to another node, from another offset
 * there on */
void html_ranges_text_moves(dom_node *text, uint32_t from, dom_node *to,
		uint32_t at);

/** All places right before a child go into another node */
void html_ranges_place_moves(dom_node *parent, uint32_t index, dom_node *to,
		uint32_t at);

/** Have the ranges follow a document that script made, which is no page */
dom_default_action_callback html_ranges_event_fetcher(dom_string *type,
		dom_default_action_phase phase, void **pw);
bool html_ranges_want_mutation(dom_mutation_what what,
		struct dom_node *target, void *pw);

#endif
