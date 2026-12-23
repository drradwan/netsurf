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

#ifndef NETSURF_HTML_PAGE_SELECTION_H
#define NETSURF_HTML_PAGE_SELECTION_H

#include <stdbool.h>
#include <stddef.h>

struct box;
struct dom_node;
struct html_content;
struct html_range;
struct rect;

/*
 * What is selected is the range html->selection_range, which follows the
 * document. html->sel (desktop/selection.h) is what is shown of it: places in
 * the text of the boxes, found again with each layout. The user moves that,
 * and the range after it.
 */

/** Select a range, which is another user's too; NULL for nothing */
void html_selection_set(struct html_content *c, struct html_range *r,
		bool backwards);

/** The document moved the range that is selected: that is to be told */
void html_selection_moved(struct html_content *c);

/** Script moved it: so it is the one to show, too */
void html_selection_changed(struct html_content *c);

/** Before the user does something with it: show what script selected */
void html_selection_settle(struct html_content *c);

/** The user did something to html->sel */
void html_selection_by_user(struct html_content *c);

/** The user clicked into a text, or beside all if box is NULL */
void html_selection_caret(struct html_content *c, const struct box *box,
		size_t offset);

/** The text field of a node took the selection over (NULL: something else) */
void html_selection_left(struct html_content *c, struct dom_node *field);

/** Another page of the window has a selection now, which is the one to show */
void html_selection_hide(struct html_content *c);

/** The boxes have new places */
void html_selection_laid_out(struct html_content *c);

/**
 * Its text as it is laid out, without what the document does not have
 *
 * \param text  updated: to be freed, or NULL if none of it shows
 * \return false if the page cannot be laid out yet
 */
bool html_selection_text(struct html_content *c, char **text);

/** The rectangles of a range in the window; to be freed
 *
 * \return how many
 */
unsigned int html_range_rects(struct html_content *c,
		const struct html_range *r, struct rect **rects);

/** The page goes */
void html_selection_free(struct html_content *c);

#endif
