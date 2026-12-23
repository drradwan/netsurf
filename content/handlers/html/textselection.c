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
 * implementation of text selection for a HTML content.
 */

#include <stdlib.h>

#include "utils/errors.h"
#include "utils/utils.h"
#include "netsurf/types.h"
#include "netsurf/plot_style.h"
#include "desktop/selection.h"
#include "desktop/save_text.h"

#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/font.h"
#include "html/range.h"
#include "html/textselection.h"

#define SPACE_LEN(b) ((b->space == 0) ? 0 : 1)

/* ── The texts of the document and their boxes ─────────────────────────── */

/*
 * A run is what a text node has in the boxes without a break by it: a box that
 * was made from the node and those after it that the ends of lines cut off
 * (CLONE). The text of all of them is one string, with a byte in the page's
 * text (byte_offset) for each of its own, the space at its end included.
 *
 * box->text_from is where in the node's data that string begins. From there on
 * both have the same, but for white space: the string has one space for all of
 * it that comes together, unless the style keeps it.
 */

static bool is_space(char c)
{
	return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static bool keeps_spaces(const struct box *box)
{
	uint8_t white_space = css_computed_white_space(box->style);

	return white_space != CSS_WHITE_SPACE_NORMAL &&
			white_space != CSS_WHITE_SPACE_NOWRAP;
}

static const struct box *run_of(const struct box *box)
{
	while ((box->flags & CLONE) && box->prev != NULL)
		box = box->prev;
	return box;
}

/** How long the string of a run is, with the space after it */
static size_t run_length(const struct box *run)
{
	const struct box *last = run;

	while (last->next != NULL && (last->next->flags & CLONE))
		last = last->next;
	return last->byte_offset + last->length + SPACE_LEN(last) -
			run->byte_offset;
}

/**
 * Go along a run and the data of its node, until n of the one or limit of the
 * other is reached
 *
 * \param n  updated with how far it went
 * \return how far that is in the data
 */
static size_t go_along(const struct box *run, dom_string *data, size_t *n,
		size_t limit)
{
	const char *text = dom_string_data(data);
	const size_t length = dom_string_byte_length(data);
	const bool all = keeps_spaces(run);
	size_t i, at = run->text_from;

	limit = min(limit, length);
	for (i = 0; i < *n && at < limit; i++) {
		if (all || is_space(text[at]) == false)
			at++;
		else
			while (at < length && is_space(text[at]))
				at++;
	}
	*n = i;
	return min(at, length);
}

/** Where in its node's data a byte of a box is */
static size_t run_to_data(const struct box *box, size_t offset,
		dom_string *data)
{
	const struct box *run = run_of(box);
	size_t n = box->byte_offset - run->byte_offset + offset;

	return go_along(run, data, &n, SIZE_MAX);
}

/** The units (UTF-16) up to a byte of a text */
static uint32_t units_of_bytes(dom_string *data, size_t bytes)
{
	const char *text = dom_string_data(data);
	uint32_t units = 0;
	size_t i;

	for (i = 0; i < bytes; i++) {
		uint8_t c = text[i];

		if ((c & 0xc0) != 0x80)
			units += c >= 0xf0 ? 2 : 1;
	}
	return units;
}

/** And back, up to the end of the text */
static size_t bytes_of_units(dom_string *data, uint32_t units)
{
	const char *text = dom_string_data(data);
	const size_t length = dom_string_byte_length(data);
	uint32_t n = 0;
	size_t i;

	for (i = 0; i < length; i++) {
		uint8_t c = text[i];

		if ((c & 0xc0) == 0x80)
			continue;
		if (n >= units)
			break;
		n += c >= 0xf0 ? 2 : 1;
	}
	return i;
}

/** Call a function for each box with text of the document, in order, until it
 * returns false */
static bool each_text(struct box *box, bool (*fn)(struct box *, void *),
		void *pw)
{
	struct box *child;

	if (box->text_node != NULL && box->text != NULL && box->style != NULL &&
			fn(box, pw) == false)
		return false;
	for (child = box->children; child != NULL; child = child->next)
		if (each_text(child, fn, pw) == false)
			return false;
	return true;
}

/* exported interface documented in html/textselection.h */
bool html_textselection_point_in(const struct box *box, size_t offset,
		struct html_point *point)
{
	dom_string *data = NULL;

	if (box->text_node == NULL || dom_characterdata_get_data(
			box->text_node, &data) != DOM_NO_ERR || data == NULL)
		return false;
	point->node = box->text_node;
	point->offset = units_of_bytes(data, run_to_data(box, offset, data));
	dom_string_unref(data);
	return true;
}

struct search {
	unsigned int idx;
	bool is_start;
	struct box *found;
};

static bool search_box(struct box *box, void *pw)
{
	struct search *s = pw;

	if (s->is_start) {
		/* the first that has something after it, else the last */
		s->found = box;
		return box->byte_offset + box->length + SPACE_LEN(box) <=
				s->idx;
	}
	/* the last that has something before it, else the first */
	if (s->found != NULL && box->byte_offset >= s->idx)
		return false;
	s->found = box;
	return true;
}

/* exported interface documented in html/textselection.h */
bool html_textselection_point(struct html_content *c, unsigned int idx,
		bool is_start, struct html_point *point)
{
	struct search s = { idx, is_start, NULL };
	size_t offset = 0;

	if (c->layout == NULL)
		return false;
	each_text(c->layout, search_box, &s);
	if (s.found == NULL)
		return false;
	if (idx > s.found->byte_offset)
		offset = min(idx - s.found->byte_offset,
				s.found->length + SPACE_LEN(s.found));
	return html_textselection_point_in(s.found, offset, point);
}

struct runs {
	const struct box **list;
	size_t n, size;
};

static bool add_run(struct box *box, void *pw)
{
	struct runs *runs = pw;

	if (box->flags & CLONE)
		return true;
	if (runs->n == runs->size) {
		size_t size = runs->size != 0 ? 2 * runs->size : 256;
		const struct box **list = realloc(runs->list,
				size * sizeof(*list));

		if (list == NULL)
			return false;
		runs->list = list;
		runs->size = size;
	}
	runs->list[runs->n++] = box;
	return true;
}

/** How many of the runs begin before a place or at it; they are in order */
static size_t runs_before(const struct runs *runs, struct html_point p,
		size_t bytes)
{
	size_t low = 0, high = runs->n;

	while (low < high) {
		const size_t middle = low + (high - low) / 2;
		const struct box *run = runs->list[middle];
		struct html_point begin = { run->text_node, 0 };

		if (run->text_node == p.node ? run->text_from <= bytes :
				html_point_compare(begin, p, true) == -1)
			low = middle + 1;
		else
			high = middle;
	}
	return low;
}

/** Where in the page's text a place in the document is */
static unsigned int find_point(const struct runs *runs, struct html_point p,
		bool is_start)
{
	dom_string *data = NULL;
	dom_node_type type;
	const struct box *run;
	unsigned int idx;
	size_t n, bytes = 0;

	if (dom_node_get_node_type(p.node, &type) == DOM_NO_ERR &&
			type == DOM_TEXT_NODE)
		dom_characterdata_get_data(p.node, &data);
	if (data != NULL)
		bytes = bytes_of_units(data, p.offset);

	n = runs_before(runs, p, bytes);
	run = n != 0 ? runs->list[n - 1] : NULL;
	if (run == NULL) {
		idx = runs->list[0]->byte_offset;
	} else if (data != NULL && run->text_node == p.node) {
		size_t length = run_length(run);

		go_along(run, data, &length, bytes);
		idx = run->byte_offset + length;
	} else if (is_start && n < runs->n) {
		idx = runs->list[n]->byte_offset;
	} else {
		idx = run->byte_offset + run_length(run);
	}
	if (data != NULL)
		dom_string_unref(data);
	return idx;
}

/* exported interface documented in html/textselection.h */
bool html_textselection_find(struct html_content *c, struct html_point start,
		struct html_point end, unsigned int *start_idx,
		unsigned int *end_idx)
{
	struct html_point page = { (dom_node *) c->document, 0 };
	struct runs runs = { NULL, 0, 0 };

	if (c->layout == NULL || html_point_compare(page, start, true) ==
			HTML_POINT_UNRELATED)
		return false;
	each_text(c->layout, add_run, &runs);
	if (runs.n == 0) {
		free(runs.list);
		return false;
	}
	*start_idx = find_point(&runs, start, true);
	*end_idx = max(*start_idx, find_point(&runs, end, false));
	free(runs.list);
	return true;
}

struct parts {
	unsigned int start, end;
	void (*fn)(struct box *box, size_t from, size_t to, void *pw);
	void *pw;
};

static bool tell_part(struct box *box, void *pw)
{
	const struct parts *p = pw;
	const unsigned int begin = box->byte_offset;
	const unsigned int end = begin + box->length;

	if (p->start == p->end ? p->start >= begin && p->start <= end :
			p->start < end && p->end > begin) {
		p->fn(box, max(p->start, begin) - begin,
				min(p->end, end) - begin, p->pw);
		return p->start != p->end;	/* a caret is in one */
	}
	return begin < p->end || p->start == p->end;
}

/* exported interface documented in html/textselection.h */
void html_textselection_parts(struct html_content *c, struct html_point start,
		struct html_point end,
		void (*fn)(struct box *box, size_t from, size_t to, void *pw),
		void *pw)
{
	struct parts p = { 0, 0, fn, pw };
	const bool collapsed = start.node == end.node &&
			start.offset == end.offset;

	if (html_textselection_find(c, start, end, &p.start, &p.end) &&
			(p.start != p.end || collapsed))
		each_text(c->layout, tell_part, &p);
}


struct rdw_info {
	bool inited;
	struct rect r;
};


/**
 * Tests whether a text box lies partially within the given range of
 * byte offsets, returning the start and end indexes of the bytes
 * that are enclosed.
 *
 * \param box box to be tested
 * \param start_idx byte offset of start of range
 * \param end_idx byte offset of end of range
 * \param start_offset receives the start offset of the selected part
 * \param end_offset receives the end offset of the selected part
 * \return true iff the range encloses at least part of the box
 */
static bool
selected_part(struct box *box,
	      unsigned start_idx,
	      unsigned end_idx,
	      unsigned *start_offset,
	      unsigned *end_offset)
{
	size_t box_length = box->length + SPACE_LEN(box);

	if (box_length > 0) {
		if ((box->byte_offset >= start_idx) &&
		    (box->byte_offset + box_length <= end_idx)) {

			/* fully enclosed */
			*start_offset = 0;
			*end_offset = box_length;
			return true;
		} else if ((box->byte_offset + box_length > start_idx) &&
			   (box->byte_offset < end_idx)) {
			/* partly enclosed */
			int offset = 0;
			int len;

			if (box->byte_offset < start_idx) {
				offset = start_idx - box->byte_offset;
			}

			len = box_length - offset;

			if (box->byte_offset + box_length > end_idx) {
				len = end_idx - (box->byte_offset + offset);
			}

			*start_offset = offset;
			*end_offset = offset + len;

			return true;
		}
	}
	return false;
}


/**
 * Traverse the given box subtree adding the boxes inside the
 *   selection to the coordinate range.
 *
 * \param box box subtree
 * \param start_idx start of range within textual representation (bytes)
 * \param end_idx end of range
 * \param rdwi redraw range to fill in
 * \param do_marker whether deal enter any marker box
 * \return NSERROR_OK on success else error code
 */
static nserror
coords_from_range(struct box *box,
		  unsigned start_idx,
		  unsigned end_idx,
		  struct rdw_info *rdwi,
		  bool do_marker)
{
	struct box *child;
	nserror res;

	assert(box);

	/* If selection starts inside marker */
	if (box->parent &&
	    box->parent->list_marker == box &&
	    !do_marker) {
		/* set box to main list element */
		box = box->parent;
	}

	/* If box has a list marker */
	if (box->list_marker) {
		/* do the marker box before continuing with the rest of the
		 * list element */
		res = coords_from_range(box->list_marker,
					start_idx,
					end_idx,
					rdwi,
					true);
		if (res != NSERROR_OK) {
			return res;
		}
	}

	/* we can prune this subtree, it's after the selection */
	if (box->byte_offset >= end_idx) {
		return NSERROR_OK;
	}

	/* read before calling the handler in case it modifies the tree */
	child = box->children;

	if ((box->type != BOX_BR) &&
	    !((box->type == BOX_FLOAT_LEFT ||
	       box->type == BOX_FLOAT_RIGHT) &&
	      !box->text)) {
		unsigned start_off;
		unsigned end_off;

		if (selected_part(box, start_idx, end_idx, &start_off, &end_off)) {
			int width, height;
			int x, y;

			/**
			 * \todo it should be possible to reduce the redrawn
			 *        area using the offsets
			 */
			box_coords(box, &x, &y);

			width = box->padding[LEFT] + box->width + box->padding[RIGHT];
			height = box->padding[TOP] + box->height + box->padding[BOTTOM];

			if ((box->type == BOX_TEXT) &&
			    (box->space != 0)) {
				width += box->space;
			}

			if (rdwi->inited) {
				if (x < rdwi->r.x0) {
					rdwi->r.x0 = x;
				}
				if (y < rdwi->r.y0) {
					rdwi->r.y0 = y;
				}
				if (x + width > rdwi->r.x1) {
					rdwi->r.x1 = x + width;
				}
				if (y + height > rdwi->r.y1) {
					rdwi->r.y1 = y + height;
				}
			} else {
				rdwi->inited = true;
				rdwi->r.x0 = x;
				rdwi->r.y0 = y;
				rdwi->r.x1 = x + width;
				rdwi->r.y1 = y + height;
			}
		}
	}

	/* find the first child that could lie partially within the selection;
	 * this is important at the top-levels of the tree for pruning subtrees
	 * that lie entirely before the selection */

	if (child) {
		struct box *next = child->next;

		while (next && next->byte_offset < start_idx) {
			child = next;
			next = child->next;
		}

		while (child) {
			/* read before calling the handler in case it modifies
			 * the tree */
			struct box *next = child->next;

			res = coords_from_range(child,
						start_idx,
						end_idx,
						rdwi,
						false);
			if (res != NSERROR_OK) {
				return res;
			}

			child = next;
		}
	}

	return NSERROR_OK;
}


/**
 * Append the contents of a box to a selection along with style information
 *
 * \param text         pointer to text being added, or NULL for newline
 * \param length       length of text to be appended (bytes)
 * \param box          pointer to text box, or NULL if from textplain
 * \param unit_len_ctx      Length conversion context
 * \param handle       selection string to append to
 * \param whitespace_text    whitespace to place before text for formatting
 *                            may be NULL
 * \param whitespace_length  length of whitespace_text
 * \param with_space   whether the space after the box is selected
 * \return NSERROR_OK iff successful and traversal should continue else error code
 */
static nserror
selection_copy_box(const char *text,
		   size_t length,
		   struct box *box,
		   const css_unit_ctx *unit_len_ctx,
		   struct selection_string *handle,
		   const char *whitespace_text,
		   size_t whitespace_length,
		   bool with_space)
{
	bool add_space = false;
	plot_font_style_t style;
	plot_font_style_t *pstyle = NULL;

	/* add any whitespace which precedes the text from this box */
	if (whitespace_text != NULL &&
	    whitespace_length > 0) {
		if (!selection_string_append(whitespace_text,
					     whitespace_length,
					     false,
					     pstyle,
					     handle)) {
			return NSERROR_NOMEM;
		}
	}

	if (box != NULL) {
		/* HTML */
		add_space = with_space && (box->space != 0);

		if (box->style != NULL) {
			/* Override default font style */
			font_plot_style_from_css(unit_len_ctx, box->style, &style);
			pstyle = &style;
		} else {
			/* If there's no style, there must be no text */
			assert(box->text == NULL);
		}
	}

	/* add the text from this box */
	if (!selection_string_append(text, length, add_space, pstyle, handle)) {
		return NSERROR_NOMEM;
	}

	return NSERROR_OK;
}


/**
 * Traverse the given box subtree, calling selection copy for all
 * boxes that lie (partially) within the given range
 *
 * \param box        box subtree
 * \param unit_len_ctx    Length conversion context.
 * \param start_idx  start of range within textual representation (bytes)
 * \param end_idx    end of range
 * \param handler    handler function to call
 * \param handle     handle to pass
 * \param before     type of whitespace to place before next encountered text
 * \param first      whether this is the first box with text
 * \param do_marker  whether deal enter any marker box
 * \param of_document  only what is a text of the document, as that has it
 * \return NSERROR_OK on sucess else error code
 */
static nserror
selection_copy(struct box *box,
	       const css_unit_ctx *unit_len_ctx,
	       unsigned start_idx,
	       unsigned end_idx,
	       struct selection_string *selstr,
	       save_text_whitespace *before,
	       bool *first,
	       bool do_marker,
	       bool of_document)
{
	nserror res;
	struct box *child;
	const char *whitespace_text = "";
	size_t whitespace_length = 0;

	assert(box);

	/* If selection starts inside marker */
	if (box->parent &&
	    box->parent->list_marker == box &&
	    !do_marker) {
		/* set box to main list element */
		box = box->parent;
	}

	/* If box has a list marker */
	if (box->list_marker) {
		/* do the marker box before continuing with the rest of the
		 * list element */
		res = selection_copy(box->list_marker,
				     unit_len_ctx,
				     start_idx,
				     end_idx,
				     selstr,
				     before,
				     first,
				     true,
				     of_document);
		if (res != NSERROR_OK) {
			return res;
		}
	}

	/* we can prune this subtree, it's after the selection */
	if (box->byte_offset >= end_idx) {
		return NSERROR_OK;
	}

	/* read before calling the handler in case it modifies the tree */
	child = box->children;

	/* If nicely formatted output of the selected text is required, work
	 * out what whitespace should be placed before the next bit of text */
	if (before) {
		save_text_solve_whitespace(box,
					   first,
					   before,
					   &whitespace_text,
					   &whitespace_length);
	} else {
		whitespace_text = NULL;
	}

	if ((box->type != BOX_BR) &&
	    !((box->type == BOX_FLOAT_LEFT ||
	       box->type == BOX_FLOAT_RIGHT) &&
	      !box->text)) {
		unsigned start_off;
		unsigned end_off;

		if ((of_document == false || box->text_node != NULL ||
				box->text == NULL) &&
				selected_part(box, start_idx, end_idx,
					&start_off, &end_off)) {
			const size_t from = min(box->length, start_off);
			const size_t length = min(box->length, end_off) - from;
			const char *text = box->text + from;
			dom_string *data = NULL;

			/* the box has spaces for tabs */
			if (of_document && box->text_node != NULL &&
					keeps_spaces(box) &&
					css_computed_text_transform(box->style)
					== CSS_TEXT_TRANSFORM_NONE)
				dom_characterdata_get_data(box->text_node,
						&data);
			if (data != NULL) {
				size_t at = run_to_data(box, from, data);

				if (at + length <= dom_string_byte_length(data))
					text = dom_string_data(data) + at;
			}
			res = selection_copy_box(text,
						 length,
						 box,
						 unit_len_ctx,
						 selstr,
						 whitespace_text,
						 whitespace_length,
						 end_off > box->length);
			if (data != NULL)
				dom_string_unref(data);
			if (res != NSERROR_OK) {
				return res;
			}
			if (before) {
				*first = false;
				*before = WHITESPACE_NONE;
			}
		}
	}

	/* find the first child that could lie partially within the selection;
	 * this is important at the top-levels of the tree for pruning subtrees
	 * that lie entirely before the selection */

	if (child) {
		struct box *next = child->next;

		while (next && next->byte_offset < start_idx) {
			child = next;
			next = child->next;
		}

		while (child) {
			/* read before calling the handler in case it modifies
			 * the tree */
			struct box *next = child->next;

			res = selection_copy(child,
					     unit_len_ctx,
					     start_idx,
					     end_idx,
					     selstr,
					     before,
					     first,
					     false,
					     of_document);
			if (res != NSERROR_OK) {
				return res;
			}

			child = next;
		}
	}

	return NSERROR_OK;
}


/**
 * Label each text box in the given box subtree with its position
 * in a textual representation of the content.
 *
 * \param box The box at root of subtree
 * \param idx current position within textual representation
 * \return updated position
 */
static unsigned selection_label_subtree(struct box *box, unsigned idx)
{
	struct box *child;

	assert(box != NULL);

	child = box->children;

	box->byte_offset = idx;

	if (box->text) {
		idx += box->length + SPACE_LEN(box);
	} else {
		/* the space after an image, or the end of an inline element */
		idx += SPACE_LEN(box);
	}

	while (child) {
		if (child->list_marker) {
			idx = selection_label_subtree(child->list_marker, idx);
		}

		idx = selection_label_subtree(child, idx);
		child = child->next;
	}

	return idx;
}


/* exported interface documented in html/textselection.h */
nserror
html_textselection_redraw(struct content *c,
			  unsigned start_idx,
			  unsigned end_idx)
{
	nserror res;
	html_content *html = (html_content *)c;
	struct rdw_info rdw;

	if (html->layout == NULL) {
		return NSERROR_INVALID;
	}

	rdw.inited = false;

	res = coords_from_range(html->layout, start_idx, end_idx, &rdw, false);
	if (res != NSERROR_OK) {
		return res;
	}

	if (rdw.inited) {
		content__request_redraw(c,
					rdw.r.x0,
					rdw.r.y0,
					rdw.r.x1 - rdw.r.x0,
					rdw.r.y1 - rdw.r.y0);
	}

	return NSERROR_OK;
}


/* exported interface documented in html/textselection.h */
nserror
html_textselection_copy(struct content *c,
			unsigned start_idx,
			unsigned end_idx,
			struct selection_string *selstr)
{
	html_content *html = (html_content *)c;
	save_text_whitespace before = WHITESPACE_NONE;
	bool first = true;

	if (html->layout == NULL) {
		return NSERROR_INVALID;
	}

	return selection_copy(html->layout,
			      &html->unit_len_ctx,
			      start_idx,
			      end_idx,
			      selstr,
			      &before,
			      &first,
			      false,
			      false);
}


/* exported interface documented in html/textselection.h */
nserror
html_textselection_copy_document(struct content *c,
				 unsigned start_idx,
				 unsigned end_idx,
				 struct selection_string *selstr)
{
	html_content *html = (html_content *)c;
	save_text_whitespace before = WHITESPACE_NONE;
	bool first = true;

	if (html->layout == NULL) {
		return NSERROR_INVALID;
	}

	return selection_copy(html->layout,
			      &html->unit_len_ctx,
			      start_idx,
			      end_idx,
			      selstr,
			      &before,
			      &first,
			      false,
			      true);
}


/* exported interface documented in html/textselection.h */
nserror
html_textselection_get_end(struct content *c, unsigned *end_idx)
{
	html_content *html = (html_content *)c;
	unsigned root_idx;

	if (html->layout == NULL) {
		return NSERROR_INVALID;
	}

	root_idx = 0;

	*end_idx = selection_label_subtree(html->layout, root_idx);

	return NSERROR_OK;
}
