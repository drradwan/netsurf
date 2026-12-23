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
 * HTML text selection handling
 */

#ifndef NETSURF_HTML_TEXTSELECTION_H
#define NETSURF_HTML_TEXTSELECTION_H

#include <stdbool.h>
#include <stddef.h>

#include "html/range.h"

struct box;
struct content;
struct html_content;
struct selection;
struct selection_string;

nserror html_textselection_redraw(struct content *c, unsigned start_idx, unsigned end_idx);

nserror html_textselection_copy(struct content *c, unsigned start_idx, unsigned end_idx, struct selection_string *selstr);

/** As html_textselection_copy(), without what no text of the document is, such
 * as markers and what styles generate (Selection API, "stringifier") */
nserror html_textselection_copy_document(struct content *c, unsigned start_idx, unsigned end_idx, struct selection_string *selstr);

/**
 * The place in the document of an index in the text of the page's boxes
 *
 * \param is_start  whether something begins there: between two texts it is in
 *                  the second then, else in the first
 * \param point     updated; its node has no reference
 * \return false if the page has no text
 */
bool html_textselection_point(struct html_content *c, unsigned int idx, bool is_start, struct html_point *point);

/** The same of a byte in the text of a box; false if that is no text of the
 * document */
bool html_textselection_point_in(const struct box *box, size_t offset, struct html_point *point);

/** And back: the indexes of two places in the document, which are the same if
 * nothing between them shows; false if they are not in the page */
bool html_textselection_find(struct html_content *c, struct html_point start, struct html_point end, unsigned int *start_idx, unsigned int *end_idx);

/** Call a function for the part of each text box that is between two places, or
 * for the box that one place is in */
void html_textselection_parts(struct html_content *c, struct html_point start, struct html_point end, void (*fn)(struct box *box, size_t from, size_t to, void *pw), void *pw);

/**
 * get maximum index of text section.
 *
 * \param[in] c The content to measure
 * \param[out] end_idx pointer to value to recive result
 * \return NSERROR_OK and \a end_idx updated else error code
 */
nserror html_textselection_get_end(struct content *c, unsigned *end_idx);

#endif
