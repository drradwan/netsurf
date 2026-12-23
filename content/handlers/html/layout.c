/*
 * Copyright 2005 Richard Wilson <info@tinct.net>
 * Copyright 2006 James Bursa <bursa@users.sourceforge.net>
 * Copyright 2008 Michael Drake <tlsa@netsurf-browser.org>
 * Copyright 2003 Phil Mellor <monkeyson@users.sourceforge.net>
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
 * HTML layout implementation.
 *
 * Layout is carried out in two stages:
 *
 * 1. + calculation of minimum / maximum box widths, and
 *    + determination of whether block level boxes will have >zero height
 *
 * 2. + layout (position and dimensions)
 *
 * In most cases the functions for the two stages are a corresponding pair
 * layout_minmax_X() and layout_X().
 */

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dom/dom.h>

#include "utils/log.h"
#include "utils/talloc.h"
#include "utils/utils.h"
#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "utils/nsurl.h"
#include "utils/stage.h"
#include "utils/utf8.h"
#include "netsurf/inttypes.h"
#include "netsurf/content.h"
#include "netsurf/browser_window.h"
#include "netsurf/layout.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "css/utils.h"
#include "desktop/scrollbar.h"
#include "desktop/textarea.h"

#include "html/html.h"
#include "html/html_save.h"
#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_inspect.h"
#include "html/font.h"
#include "html/form_internal.h"
#include "html/layout.h"
#include "html/rebuild.h"
#include "html/layout_internal.h"
#include "html/transform.h"
#include "html/object.h"
#include "html/table.h"
#include "html/redraw_modules/redraw-round.h"

/** Array of per-side access functions for computed style margins. */
const css_len_func margin_funcs[4] = {
	[TOP]    = css_computed_margin_top,
	[RIGHT]  = css_computed_margin_right,
	[BOTTOM] = css_computed_margin_bottom,
	[LEFT]   = css_computed_margin_left,
};

/** Array of per-side access functions for computed style paddings. */
const css_len_func padding_funcs[4] = {
	[TOP]    = css_computed_padding_top,
	[RIGHT]  = css_computed_padding_right,
	[BOTTOM] = css_computed_padding_bottom,
	[LEFT]   = css_computed_padding_left,
};

/** Array of per-side access functions for border widths in device pixels. */
const css_border_width_px_func border_width_px_funcs[4] = {
	[TOP]    = css_computed_border_top_width_px,
	[RIGHT]  = css_computed_border_right_width_px,
	[BOTTOM] = css_computed_border_bottom_width_px,
	[LEFT]   = css_computed_border_left_width_px,
};

/** Array of per-side access functions for computed style border styles. */
const css_border_style_func border_style_funcs[4] = {
	[TOP]    = css_computed_border_top_style,
	[RIGHT]  = css_computed_border_right_style,
	[BOTTOM] = css_computed_border_bottom_style,
	[LEFT]   = css_computed_border_left_style,
};

/** Array of per-side access functions for computed style border colors. */
const css_border_color_func border_color_funcs[4] = {
	[TOP]    = css_computed_border_top_color,
	[RIGHT]  = css_computed_border_right_color,
	[BOTTOM] = css_computed_border_bottom_color,
	[LEFT]   = css_computed_border_left_color,
};

/** The size containment of a box (Containment 3, 3.1) */
static uint8_t contained(const struct box *box)
{
	return box->style != NULL && box->object == NULL &&
			box_can_be_contained(box) ?
			css_computed_container_type(box->style) :
			CSS_CONTAINER_TYPE_NORMAL;
}

/* forward declaration to break cycles */
static void layout_minmax_block(
		struct box *block,
		const struct gui_layout_table *font_func,
		const html_content *content);

/**
 * Compute the size of replaced boxes with auto dimensions, according to
 * content.
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box     Box with object
 * \param  width   Width value in px or AUTO.  If AUTO, updated to value in px.
 * \param  height  Height value in px or AUTO. If AUTO, updated to value in px.
 * \param  min_width  Box's min width, as given by layout_find_dimensions.
 * \param  max_width  Box's max width, as given by layout_find_dimensions.
 * \param  min_height  Box's min height, as given by layout_find_dimensions.
 * \param  max_height  Box's max height, as given by layout_find_dimensions.
 *
 * See CSS 2.1 sections 10.3 and 10.6.
 */
void
layout_get_object_dimensions(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		int *width, int *height,
		int min_width, int max_width,
		int min_height, int max_height)
{
	assert(box->object != NULL);
	assert(width != NULL && height != NULL);

	if (*width != AUTO && *height != AUTO) {
		/* Both known. One the style leaves auto was made by
		 * layout_find_dimensions() from the ratio of the image's
		 * attributes, and the image's own ratio goes before that
		 * once it is here (CSS Sizing 4, aspect-ratio: auto w/h). One
		 * the style sets is used as it is, whatever the image's
		 * ratio: object-fit places it in them (CSS 2.1 10.3.2). */
		int intrinsic_width = html_box_object_width(unit_len_ctx, box);
		int intrinsic_height = html_box_object_height(unit_len_ctx, box);
		css_fixed value, ar_w, ar_h;
		css_unit unit;
		bool auto_width = css_computed_width(box->style, &value,
				&unit) == CSS_WIDTH_AUTO;
		bool auto_height = css_computed_height(box->style, &value,
				&unit) == CSS_HEIGHT_AUTO;

		/* a ratio the style gives stays */
		if ((box->flags & RATIO_HINT) == 0 &&
				css_computed_aspect_ratio(box->style,
					&ar_w, &ar_h) ==
				CSS_ASPECT_RATIO_RATIO)
			intrinsic_width = 0;

		if (min_width >  0 && min_width > *width)
			*width = min_width;
		if (max_width >= 0 && max_width < *width)
			*width = max_width;

		if (intrinsic_width != 0 && intrinsic_height != 0) {
			if (auto_height)
				*height = (*width * intrinsic_height) /
						intrinsic_width;
			else if (auto_width)
				*width = (*height * intrinsic_width) /
						intrinsic_height;
		}

		if (min_height >  0 && min_height > *height)
			*height = min_height;
		if (max_height >= 0 && max_height < *height)
			*height = max_height;

	} else if (*width == AUTO && *height == AUTO) {
		/* No given dimensions */

		bool scaled = false;
		int intrinsic_width = html_box_object_width(unit_len_ctx, box);
		int intrinsic_height = html_box_object_height(unit_len_ctx, box);

		/* use intrinsic dimensions */
		*width = intrinsic_width;
		*height = intrinsic_height;

		/* Deal with min/max-width first */
		if (min_width >  0 && min_width > *width) {
			*width = min_width;
			scaled = true;
		}
		if (max_width >= 0 && max_width < *width) {
			*width = max_width;
			scaled = true;
		}

		if (scaled && (intrinsic_width != 0)) {
			/* Update height */
			*height = (*width * intrinsic_height) /
					intrinsic_width;
		}

		scaled = false;
		/* Deal with min/max-height */
		if (min_height >  0 && min_height > *height) {
			*height = min_height;
			scaled = true;
		}
		if (max_height >= 0 && max_height < *height) {
			*height = max_height;
			scaled = true;
		}

		if (scaled && (intrinsic_height != 0)) {
			/* Update width */
			*width = (*height * intrinsic_width) /
					intrinsic_height;
		}

	} else if (*width == AUTO) {
		/* Have given height; width is calculated from the given height
		 * and ratio of intrinsic/CSS dimensions */
		css_fixed ar_w, ar_h;
		uint8_t ar_type = css_computed_aspect_ratio(box->style,
				&ar_w, &ar_h);

		if ((box->flags & RATIO_HINT) == 0 &&
				ar_type == CSS_ASPECT_RATIO_RATIO &&
				ar_w > 0 && ar_h > 0) {
			*width = (int64_t) *height * ar_w / ar_h;
		} else {
			int intrinsic_width = html_box_object_width(unit_len_ctx, box);
			int intrinsic_height = html_box_object_height(unit_len_ctx, box);

			if (intrinsic_height != 0)
				*width = (*height * intrinsic_width) /
						intrinsic_height;
			else
				*width = intrinsic_width;
		}

		if (min_width >  0 && min_width > *width)
			*width = min_width;
		if (max_width >= 0 && max_width < *width)
			*width = max_width;

	} else if (*height == AUTO) {
		/* Have given width; height is calculated from the given width
		 * and ratio of intrinsic/CSS dimensions */
		css_fixed ar_w, ar_h;
		uint8_t ar_type = css_computed_aspect_ratio(box->style,
				&ar_w, &ar_h);

		if (min_width >  0 && min_width > *width)
			*width = min_width;
		if (max_width >= 0 && max_width < *width)
			*width = max_width;

		if ((box->flags & RATIO_HINT) == 0 &&
				ar_type == CSS_ASPECT_RATIO_RATIO &&
				ar_w > 0 && ar_h > 0) {
			*height = (int64_t) *width * ar_h / ar_w;
		} else {
			int intrinsic_width = html_box_object_width(unit_len_ctx, box);
			int intrinsic_height = html_box_object_height(unit_len_ctx, box);

			if (intrinsic_width != 0)
				*height = (*width * intrinsic_height) /
						intrinsic_width;
			else
				*height = intrinsic_height;
		}
	}
}


/**
 * Calculate the text-indent length.
 *
 * \param  style  style of block
 * \param  width  width of containing block
 * \return  length of indent
 */
static int layout_text_indent(
		const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, int width)
{
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	css_computed_text_indent(style, &value, &unit);

	if (unit == CSS_UNIT_PCT) {
		return FPCT_OF_INT_TOINT(value, width);
	} else {
		return FIXTOINT(css_unit_len2device_px(style, unit_len_ctx,
				value, unit));
	}
}


/**
 * Calculate minimum and maximum width of a table.
 *
 * \param table box of type TABLE
 * \param font_func Font functions
 * \param content  The HTML content we are laying out.
 * \post  table->min_width and table->max_width filled in,
 *        0 <= table->min_width <= table->max_width
 */
/**
 * Least and widest width of a table cell
 *
 * In the collapsing border model its borders are the ones it shares
 * (table_used_border_for_cell()): an edge cell's may be the table's.
 */
static void layout_minmax_cell(struct box *cell,
		const struct gui_layout_table *font_func,
		const html_content *content, bool collapse)
{
	bool fresh = cell->max_width == UNKNOWN_MAX_WIDTH;
	int own = 0, delta;
	float frac = 0;

	layout_minmax_block(cell, font_func, content);
	if (!fresh || !collapse)
		return;
	calculate_mbp_width(&content->unit_len_ctx, cell->style, LEFT,
			false, true, false, &own, &frac);
	calculate_mbp_width(&content->unit_len_ctx, cell->style, RIGHT,
			false, true, false, &own, &frac);
	table_used_border_for_cell(&content->unit_len_ctx, cell);
	delta = cell->border[LEFT].width + cell->border[RIGHT].width - own;
	cell->min_width = max(0, cell->min_width + delta);
	cell->max_width = max(cell->min_width, cell->max_width + delta);
}

static void layout_minmax_table(struct box *table,
		const struct gui_layout_table *font_func,
		const html_content *content)
{
	unsigned int i, j;
	int width;
	int border_spacing_h = 0;
	int table_min = 0, table_max = 0;
	int extra_fixed = 0;
	float extra_frac = 0;
	struct column *col;
	struct box *row_group, *row, *cell;
	bool collapse = css_computed_border_collapse(table->style) ==
			CSS_BORDER_COLLAPSE_COLLAPSE;

	/* check if the widths have already been calculated */
	if (table->max_width != UNKNOWN_MAX_WIDTH)
		return;

	if (table_calculate_column_types(&content->unit_len_ctx, table) == false) {
		NSLOG(netsurf, ERROR,
				"Could not establish table column types.");
		return;
	}
	col = table->col;

	/* start with 0 except for fixed-width columns */
	for (i = 0; i != table->columns; i++) {
		if (col[i].type == COLUMN_WIDTH_FIXED)
			col[i].min = col[i].max = col[i].width;
		else
			col[i].min = col[i].max = 0;
	}

	/* border-spacing is used in the separated borders model */
	if (css_computed_border_collapse(table->style) ==
			CSS_BORDER_COLLAPSE_SEPARATE) {
		css_fixed h = 0, v = 0;
		css_unit hu = CSS_UNIT_PX, vu = CSS_UNIT_PX;

		css_computed_border_spacing(table->style, &h, &hu, &v, &vu);

		border_spacing_h = FIXTOINT(css_unit_len2device_px(
				table->style,
				&content->unit_len_ctx,
				h, hu));
	}

	/* 1st pass: consider cells with colspan 1 only */
	for (row_group = table->children; row_group &&
			row_group->type == BOX_TABLE_ROW_GROUP;
			row_group = row_group->next)
	for (row = row_group->children; row; row = row->next)
	for (cell = row->children; cell; cell = cell->next) {
		assert(cell->type == BOX_TABLE_CELL);
		assert(cell->style);
		/** TODO: Handle colspan="0" correctly.
		 *        It's currently converted to 1 in box normaisation */
		assert(cell->columns != 0);

		if (cell->columns != 1)
			continue;

		layout_minmax_cell(cell, font_func, content, collapse);
		i = cell->start_column;

		if (col[i].positioned)
			continue;

		/* update column min, max widths using cell widths */
		if (col[i].min < cell->min_width)
			col[i].min = cell->min_width;
		if (col[i].max < cell->max_width)
			col[i].max = cell->max_width;
	}

	/* 2nd pass: cells which span multiple columns */
	for (row_group = table->children; row_group &&
			row_group->type == BOX_TABLE_ROW_GROUP;
			row_group = row_group->next)
	for (row = row_group->children; row; row = row->next)
	for (cell = row->children; cell; cell = cell->next) {
		unsigned int flexible_columns = 0;
		int min = 0, max = 0, fixed_width = 0, extra;

		if (cell->columns == 1)
			continue;

		layout_minmax_cell(cell, font_func, content, collapse);
		i = cell->start_column;

		/* find min width so far of spanned columns, and count
		 * number of non-fixed spanned columns and total fixed width */
		for (j = 0; j != cell->columns; j++) {
			min += col[i + j].min;
			if (col[i + j].type == COLUMN_WIDTH_FIXED)
				fixed_width += col[i + j].width;
			else
				flexible_columns++;
		}
		min += (cell->columns - 1) * border_spacing_h;

		/* distribute extra min to spanned columns */
		if (min < cell->min_width) {
			if (flexible_columns == 0) {
				extra = 1 + (cell->min_width - min) /
						cell->columns;
				for (j = 0; j != cell->columns; j++) {
					col[i + j].min += extra;
					if (col[i + j].max < col[i + j].min)
						col[i + j].max = col[i + j].min;
				}
			} else {
				extra = 1 + (cell->min_width - min) /
						flexible_columns;
				for (j = 0; j != cell->columns; j++) {
					if (col[i + j].type !=
							COLUMN_WIDTH_FIXED) {
						col[i + j].min += extra;
						if (col[i + j].max <
								col[i + j].min)
							col[i + j].max =
								col[i + j].min;
					}
				}
			}
		}

		/* find max width so far of spanned columns */
		for (j = 0; j != cell->columns; j++)
			max += col[i + j].max;
		max += (cell->columns - 1) * border_spacing_h;

		/* distribute extra max to spanned columns */
		if (max < cell->max_width && flexible_columns) {
			extra = 1 + (cell->max_width - max) / flexible_columns;
			for (j = 0; j != cell->columns; j++)
				if (col[i + j].type != COLUMN_WIDTH_FIXED)
					col[i + j].max += extra;
		}
	}

	for (i = 0; i != table->columns; i++) {
		if (col[i].max < col[i].min) {
			box_dump(stderr, table, 0, true);
			assert(0);
		}
		table_min += col[i].min;
		table_max += col[i].max;
	}

	/* fixed width takes priority, unless it is too narrow */
	if (css_computed_width_px(table->style, &content->unit_len_ctx,
			-1, &width) == CSS_WIDTH_SET) {
		if (table_min < width)
			table_min = width;
		if (table_max < width)
			table_max = width;
	}

	/* add margins, border, padding to min, max widths */
	calculate_mbp_width(&content->unit_len_ctx,
			table->style, LEFT, true, true, true,
			&extra_fixed, &extra_frac);
	calculate_mbp_width(&content->unit_len_ctx,
			table->style, RIGHT, true, true, true,
			&extra_fixed, &extra_frac);
	if (extra_fixed < 0)
		extra_fixed = 0;
	if (extra_frac < 0)
		extra_frac = 0;
	if (1.0 <= extra_frac)
		extra_frac = 0.9;
	table->min_width = (table_min + extra_fixed) / (1.0 - extra_frac);
	table->max_width = (table_max + extra_fixed) / (1.0 - extra_frac);
	table->min_width += (table->columns + 1) * border_spacing_h;
	table->max_width += (table->columns + 1) * border_spacing_h;

	/* a caption can make it wider, never more than its least width
	 * (CSS 2.1 17.4) */
	for (cell = table_first_caption(table); cell; cell = cell->next) {
		layout_minmax_block(cell, font_func, content);
		if (table->min_width < cell->min_width)
			table->min_width = cell->min_width;
		if (table->max_width < table->min_width)
			table->max_width = table->min_width;
	}

	assert(0 <= table->min_width && table->min_width <= table->max_width);
}

/**
 * Whether a replaced box can be as narrow as its container makes it
 *
 * Its least width is then 0 (CSS Sizing 3, 5.2.2), or a photo with width: 100%
 * would push the column it is in as wide as it is itself.
 */
static inline bool box_is_compressible(const struct box *b)
{
	css_unit unit = CSS_UNIT_PX;
	css_fixed value = 0;

	if (css_computed_max_width(b->style, &value, &unit) ==
			CSS_MAX_WIDTH_SET && unit == CSS_UNIT_PCT)
		return true;
	return css_computed_width(b->style, &value, &unit) == CSS_WIDTH_SET &&
			unit == CSS_UNIT_PCT;
}

/** How wide an image would be with room for all of it: by the sizes its style
 * gives, but for percentages, of what is not known yet */
static int object_own_width(const css_unit_ctx *unit_len_ctx, struct box *box)
{
	int width, height, min_width, max_width, min_height, max_height;
	int known;
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	layout_find_dimensions(unit_len_ctx, 0, -1, box, box->style, &width,
			&height, &max_width, &min_width, &max_height,
			&min_height, NULL, NULL, NULL);
	if (css_computed_width_px(box->style, unit_len_ctx, -1, &known) !=
			CSS_WIDTH_SET)
		width = AUTO;
	if (css_computed_max_width(box->style, &value, &unit) ==
			CSS_MAX_WIDTH_SET && unit == CSS_UNIT_PCT)
		max_width = -1;
	if (css_computed_min_width(box->style, &value, &unit) ==
			CSS_MIN_WIDTH_SET && unit == CSS_UNIT_PCT)
		min_width = 0;
	layout_get_object_dimensions(unit_len_ctx, box, &width, &height,
			min_width, max_width, min_height, max_height);
	return max(width, 0);
}

/** The space between a box on a line and the next, if there is one */
static int space_beside(struct box *b, const html_content *content)
{
	if (b->space == UNKNOWN_WIDTH) {
		/* beside a box that is no text it is of what it is in */
		bool atomic = b->type == BOX_INLINE_BLOCK ||
				b->type == BOX_INLINE_FLEX ||
				(b->type == BOX_INLINE &&
				lh__box_is_replace(b));
		plot_font_style_t fstyle;

		font_plot_style_from_css(&content->unit_len_ctx, atomic ?
				b->parent->parent->style : b->style, &fstyle);
		content->font_func->width(&fstyle, " ", 1, &b->space);
	}
	return b->space;
}

static bool keeps_line(const css_computed_style *style)
{
	enum css_white_space_e space = css_computed_white_space(style);

	return space == CSS_WHITE_SPACE_NOWRAP || space == CSS_WHITE_SPACE_PRE;
}

/** Whether a box on a line is one whole, beside which it may always break */
static bool is_atomic(const struct box *b)
{
	/* also the text in place of an image that is not there */
	return b->type == BOX_INLINE_BLOCK || b->type == BOX_INLINE_FLEX ||
			(b->type == BOX_INLINE && (lh__box_is_replace(b) ||
			(b->inline_end == NULL && b->text != NULL &&
			b->length > 0)));
}

/** A character of what is written without spaces (UAX #14: ID, H2, H3, CJ) */
static bool is_ideograph(uint32_t c)
{
	return (c >= 0x2e80 && c <= 0x9fff) || (c >= 0xa000 && c <= 0xa4cf) ||
			(c >= 0xac00 && c <= 0xd7ff) ||
			(c >= 0xf900 && c <= 0xfaff) ||
			(c >= 0xfe30 && c <= 0xfe4f) ||
			(c >= 0xff00 && c <= 0xffef) ||
			(c >= 0x1f000 && c <= 0x1faff) ||
			(c >= 0x20000 && c <= 0x3ffff);
}

static bool is_one_of(uint32_t c, const uint16_t *list, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (c == list[i])
			return true;
	return false;
}

/** Whether a regional indicator (U+1F1E6 to U+1F1FF), one half of a flag, starts
 * at a byte of a text */
static bool is_half_flag(const char *text, size_t length, size_t at)
{
	const uint8_t *s = (const uint8_t *) text + at;

	return length - at >= 4 && s[0] == 0xf0 && s[1] == 0x9f &&
			s[2] == 0x87 && s[3] >= 0xa6 && s[3] <= 0xbf;
}

/** Whether a byte of a text is between the two halves of a flag
 * (UAX #14 LB30a) */
static bool in_flag(const char *text, size_t length, size_t at)
{
	bool odd = false;
	size_t p;

	if (at >= length || !is_half_flag(text, length, at))
		return false;
	for (p = at; p >= 4 && is_half_flag(text, length, p - 4); p -= 4)
		odd = !odd;
	return odd;
}

/**
 * Whether a line may break between two characters that are not spaces
 *
 * Format facts: UAX #14 (LB7, LB8, LB8a, LB9, LB13, LB14, LB19, LB21, LB23a,
 * LB25, LB31),
 * by the classes of the characters: a hyphen, or a soft one, before a word, a
 * zero width space, and what is written without spaces.
 */
static bool breaks_at(uint32_t last, uint32_t next)
{
	static const uint16_t closing[] = { 0x2019, 0x201d, 0x3001, 0x3002,
			0x3009, 0x300b, 0x300d, 0x300f, 0x3011, 0x3015, 0x30fc,
			0xff01, 0xff09, 0xff0c, 0xff0e, 0xff1a, 0xff1b,
			0xff1f };
	static const uint16_t opening[] = { '(', '[', '{', 0x2018, 0x201c,
			0x3008, 0x300a, 0x300c, 0x300e, 0x3010, 0x3014,
			0xff08 };
	/* before and after a number: classes PR and PO, of those that would
	 * otherwise be parted from it */
	static const uint16_t prefix[] = { 0xfe69, 0xff04, 0xffe1, 0xffe5,
			0xffe6 };
	static const uint16_t postfix[] = { 0x2103, 0x2109, 0xfe6a, 0xff05,
			0xffe0 };
	bool letter = (next >= 'a' && next <= 'z') ||
			(next >= 'A' && next <= 'Z') ||
			(next >= 0xc0 && next < 0x2000);
	bool word = letter || is_ideograph(next);

	if (last == 0x200b || next == 0x200b)
		return true;
	/* what joins to the character before it */
	if (last == 0x200d || next == 0x200d ||
			(next >= 0x300 && next <= 0x36f) ||
			(next >= 0x3099 && next <= 0x309a) ||
			(next >= 0xfe00 && next <= 0xfe0f) ||
			(next >= 0x1f3fb && next <= 0x1f3ff))
		return false;
	if (last == '-' || last == 0xad || last == 0x2010 || last == 0x2013 ||
			last == 0x2014)
		return word;
	/* before an em dash too */
	if (next == 0x2014)
		return (last >= 'a' && last <= 'z') ||
				(last >= 'A' && last <= 'Z') ||
				(last >= '0' && last <= '9') ||
				is_ideograph(last);
	if (is_one_of(next, closing, NOF_ELEMENTS(closing)) ||
			is_one_of(last, opening, NOF_ELEMENTS(opening)) ||
			is_one_of(next, postfix, NOF_ELEMENTS(postfix)) ||
			(is_one_of(last, prefix, NOF_ELEMENTS(prefix)) &&
			(word || (next >= '0' && next <= '9'))))
		return false;
	if (is_ideograph(last))
		return word || next == 0x2018 || next == 0x201c || (next >= '0' && next <= '9') || next == '(' ||
				next == '[' || next == '{';
	return is_ideograph(next) && (last >= '0' && last != 0xa0 &&
			last != 0x2060 && last != 0xfeff);
}

/** Whether a line may break between two texts that no space is between */
static bool breaks_between(const struct box *a, const struct box *b)
{
	size_t at = utf8_prev(a->text, a->length);

	/* a->text ends in a whole flag if it has an even number of halves */
	if (is_half_flag(a->text, a->length, at) &&
			is_half_flag(b->text, b->length, 0) &&
			!in_flag(a->text, a->length, at))
		return false;
	return breaks_at(utf8_to_ucs4(a->text + at, a->length - at),
			utf8_to_ucs4(b->text, b->length));
}

/**
 * Whether a text may be cut before a byte of it, not its first: at a space,
 * which is then dropped, or between two characters
 */
static bool breaks_in(const char *text, size_t length, size_t at)
{
	size_t before;

	if (text[at] == ' ')
		return true;
	if (text[at - 1] == ' ')
		return false;
	if (in_flag(text, length, at))
		return false;
	before = utf8_prev(text, at);
	return breaks_at(utf8_to_ucs4(text + before, at - before),
			utf8_to_ucs4(text + at, length - at));
}

/** The start of the character after one of a text; after its end, one more */
static size_t next_char(const char *text, size_t length, size_t at)
{
	return at < length ? utf8_next(text, length, at) : length + 1;
}

/** Whether a text ends in a soft hyphen (U+00AD) */
static bool ends_soft(const char *text, size_t length)
{
	return length >= 2 && (uint8_t) text[length - 2] == 0xc2 &&
			(uint8_t) text[length - 1] == 0xad;
}

/** What a line that ends at a soft hyphen is wider by */
static int hyphen_width(const html_content *content,
		const plot_font_style_t *fstyle)
{
	int width = 0;

	content->font_func->width(fstyle, "-", 1, &width);
	return width;
}

/**
 * Find how much of a text fits
 *
 * \param x       The room
 * \param at      The last place it may be cut at with which it fits, or else
 *                the first; its length if it cannot be cut before that
 * \param width   Of the part before that
 * \param hyphen  What that part is wider by if the line ends there
 */
static void split_text(const html_content *content,
		const plot_font_style_t *fstyle, const char *text,
		size_t length, int x, size_t *at, int *width, int *hyphen)
{
	size_t from = 0, p;
	int sum = 0;

	*at = 0;
	*width = 0;
	*hyphen = 0;
	for (p = next_char(text, length, 0); p <= length;
			p = next_char(text, length, p)) {
		int part = 0, dash = 0;

		if (p < length && !breaks_in(text, length, p))
			continue;
		content->font_func->width(fstyle, text + from, p - from, &part);
		sum += part;
		if (p < length && ends_soft(text, p))
			dash = hyphen_width(content, fstyle);
		if (sum + dash > x && *at != 0)
			return;
		*at = p;
		*width = sum;
		*hyphen = dash;
		if (sum + dash > x || p == length)
			return;
		from = p;
	}
}

/** Where a line may break */
struct line_break {
	enum line_break_where {
		BREAK_NONE,	/* nowhere: all of it stays together */
		BREAK_FLOAT,	/* not looked for beyond a float */
		BREAK_BEFORE,	/* before a box */
		BREAK_WITHIN	/* at a space in a text */
	} where;
	struct box *box;	/* that, or where what stays together begins */
	size_t at;
};

/**
 * Find the last place before a box that a line may break at
 *
 * \param first  The first box of the line
 * \param b      The box: it is not looked into
 * \param from   Look only back to this one, the first or one after it
 */
static struct line_break find_break(struct box *first, struct box *b,
		const struct box *from)
{
	const css_computed_style *block = first->parent->parent->style;
	const struct box *next = b;	/* the text, or what is one whole */
	struct line_break found = { BREAK_NONE, b, 0 };
	struct box *p;
	/* the elements closed between the box looked at and next that hold the
	 * former, and those of them that are in what wraps: a line may end
	 * after a box if its parent wraps or one of these is in what does, and
	 * what opens before next does not count (as Chrome) */
	int closed = 0, wrapping = 0;

	if (b == first)
		return found;
	if (b->type == BOX_BR) {
		found.where = BREAK_BEFORE;
		return found;
	}
	for (p = b->prev; ; p = p->prev) {
		bool here = false, empty = false;

		if (lh__box_is_float_box(p)) {
			found.where = BREAK_FLOAT;
			return found;
		}
		if (p->type == BOX_INLINE_END &&
				!lh__box_is_replace(p->inline_end)) {
			closed++;
			if (!(p->inline_end->flags & KEEPS_OUTSIDE))
				wrapping++;
		} else if (p->type == BOX_INLINE && p->inline_end != NULL &&
				!lh__box_is_replace(p) && closed > 0) {
			closed--;
			if (!(p->flags & KEEPS_OUTSIDE))
				wrapping--;
		}
		if (lh__box_is_off_line(p)) {
			empty = true;
		} else if (p->type == BOX_INLINE_END) {
			here = p->space != 0 && !keeps_line(block);
			if (!here && lh__box_is_replace(p->inline_end)) {
				/* its fallback is between them */
				here = wrapping > 0 || !(p->inline_end->flags &
						KEEPS_OUTSIDE);
				if (!here)
					p = p->inline_end;
			}
			empty = true;
		} else if (is_atomic(p)) {
			here = wrapping > 0 || !(p->flags & KEEPS_OUTSIDE);
		} else if (p->type == BOX_INLINE) {
			/* a <wbr> also breaks what does not wrap; only an
			 * image that is not there has a space */
			here = (p->flags & BREAK_HERE) ||
					(p->space != 0 && !keeps_line(p->style));
			empty = true;
		} else if (p->text == NULL || p->length == 0) {
			here = p->space != 0 && !keeps_line(p->style);
			empty = true;
		} else {
			bool wraps = !keeps_line(p->style);

			/* where spaces are kept they are in the texts */
			here = wraps && ((p->space != 0 &&
					!(p->flags & KEEPS_OUTSIDE)) ||
					p->text[p->length - 1] == ' ');
			if (!here && next->type == BOX_TEXT &&
					next->text != NULL &&
					next->length > 0) {
				bool next_wraps = !keeps_line(next->style);

				here = (next_wraps && next->text[0] == ' ') ||
						((wraps || next_wraps) &&
						breaks_between(p, next));
			}
		}
		/* after a text too, when what follows is one whole; after one
		 * whole it was settled above */
		if (!here && !empty && is_atomic(next) && !is_atomic(p))
			here = wrapping > 0 || !keeps_line(p->style);
		if (here) {
			/* what ends there stays on the line, and what is
			 * positioned before the space */
			while (found.box != b &&
					(found.box->type == BOX_INLINE_END ||
					lh__box_is_off_line(found.box)))
				found.box = found.box->next;
			found.where = BREAK_BEFORE;
			return found;
		}
		if (!empty && p->type == BOX_TEXT && !keeps_line(p->style)) {
			size_t at = p->length;

			while (at > 0) {
				at = utf8_prev(p->text, at);
				if (at > 0 && breaks_in(p->text, p->length,
						at)) {
					found.where = BREAK_WITHIN;
					found.box = p;
					found.at = at;
					return found;
				}
			}
		}
		found.box = p;
		if (!empty) {
			next = p;
			closed = wrapping = 0;
		}
		if (p == from)
			return found;
	}
}

/** Whether a line can end after a text, before what is next on it */
static bool line_can_end(struct box *first, struct box *b)
{
	struct box *n;

	for (n = b->next; n != NULL && n->type != BOX_BR; n = n->next) {
		if (lh__box_is_float_box(n) || lh__box_is_off_line(n) ||
				n->type == BOX_INLINE_END)
			continue;
		if (is_atomic(n) || (n->text != NULL && n->length > 0)) {
			enum line_break_where where =
					find_break(first, n, b).where;

			return where == BREAK_BEFORE || where == BREAK_FLOAT;
		}
	}
	return false;
}

/**
 * Whether the next box is put on a line that is full: what ends there is, and
 * all until there is a place to break at
 *
 * \param beside  Whether there is a float beside the line, which it can go below
 * \param from    No place is before this one: for the next call, first NULL
 */
static bool line_goes_on(struct box *first, struct box *b, bool beside,
		const struct box **from)
{
	if (b == first || lh__box_is_float_box(b))
		return false;
	if (b->type == BOX_INLINE_END && b->prev->type == BOX_INLINE_END)
		return true;
	if (beside || find_break(first, b, *from != NULL ? *from :
			first).where != BREAK_NONE)
		return false;
	/* a break depends on what is on both sides of it */
	if ((b->type == BOX_TEXT && b->text != NULL && b->length > 0) ||
			(is_atomic(b) && !lh__box_is_off_line(b)))
		*from = b;
	return true;
}

/** Where the last of the boxes of a line that are before one ends */
static int line_end_before(const struct box *first, const struct box *b)
{
	while (b != first) {
		b = b->prev;
		if (lh__box_is_float_box(b) || lh__box_is_off_line(b))
			continue;
		if (b->type == BOX_TEXT)
			return b->x + b->width;
		if (b->type == BOX_INLINE && b->inline_end != NULL)
			return b->x + b->padding[LEFT];
		if (b->type != BOX_BR)
			return b->x + (b->type == BOX_INLINE_END ? 0 :
					b->padding[LEFT] + b->width) +
					b->padding[RIGHT] +
					b->border[RIGHT].width +
					b->margin[RIGHT];
	}
	return 0;
}

/**
 * Whether the least width of a line need not hold both a box and the text or
 * one whole before it, as a line may end between them
 *
 * Between two texts the caller knows.
 */
static bool parted(struct box *first, struct box *b, const struct box *last)
{
	enum line_break_where where;

	if (last == NULL || (!is_atomic(last) && !is_atomic(b)))
		return false;
	where = find_break(first, b, last).where;
	/* a float between them hides where */
	return where == BREAK_BEFORE || (where == BREAK_FLOAT &&
			!(last->flags & KEEPS_OUTSIDE));
}

/**
 * Calculate minimum and maximum width of a line.
 *
 * \param first       a box in an inline container
 * \param line_min    updated to minimum width of line starting at first
 * \param line_max    updated to maximum width of line starting at first
 * \param first_line  true iff this is the first line in the inline container
 * \param line_has_height  updated to true or false, depending on line
 * \param font_func Font functions.
 * \return  first box in next line, or 0 if no more lines
 * \post  0 <= *line_min <= *line_max
 */
static struct box *
layout_minmax_line(struct box *first,
		   int *line_min,
		   int *line_max,
		   bool first_line,
		   bool *line_has_height,
		   const struct gui_layout_table *font_func,
		   const html_content *content)
{
	int min = 0, max = 0, width, height, fixed;
	float frac;
	size_t i, j;
	struct box *b;
	struct box *block;
	plot_font_style_t fstyle;
	bool no_wrap;
	int run = 0;	/* what cannot be parted from what comes next */
	const struct box *beside = NULL;	/* the text before, in that */
	const struct box *last = NULL;	/* the text or one whole before */
	int lead = 0;	/* of run: the left edges of inlines opened since */

	assert(first->parent);
	assert(first->parent->parent);
	assert(first->parent->parent->style);

	block = first->parent->parent;
	no_wrap = (css_computed_white_space(block->style) ==
			CSS_WHITE_SPACE_NOWRAP ||
			css_computed_white_space(block->style) ==
			CSS_WHITE_SPACE_PRE);

	*line_has_height = false;


	/* corresponds to the pass 1 loop in layout_line() */
	for (b = first; b; b = b->next) {
		enum css_width_e wtype;
		enum css_height_e htype;
		enum css_box_sizing_e bs;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		assert(lh__box_is_inline_content(b));

		NSLOG(layout, DEBUG, "%p: min %i, max %i", b, min, max);

		if (b->type == BOX_BR) {
			*line_has_height = true;
			b = b->next;
			break;
		}

		if (lh__box_is_float_box(b)) {
			assert(b->children);
			if (b->children->type == BOX_TABLE)
				layout_minmax_table(b->children, font_func,
						content);
			else
				layout_minmax_block(b->children, font_func,
						content);
			b->min_width = b->children->min_width;
			b->max_width = b->children->max_width;
			if (min < b->min_width)
				min = b->min_width;
			max += b->max_width;
			continue;
		}

		if (b->type == BOX_INLINE_BLOCK || b->type == BOX_INLINE_FLEX) {
			layout_minmax_block(b, font_func, content);
			if (lh__box_is_off_line(b))
				continue;
			if (min < b->min_width)
				min = b->min_width;
			max += b->max_width;
			if (b->next)
				max += space_beside(b, content);

			if (parted(first, b, last))
				run = lead;
			run += b->min_width;
			min = max(min, run);
			if (b->next)
				run += space_beside(b, content);
			beside = NULL;
			last = b;
			lead = 0;

			/* however low, it makes a line */
			*line_has_height = true;
			continue;
		}

		assert(b->style);
		font_plot_style_from_css(&content->unit_len_ctx, b->style, &fstyle);

		if (b->type == BOX_INLINE && !b->object &&
				!(b->flags & REPLACE_DIM) &&
				!(b->flags & IFRAME)) {
			fixed = frac = 0;
			calculate_mbp_width(&content->unit_len_ctx,
					b->style, LEFT, true, true, true,
					&fixed, &frac);
			if (!b->inline_end)
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, RIGHT,
						true, true, true,
						&fixed, &frac);
			if (0 < fixed) {
				max += fixed;
				run += fixed;
				lead += fixed;
			}
			if (b->flags & BREAK_HERE) {
				run = lead = 0;
				beside = NULL;
			}
			/* empty ones make no line: see layout_has_no_line() */
			if (fixed != 0 || frac != 0)
				*line_has_height = true;
			/* \todo  consider fractional extra */
		} else if (b->type == BOX_INLINE_END) {
			int max_before = max;
			fixed = frac = 0;
			/* Only add RIGHT MBP for non-replaced inlines. Replaced
			 * inlines already include both L+R MBP in their width
			 * (computed in the replaced inline path below). */
			if (b->inline_end->object == NULL &&
					!(b->inline_end->flags & REPLACE_DIM)) {
				calculate_mbp_width(&content->unit_len_ctx,
						b->inline_end->style, RIGHT,
						true, true, true,
						&fixed, &frac);
			}
			if (0 < fixed) {
				max += fixed;
				run += fixed;
			}
			if (b->parent->flags & NEED_MIN)
				min = max(min, run);
			if (b->space != 0)
				run = 0;

			if (b->next) {
				if (b->space == UNKNOWN_WIDTH) {
					font_func->width(&fstyle, " ", 1,
							 &b->space);
				}
				max += b->space;
			}

			if (fixed != 0 || frac != 0)
				*line_has_height = true;
			continue;
		}

		if (lh__box_is_replace(b) == false) {
			/* inline non-replaced, 10.3.1 and 10.6.1 */
			bool no_wrap_box;
			if (!b->text)
				continue;

			no_wrap_box = (css_computed_white_space(b->style) ==
					CSS_WHITE_SPACE_NOWRAP ||
					css_computed_white_space(b->style) ==
					CSS_WHITE_SPACE_PRE);

			if (b->width == UNKNOWN_WIDTH) {
				/** \todo handle errors */

				/* If it's a select element, we must use the
				 * width of the widest option text */
				if (b->parent->parent->gadget &&
						b->parent->parent->gadget->type
						== GADGET_SELECT) {
					int opt_maxwidth = 0;
					struct form_option *o;

					for (o = b->parent->parent->gadget->
							data.select.items; o;
							o = o->next) {
						int opt_width;
						font_func->width(&fstyle,
								o->text,
								strlen(o->text),
								&opt_width);

						if (opt_maxwidth < opt_width)
							opt_maxwidth =opt_width;
					}

					b->width = opt_maxwidth;
					if (nsoption_bool(core_select_menu))
						b->width += SCROLLBAR_WIDTH;

				} else {
					font_func->width(&fstyle, b->text,
						b->length, &b->width);
					b->flags |= MEASURED;
				}
			}
			max += b->width;
			if (b->next) {
				if (b->space == UNKNOWN_WIDTH) {
					font_func->width(&fstyle, " ", 1,
							 &b->space);
				}
				max += b->space;
			}

			/* what is beside it without a space stays with it,
			 * unless a line may break between them */
			if (beside != NULL && b->length > 0 &&
					beside->length > 0 &&
					(!no_wrap_box ||
					!keeps_line(beside->style)) &&
					breaks_between(beside, b))
				run = 0;
			if (b->length > 0) {
				if (parted(first, b, last))
					run = lead;
				last = b;
				lead = 0;
			}

			if (no_wrap) {
				/* Don't wrap due to block style,
				 * so min is the same as max */
				min = max;

			} else if (no_wrap_box) {
				/* This inline box can't be wrapped,
				 * for min, consider box's width */
				run += b->width;
				if (min < run)
					min = run;
				/* nor is its space a place to part them */
				if (b->space != 0 && b->next)
					run += b->space;
				beside = b;

			} else if (b->parent->flags & NEED_MIN) {
				/* If we care what the minimum width is,
				 * calculate it.  (It's only needed if we're
				 * shrinking-to-fit.) */
				/* min = widest single word, with what is
				 * beside it without a space */
				for (i = 0, j = next_char(b->text, b->length, 0);
						j <= b->length;
						j = next_char(b->text,
						b->length, j)) {
					if (j < b->length && !breaks_in(b->text,
							b->length, j))
						continue;
					if (i > 0)
						run = 0;
					if (b->text[i] == ' ') {
						run = 0;
						i++;
					}
					font_func->width(&fstyle, b->text + i,
							 j - i, &width);
					run += width;
					if (min < run)
						min = run;
					/* and the hyphen, if a line ends here */
					if (ends_soft(b->text, j) &&
							(j < b->length ||
							(b->space == 0 &&
							line_can_end(first, b))))
						min = max(min, run + hyphen_width(
								content, &fstyle));
					i = j;
				}
				if (b->space != 0)
					run = b->flags & KEEPS_OUTSIDE ?
							run + b->space : 0;
				beside = b;
			}
			if (is_atomic(b))
				beside = NULL;

			*line_has_height = true;

			continue;
		}

		/* inline replaced, 10.3.2 and 10.6.2 */
		assert(b->style);
		beside = NULL;
		if (parted(first, b, last))
			run = lead;
		last = b;
		lead = 0;

		bs = css_computed_box_sizing(block->style);

		/* calculate box width */
		wtype = css_computed_width_px(b->style,
				&content->unit_len_ctx, -1, &width);
		if (wtype == CSS_WIDTH_SET) {
			if (bs == CSS_BOX_SIZING_BORDER_BOX) {
				fixed = frac = 0;
				calculate_mbp_width(&content->unit_len_ctx,
						block->style, LEFT,
						false, true, true,
						&fixed, &frac);
				calculate_mbp_width(&content->unit_len_ctx,
						block->style, RIGHT,
						false, true, true,
						&fixed, &frac);
				if (width < fixed) {
					width = fixed;
				}
			}
			if (width < 0)
				width = 0;
		} else {
			width = AUTO;
		}

		/* height */
		htype = css_computed_height(b->style, &value, &unit);
		if (htype == CSS_HEIGHT_SET) {
			height = FIXTOINT(css_unit_len2device_px(
					b->style,
					&content->unit_len_ctx,
					value, unit));
		} else {
			height = AUTO;
		}
		if (width == AUTO && (b->flags & PENDING_DIM))
			width = 0;

		if (b->object || (b->flags & REPLACE_DIM)) {
			if (b->object && html_object_is_document(b->object)) {
				int temp_height = height;
				layout_get_object_dimensions(
						&content->unit_len_ctx, b,
						&width, &temp_height,
						INT_MIN, INT_MAX,
						INT_MIN, INT_MAX);
			} else if (b->object) {
				width = object_own_width(
						&content->unit_len_ctx, b);
			}

			fixed = frac = 0;
			if (bs == CSS_BOX_SIZING_BORDER_BOX) {
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, LEFT,
						true, false, false,
						&fixed, &frac);
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, RIGHT,
						true, false, false,
						&fixed, &frac);
			} else {
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, LEFT,
						true, true, true,
						&fixed, &frac);
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, RIGHT,
						true, true, true,
						&fixed, &frac);
			}
			if (0 < width + fixed)
				width += fixed;
		} else if (b->flags & IFRAME) {
			/* TODO: handle percentage widths properly */
			if (width == AUTO)
				width = 400;

			fixed = frac = 0;
			if (bs == CSS_BOX_SIZING_BORDER_BOX) {
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, LEFT,
						true, false, false,
						&fixed, &frac);
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, RIGHT,
						true, false, false,
						&fixed, &frac);
			} else {
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, LEFT,
						true, true, true,
						&fixed, &frac);
				calculate_mbp_width(&content->unit_len_ctx,
						b->style, RIGHT,
						true, true, true,
						&fixed, &frac);
			}

			if (0 < width + fixed)
				width += fixed;

		} else {
			/* form control with no object */
			if (width == AUTO)
				width = FIXTOINT(css_unit_len2device_px(
						b->style,
						&content->unit_len_ctx,
						INTTOFIX(1), CSS_UNIT_EM));
		}

		if (min < width && !box_is_compressible(b))
			min = width;
		if (width > 0)
			max += width;
		if (width > 0 && !box_is_compressible(b)) {
			run += width;
			min = max(min, run);
		}


		*line_has_height = true;

		/* If this replaced inline was split into opening/closing boxes
		 * (has an inline_end), skip directly to the closing box. This
		 * prevents double-counting the right MBP (already included in
		 * width above) and prevents fallback children from contributing
		 * to the min/max width. The loop's b = b->next then advances
		 * past the closing box. */
		if (b->inline_end)
			b = b->inline_end;
		if (b->next) {
			max += space_beside(b, content);
			run += space_beside(b, content);
		}
	}

	if (first_line) {
		/* todo: handle percentage values properly */
		/* todo: handle text-indent interaction with floats */
		int text_indent = layout_text_indent(&content->unit_len_ctx,
				first->parent->parent->style, 100);
		min = (min + text_indent < 0) ? 0 : min + text_indent;
		max = (max + text_indent < 0) ? 0 : max + text_indent;
	}

	/* a hyphen may be wider than what follows it: the line is then as
	 * wide at most as at least */
	if (max < min)
		max = min;

	*line_min = min;
	*line_max = max;

	NSLOG(layout, DEBUG,  "line_min %i, line_max %i", min, max);

	assert(b != first);
	assert(0 <= *line_min);
	assert(*line_min <= *line_max);
	return b;
}


/**
 * Calculate minimum and maximum width of an inline container.
 *
 * \param inline_container  box of type INLINE_CONTAINER
 * \param[out] has_height set to true if container has height
 * \param font_func Font functions.
 * \post  inline_container->min_width and inline_container->max_width filled in,
 *        0 <= inline_container->min_width <= inline_container->max_width
 */
static void
layout_minmax_inline_container(struct box *inline_container,
			       bool *has_height,
			       const struct gui_layout_table *font_func,
			       const html_content *content)
{
	struct box *child;
	int line_min = 0, line_max = 0;
	int min = 0, max = 0;
	bool first_line = true;
	bool line_has_height;

	assert(inline_container->type == BOX_INLINE_CONTAINER);

	/* check if the widths have already been calculated */
	if (inline_container->max_width != UNKNOWN_MAX_WIDTH) {
		*has_height = (inline_container->flags & HAS_HEIGHT) != 0;
		return;
	}

	*has_height = false;

	for (child = inline_container->children; child; ) {
		child = layout_minmax_line(child, &line_min, &line_max,
				first_line, &line_has_height, font_func,
				content);
		if (min < line_min)
			min = line_min;
		if (max < line_max)
			max = line_max;
		first_line = false;
		*has_height |= line_has_height;
	}

	inline_container->min_width = min;
	inline_container->max_width = max;
	if (*has_height)
		inline_container->flags |= HAS_HEIGHT;
	else
		inline_container->flags &= ~HAS_HEIGHT;

	assert(0 <= inline_container->min_width &&
			inline_container->min_width <=
			inline_container->max_width);
}

/**
 * Find what a flex item adds to the widths of its container
 *
 * Its own min_width and max_width are those of its content, from which
 * flex-shrink starts; width, min-width and max-width are not in them.
 */
static void layout_minmax_flex_item(const struct box *item,
		const html_content *content, int *min_width, int *max_width)
{
	const css_unit_ctx *unit_ctx = &content->unit_len_ctx;
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;
	int fixed = 0, size;
	float frac = 0;

	*min_width = item->min_width;
	*max_width = item->max_width;
	if (item->style == NULL)
		return;
	calculate_mbp_width(unit_ctx, item->style, LEFT, true, true, true,
			&fixed, &frac);
	calculate_mbp_width(unit_ctx, item->style, RIGHT, true, true, true,
			&fixed, &frac);

	if (css_computed_width_px(item->style, unit_ctx, -1, &size) ==
			CSS_WIDTH_SET) {
		layout_handle_box_sizing(unit_ctx, item, 0, true, &size);
		*min_width = *max_width = size + fixed;
	}
	if (css_computed_max_width(item->style, &value, &unit) ==
			CSS_MAX_WIDTH_SET && unit != CSS_UNIT_PCT) {
		size = FIXTOINT(css_unit_len2device_px(item->style, unit_ctx,
				value, unit));
		layout_handle_box_sizing(unit_ctx, item, 0, true, &size);
		*min_width = min(*min_width, size + fixed);
		*max_width = min(*max_width, size + fixed);
	}
	if (css_computed_min_width(item->style, &value, &unit) ==
			CSS_MIN_WIDTH_SET && unit != CSS_UNIT_PCT) {
		size = FIXTOINT(css_unit_len2device_px(item->style, unit_ctx,
				value, unit));
		layout_handle_box_sizing(unit_ctx, item, 0, true, &size);
		*min_width = max(*min_width, size + fixed);
		*max_width = max(*max_width, size + fixed);
	}
	*min_width = max(*min_width, 0);
	*max_width = max(*max_width, *min_width);
}

/**
 * Calculate minimum and maximum width of a block.
 *
 * \param block  box of type BLOCK, INLINE_BLOCK, or TABLE_CELL
 * \param font_func font functions
 * \param content The HTML content being layed out.
 * \post  block->min_width and block->max_width filled in,
 *        0 <= block->min_width <= block->max_width
 */
static void layout_minmax_block(
		struct box *block,
		const struct gui_layout_table *font_func,
		const html_content *content)
{
	struct box *child;
	int min = 0, max = 0;
	int extra_fixed = 0;
	float extra_frac = 0;
	enum css_width_e wtype = CSS_WIDTH_AUTO;
	css_fixed width = 0;
	css_unit wunit = CSS_UNIT_PX;
	enum css_height_e htype = CSS_HEIGHT_AUTO;
	css_fixed height = 0;
	css_unit hunit = CSS_UNIT_PX;
	enum css_box_sizing_e bs = CSS_BOX_SIZING_CONTENT_BOX;
	bool using_min_border_box = false;
	bool using_max_border_box = false;
	bool child_has_height = false;

	assert(block->type == BOX_BLOCK ||
			block->type == BOX_FLEX ||
			block->type == BOX_INLINE_FLEX ||
			block->type == BOX_INLINE_BLOCK ||
			block->type == BOX_TABLE_CELL);

	/* check if the widths have already been calculated */
	if (block->max_width != UNKNOWN_MAX_WIDTH)
		return;

	if (block->style != NULL) {
		wtype = css_computed_width(block->style, &width, &wunit);
		htype = css_computed_height(block->style, &height, &hunit);
		bs = css_computed_box_sizing(block->style);
	}

	/* set whether the minimum width is of any interest for this box */
	if (lh__is_width_of_contents(wtype) || ((block->parent && lh__box_is_float_box(block->parent)) ||
			block->type == BOX_INLINE_BLOCK ||
			block->type == BOX_INLINE_FLEX) &&
			wtype != CSS_WIDTH_SET) {
		/* box shrinks to fit; need minimum width */
		block->flags |= NEED_MIN;
	} else if (block->type == BOX_TABLE_CELL) {
		/* box shrinks to fit; need minimum width */
		block->flags |= NEED_MIN;
	} else if (block->parent && (block->parent->flags & NEED_MIN) &&
			wtype != CSS_WIDTH_SET) {
		/* box inside shrink-to-fit context; need minimum width */
		block->flags |= NEED_MIN;
	} else if (block->parent && (block->parent->type == BOX_FLEX)) {
		/* box is flex item */
		block->flags |= NEED_MIN;
	}

	if (block->gadget && (block->gadget->type == GADGET_TEXTBOX ||
			block->gadget->type == GADGET_PASSWORD ||
			block->gadget->type == GADGET_FILE ||
			block->gadget->type == GADGET_TEXTAREA) &&
			block->style && wtype == CSS_WIDTH_AUTO) {
		css_fixed size = INTTOFIX(10);
		css_unit unit = CSS_UNIT_EM;

		min = max = FIXTOINT(css_unit_len2device_px(block->style,
				&content->unit_len_ctx, size, unit));

		block->flags |= HAS_HEIGHT;
	}

	if (block->gadget && (block->gadget->type == GADGET_RADIO ||
			block->gadget->type == GADGET_CHECKBOX) &&
			block->style && wtype == CSS_WIDTH_AUTO) {
		css_fixed size = INTTOFIX(1);
		css_unit unit = CSS_UNIT_EM;

		/* form checkbox or radio button
		 * if width is AUTO, set it to 1em */
		min = max = FIXTOINT(css_unit_len2device_px(block->style,
				&content->unit_len_ctx, size, unit));

		block->flags |= HAS_HEIGHT;
	}

	if (block->object) {
		if (content_get_type(block->object) == CONTENT_HTML) {
			layout_minmax_block(html_get_box_tree(block->object),
					font_func, content);
			min = html_get_box_tree(block->object)->min_width;
			max = html_get_box_tree(block->object)->max_width;
		} else {
			min = max = object_own_width(&content->unit_len_ctx,
					block);
		}

		block->flags |= HAS_HEIGHT;
	} else if (block->flags & IFRAME) {
		/** \todo do we need to know the min/max width of the iframe's
		 * content? */
		block->flags |= HAS_HEIGHT;
	} else {
		/* recurse through children */
		for (child = block->children; child; child = child->next) {
			switch (child->type) {
			case BOX_FLEX:
			case BOX_BLOCK:
				layout_minmax_block(child, font_func,
						content);
				if (child->flags & HAS_HEIGHT)
					child_has_height = true;
				break;
			case BOX_INLINE_CONTAINER:
				if (block->flags & NEED_MIN)
					child->flags |= NEED_MIN;

				layout_minmax_inline_container(child,
						&child_has_height, font_func,
						content);
				if (child_has_height &&
						child ==
						child->parent->children) {
					block->flags |= MAKE_HEIGHT;
				}
				break;
			case BOX_TABLE:
				layout_minmax_table(child, font_func,
						content);
				/* todo: fix for zero height tables */
				child_has_height = true;
				child->flags |= MAKE_HEIGHT;
				break;
			default:
				assert(0);
			}
			assert(child->max_width != UNKNOWN_MAX_WIDTH);

			if (child->style &&
					(css_computed_position(child->style) ==
							CSS_POSITION_ABSOLUTE ||
					css_computed_position(child->style) ==
							CSS_POSITION_FIXED)) {
				/* This child is positioned out of normal flow,
				 * so it will have no affect on width */
				continue;
			}

			if (lh__box_is_grid_container(block)) {
				/* below, for all of them */
			} else if (lh__box_is_flex_container(block)) {
				int child_min, child_max;

				layout_minmax_flex_item(child, content,
						&child_min, &child_max);
				if (lh__flex_main_is_horizontal(block)) {
					int gap = max > 0 ? lh__gap(block,
							&content->unit_len_ctx,
							COLUMNS, -1) : 0;

					if (css_computed_flex_wrap(
							block->style) ==
							CSS_FLEX_WRAP_NOWRAP)
						min += child_min + gap;
					else
						min = max(min, child_min);
					max += child_max + gap;
				} else {
					min = max(min, child_min);
					max = max(max, child_max);
				}
			} else {
				if (min < child->min_width)
					min = child->min_width;
				if (max < child->max_width)
					max = child->max_width;
			}


			if (child_has_height)
				block->flags |= HAS_HEIGHT;
		}
		if (lh__box_is_grid_container(block)) {
			layout_minmax_grid(block, content, &min, &max);
			block->flags |= HAS_HEIGHT;
		}
		/* its contents have no say in its width */
		if (contained(block) != CSS_CONTAINER_TYPE_NORMAL)
			min = max = 0;
	}

	if (max < min) {
		box_dump(stderr, block, 0, true);
		assert(0);
	}

	/* a scrollbar is beside what is in the box */
	min += box_bar_room(block, RIGHT);
	max += box_bar_room(block, RIGHT);

	/* fixed width takes priority */
	if (block->type != BOX_TABLE_CELL && (!lh__box_is_flex_item(block) ||
			lh__box_is_grid_container(block->parent))) {
		bool border_box = bs == CSS_BOX_SIZING_BORDER_BOX;
		enum css_max_width_e max_type;
		enum css_min_width_e min_type;
		css_unit unit = CSS_UNIT_PX;
		css_fixed value = 0;
		int width;

		if (css_computed_width_px(block->style, &content->unit_len_ctx,
				-1, &width) == CSS_WIDTH_SET) {
			min = max = width;
			using_max_border_box = border_box;
			using_min_border_box = border_box;
		}

		min_type = css_computed_min_width(block->style, &value, &unit);
		if (min_type == CSS_MIN_WIDTH_SET && unit != CSS_UNIT_PCT) {
			int val = FIXTOINT(css_unit_len2device_px(block->style,
					&content->unit_len_ctx, value, unit));

			if (min < val) {
				min = val;
				using_min_border_box = border_box;
			}
		}

		max_type = css_computed_max_width(block->style, &value, &unit);
		if (max_type == CSS_MAX_WIDTH_SET && unit != CSS_UNIT_PCT) {
			int val = FIXTOINT(css_unit_len2device_px(block->style,
					&content->unit_len_ctx, value, unit));

			if (val >= 0 && max > val) {
				max = val;
				using_max_border_box = border_box;
			}
		}
	}

	if (lh__box_is_replace(block) && box_is_compressible(block)) {
		min = 0;
		using_min_border_box = false;
	}

	if (htype == CSS_HEIGHT_SET && hunit != CSS_UNIT_PCT &&
			height > INTTOFIX(0)) {
		block->flags |= MAKE_HEIGHT;
		block->flags |= HAS_HEIGHT;
	}

	/* add margins, border, padding to min, max widths */
	/* Note: we don't know available width here so percentage margin
	 * and paddings are wrong. */
	calculate_mbp_width(&content->unit_len_ctx, block->style, LEFT,
			false, true, true, &extra_fixed, &extra_frac);
	calculate_mbp_width(&content->unit_len_ctx, block->style, RIGHT,
			false, true, true, &extra_fixed, &extra_frac);

	if (using_max_border_box) {
		max -= extra_fixed;
		max = max(max, 0);
	}

	if (using_min_border_box) {
		min -= extra_fixed;
		min = max(min, 0);
	}

	if (max < min) {
		min = max;
	}

	calculate_mbp_width(&content->unit_len_ctx, block->style, LEFT,
			true, false, false, &extra_fixed, &extra_frac);
	calculate_mbp_width(&content->unit_len_ctx, block->style, RIGHT,
			true, false, false, &extra_fixed, &extra_frac);

	if (extra_fixed < 0)
		extra_fixed = 0;
	if (extra_frac < 0)
		extra_frac = 0;
	if (1.0 <= extra_frac)
		extra_frac = 0.9;
	if (block->style != NULL &&
			(css_computed_float(block->style) == CSS_FLOAT_LEFT ||
			css_computed_float(block->style) == CSS_FLOAT_RIGHT)) {
		/* floated boxs */
		block->min_width = min + extra_fixed;
		block->max_width = max + extra_fixed;
	} else {
		/* not floated */
		block->min_width = (min + extra_fixed) / (1.0 - extra_frac);
		block->max_width = (max + extra_fixed) / (1.0 - extra_frac);
	}

	assert(0 <= block->min_width);
	assert(block->min_width <= block->max_width);
}


/** Whether an inline box, or its end, has width of its own on some side */
static bool has_side(const css_unit_ctx *unit_len_ctx, const struct box *box)
{
	int fixed = 0;
	float frac = 0;

	if (box->style == NULL)
		return false;
	/* the end has the right side of its inline box */
	if (box->type == BOX_INLINE)
		calculate_mbp_width(unit_len_ctx, box->style, LEFT,
				true, true, true, &fixed, &frac);
	if (box->type == BOX_INLINE_END || box->inline_end == NULL)
		calculate_mbp_width(unit_len_ctx, box->type == BOX_INLINE_END &&
				box->inline_end != NULL ?
				box->inline_end->style : box->style, RIGHT,
				true, true, true, &fixed, &frac);
	return fixed != 0 || frac != 0;
}

/**
 * Whether nothing in an inline container makes a line
 *
 * Inline boxes without text, margins, padding or borders do not; what floats
 * or is positioned is not in the line (CSS 2.1 9.4.2).
 */
static bool layout_has_no_line(const css_unit_ctx *unit_len_ctx,
		const struct box *inline_container)
{
	const struct box *c;

	if (inline_container->parent->gadget != NULL)
		return false;
	for (c = inline_container->children; c != NULL; c = c->next) {
		if (lh__box_is_float_box(c) || (c->type == BOX_TEXT &&
				c->length == 0))
			continue;
		if (lh__box_is_off_line(c))
			continue;
		if ((c->type != BOX_INLINE && c->type != BOX_INLINE_END) ||
				c->text != NULL || c->gadget != NULL ||
				lh__box_is_replace(c) ||
				has_side(unit_len_ctx, c))
			return false;
	}
	return true;
}

/** Whether margins collapse through an inline container */
static bool layout_margins_go_through(const css_unit_ctx *unit_len_ctx,
		const struct box *inline_container)
{
	const struct box *c;

	for (c = inline_container->children; c != NULL; c = c->next) {
		if (lh__box_is_float_box(c))
			return false;	/* it is placed below the margin */
	}
	return layout_has_no_line(unit_len_ctx, inline_container);
}

/** Whether a block has height even if all that is in it has none */
static bool has_least_height(const struct box *box)
{
	css_fixed height = 0;
	css_unit unit = CSS_UNIT_PX;

	return box->style != NULL && css_computed_min_height(box->style,
			&height, &unit) == CSS_MIN_HEIGHT_SET && height > 0;
}

/** Whether a block is a block formatting context of its own */
static bool is_own_context(const struct box *box)
{
	return box_overflow_x(box) != CSS_OVERFLOW_VISIBLE ||
			box_overflow_y(box) != CSS_OVERFLOW_VISIBLE ||
			contained(box) != CSS_CONTAINER_TYPE_NORMAL;
}

/** Whether the margins in a block do not reach its own bottom margin */
static bool closed_below(const struct box *box)
{
	css_fixed height = 0;
	css_unit unit = CSS_UNIT_PX;

	return box->padding[BOTTOM] != 0 || box->border[BOTTOM].width != 0 ||
			box->type != BOX_BLOCK ||
			is_own_context(box) ||
			(box->children == NULL && has_least_height(box)) ||
			(box->style != NULL && css_computed_height(box->style,
				&height, &unit) == CSS_HEIGHT_SET &&
				unit != CSS_UNIT_PCT && height > 0);
}

/** Collapse a margin with others */
static void add_margin(int margin, int *pos, int *neg)
{
	if (*pos < margin)
		*pos = margin;
	else if (*neg < -margin)
		*neg = -margin;
}

/** The margin below a box as far as it collapses with others: that of an
 * absolute one does not (CSS 2.1 8.3.1), and is of the layout before */
static int margin_below(const struct box *box)
{
	return box->style != NULL && lh__box_is_absolute(box) ? 0 :
			box->margin[BOTTOM];
}

/**
 * Find next block that current margin collapses to.
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box    box to start tree-order search from (top margin is included)
 * \param  block  box responsible for current block fromatting context
 * \param  viewport_height  height of viewport in px
 * \param  max_pos_margin  updated to to maximum positive margin encountered
 * \param  max_neg_margin  updated to to maximum negative margin encountered
 * \return  next box that current margin collapses to, or NULL if none.
 */
static struct box*
layout_next_margin_block(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		struct box *block,
		int viewport_height,
		int *max_pos_margin,
		int *max_neg_margin)
{
	unsigned int below = 0;	/* levels gone down here: all that was passed
				 * in the boxes there is without height */

	assert(block != NULL);

	while (box != NULL) {

		if (box->type == BOX_INLINE_CONTAINER || (box->style &&
				(css_computed_position(box->style) !=
					CSS_POSITION_ABSOLUTE &&
				 css_computed_position(box->style) !=
					CSS_POSITION_FIXED))) {
			/* Not positioned */

			/* Get margins */
			if (box->style) {
				layout_find_dimensions(unit_len_ctx,
						box->parent->width,
						viewport_height, box,
						box->style,
						NULL, NULL, NULL, NULL,
						NULL, NULL, box->margin,
						box->padding, box->border);

				/* Apply top margin */
				if (*max_pos_margin < box->margin[TOP])
					*max_pos_margin = box->margin[TOP];
				else if (*max_neg_margin < -box->margin[TOP])
					*max_neg_margin = -box->margin[TOP];
			}

			/* Check whether box is the box current margin collapses
			 * to */
			if ((box->type != BOX_BLOCK &&
					(box->flags & MAKE_HEIGHT) != 0) ||
					(box->type == BOX_BLOCK &&
					(box->children == NULL || box->object) &&
					((box->flags & MAKE_HEIGHT) != 0 ||
					closed_below(box))) ||
					box->type == BOX_FLEX ||
					box->border[TOP].width ||
					box->padding[TOP] ||
					is_own_context(box) ||
					(box->type == BOX_INLINE_CONTAINER &&
					!layout_margins_go_through(unit_len_ctx,
						box))) {
				/* Collapse to this box; return it */
				return box;
			}
		}


		/* Find next box: not one in what is positioned */
		if (box->type == BOX_BLOCK && !box->object && box->children &&
				box->style && !lh__box_is_absolute(box) &&
				is_own_context(box) == false) {
			/* Down into children. */
			box = box->children;
			below++;
		} else {
			if (!box->next) {
				/* No more siblings:
				 * Go up to first ancestor with a sibling. */
				do {
					/* Apply bottom margin */
					add_margin(margin_below(box),
							max_pos_margin,
							max_neg_margin);

					box = box->parent;
					if (box != block &&
							(closed_below(box) ||
							(below > 0 &&
							has_least_height(box))))
						return box;
					below -= below > 0;
				} while (box != block && !box->next);

				if (box == block) {
					/* Margins don't collapse with stuff
					 * outside the block formatting context
					 */
					return block;
				}
			}

			/* Apply bottom margin */
			add_margin(margin_below(box), max_pos_margin,
					max_neg_margin);

			/* To next sibling. */
			box = box->next;

			/* Get margins */
			if (box->style) {
				layout_find_dimensions(unit_len_ctx,
						box->parent->width,
						viewport_height, box,
						box->style,
						NULL, NULL, NULL, NULL,
						NULL, NULL, box->margin,
						box->padding, box->border);
			}
		}
	}

	return NULL;
}


/**
 * Find y coordinate which clears all floats on left and/or right.
 *
 * \param  fl	  first float in float list
 * \param  clear  type of clear
 * \return  y coordinate relative to ancestor box for floats
 */
static int layout_clear(struct box *fl, enum css_clear_e clear)
{
	int y = 0;
	for (; fl; fl = fl->next_float) {
		if ((clear == CSS_CLEAR_LEFT || clear == CSS_CLEAR_BOTH) &&
				fl->type == BOX_FLOAT_LEFT)
			if (y < fl->y + fl->height)
				y = fl->y + fl->height;
		if ((clear == CSS_CLEAR_RIGHT || clear == CSS_CLEAR_BOTH) &&
				fl->type == BOX_FLOAT_RIGHT)
			if (y < fl->y + fl->height)
				y = fl->y + fl->height;
	}
	return y;
}


/**
 * Find left and right edges in a vertical range.
 *
 * \param  fl	  first float in float list
 * \param  y0	  start of y range to search
 * \param  y1	  end of y range to search
 * \param  x0	  start left edge, updated to available left edge
 * \param  x1	  start right edge, updated to available right edge
 * \param  left	  returns float on left if present
 * \param  right  returns float on right if present
 */
static void
find_sides(struct box *fl,
	   int y0, int y1,
	   int *x0, int *x1,
	   struct box **left,
	   struct box **right)
{
	int fy0, fy1, fx0, fx1;

	NSLOG(layout, DEBUG, "y0 %i, y1 %i, x0 %i, x1 %i", y0, y1, *x0, *x1);

	*left = *right = 0;
	for (; fl; fl = fl->next_float) {
		fy1 = fl->y + fl->height;
		if (fy1 < y0) {
			/* Floats are sorted in order of decreasing bottom pos.
			 * Past here, all floats will be too high to concern us.
			 */
			return;
		}
		fy0 = fl->y;
		if (y0 < fy1 && fy0 <= y1) {
			if (fl->type == BOX_FLOAT_LEFT) {
				fx1 = fl->x + fl->width;
				if (*x0 < fx1) {
					*x0 = fx1;
					*left = fl;
				}
			} else {
				fx0 = fl->x;
				if (fx0 < *x1) {
					*x1 = fx0;
					*right = fl;
				}
			}
		}
	}

	NSLOG(layout, DEBUG,  "x0 %i, x1 %i, left %p, right %p", *x0, *x1,
	      *left, *right);
}




/**
 * Solve the width constraint as given in CSS 2.1 section 10.3.3.
 *
 * \param  box              Box to solve constraint for
 * \param  available_width  Max width available in pixels
 * \param  width	    Current box width
 * \param  lm		    Min left margin required to avoid floats in px.
 *				zero if not applicable
 * \param  rm		    Min right margin required to avoid floats in px.
 *				zero if not applicable
 * \param  max_width	    Box max-width ( -ve means no max-width to apply)
 * \param  min_width	    Box min-width ( <=0 means no min-width to apply)
 * \return		    New box width
 *
 * \post \a box's left/right margins will be updated.
 */
static int
layout_solve_width(struct box *box,
		   int available_width,
		   int width,
		   int lm,
		   int rm,
		   int max_width,
		   int min_width)
{
	bool auto_width = false;

	/* Increase specified left/right margins */
	if (box->margin[LEFT] != AUTO && box->margin[LEFT] < lm &&
			box->margin[LEFT] >= 0)
		box->margin[LEFT] = lm;
	if (box->margin[RIGHT] != AUTO && box->margin[RIGHT] < rm &&
			box->margin[RIGHT] >= 0)
		box->margin[RIGHT] = rm;

	/* Find width */
	if (width == AUTO) {
		int margin_left = box->margin[LEFT];
		int margin_right = box->margin[RIGHT];

		if (margin_left == AUTO) {
			margin_left = lm;
		}
		if (margin_right == AUTO) {
			margin_right = rm;
		}

		width = available_width -
				(margin_left + box->border[LEFT].width +
				box->padding[LEFT] + box->padding[RIGHT] +
				box->border[RIGHT].width + margin_right);
		width = width < 0 ? 0 : width;
		auto_width = true;
	}

	if (max_width >= 0 && width > max_width) {
		/* max-width is admissable and width exceeds max-width */
		width = max_width;
		auto_width = false;
	}

	if (min_width > 0 && width < min_width) {
		/* min-width is admissable and width is less than max-width */
		width = min_width;
		auto_width = false;
	}

	/* Width was auto, and unconstrained by min/max width, so we're done */
	if (auto_width) {
		/* any other 'auto' become 0 or the minimum required values */
		if (box->margin[LEFT] == AUTO) {
			box->margin[LEFT] = lm;
		}
		if (box->margin[RIGHT] == AUTO) {
			box->margin[RIGHT] = rm;
		}
		return width;
	}

	/* Width was not auto, or was constrained by min/max width
	 * Need to compute left/right margins */

	/* HTML alignment (only applies to over-constrained boxes) */
	if (box->margin[LEFT] != AUTO && box->margin[RIGHT] != AUTO &&
			box->parent != NULL && box->parent->style != NULL) {
		switch (css_computed_text_align(box->parent->style)) {
		case CSS_TEXT_ALIGN_LIBCSS_RIGHT:
			box->margin[LEFT] = AUTO;
			box->margin[RIGHT] = 0;
			break;
		case CSS_TEXT_ALIGN_LIBCSS_CENTER:
			box->margin[LEFT] = box->margin[RIGHT] = AUTO;
			break;
		case CSS_TEXT_ALIGN_LIBCSS_LEFT:
			box->margin[LEFT] = 0;
			box->margin[RIGHT] = AUTO;
			break;
		default:
			/* Leave it alone; no HTML alignment */
			break;
		}
	}

	if (box->margin[LEFT] == AUTO && box->margin[RIGHT] == AUTO) {
		/* make the margins equal, centering the element */
		box->margin[LEFT] = box->margin[RIGHT] =
				(available_width - lm - rm -
				(box->border[LEFT].width + box->padding[LEFT] +
				width + box->padding[RIGHT] +
				box->border[RIGHT].width)) / 2;

		if (box->margin[LEFT] < 0) {
			box->margin[RIGHT] += box->margin[LEFT];
			box->margin[LEFT] = 0;
		}

		box->margin[LEFT] += lm;

	} else if (box->margin[LEFT] == AUTO) {
		box->margin[LEFT] = available_width - lm -
				(box->border[LEFT].width + box->padding[LEFT] +
				width + box->padding[RIGHT] +
				box->border[RIGHT].width + box->margin[RIGHT]);
		box->margin[LEFT] = box->margin[LEFT] < lm
				? lm : box->margin[LEFT];
	} else {
		/* margin-right auto or "over-constrained" */
		box->margin[RIGHT] = available_width - rm -
				(box->margin[LEFT] + box->border[LEFT].width +
				 box->padding[LEFT] + width +
				 box->padding[RIGHT] +
				 box->border[RIGHT].width);
	}

	return width;
}


/**
 * Compute dimensions of box, margins, paddings, and borders for a block-level
 * element.
 *
 * \param  unit_len_ctx          Length conversion context
 * \param  available_width  Max width available in pixels
 * \param  viewport_height  Height of viewport in pixels or -ve if unknown
 * \param  lm		    min left margin required to avoid floats in px.
 *				zero if not applicable
 * \param  rm		    min right margin required to avoid floats in px.
 *				zero if not applicable
 * \param  box		    box to find dimensions of. updated with new width,
 *			    height, margins, borders and paddings
 *
 * See CSS 2.1 10.3.3, 10.3.4, 10.6.2, and 10.6.3.
 */
static void
layout_block_find_dimensions(
		const css_unit_ctx *unit_len_ctx,
		int available_width,
		int viewport_height,
		int lm,
		int rm,
		struct box *box)
{
	int width, max_width, min_width;
	int height, max_height, min_height;
	int *margin = box->margin;
	int *padding = box->padding;
	struct box_border *border = box->border;
	const css_computed_style *style = box->style;

	layout_find_dimensions(unit_len_ctx, available_width, viewport_height, box,
			style, &width, &height, &max_width, &min_width,
			&max_height, &min_height, margin, padding, border);

	if (box->object && !(box->flags & REPLACE_DIM) &&
			content_get_type(box->object) != CONTENT_HTML) {
		/* block-level replaced element, see 10.3.4 and 10.6.2 */
		layout_get_object_dimensions(unit_len_ctx, box,
				&width, &height,
				min_width, max_width, min_height, max_height);
	}

	box->width = layout_solve_width(box, available_width, width, lm, rm,
			max_width, min_width);
	box->height = height;

	if (margin[TOP] == AUTO)
		margin[TOP] = 0;
	if (margin[BOTTOM] == AUTO)
		margin[BOTTOM] = 0;
}


/**
 * Moves the children of a box by a specified amount
 *
 * \param  box  top of tree of boxes
 * \param  x	the amount to move children by horizontally
 * \param  y	the amount to move children by vertically
 */
static void layout_move_children(struct box *box, int x, int y)
{
	assert(box);

	for (box = box->children; box; box = box->next) {
		box->x += x;
		box->y += y;
	}
}


/* Documented in layout_internal.h */
bool layout_table(
		struct box *table,
		int available_width,
		html_content *content)
{
	unsigned int columns = table->columns;  /* total columns */
	unsigned int i;
	unsigned int *row_span;
	int *excess_y;
	int table_width, min_width = 0, max_width = 0;
	int required_width = 0;
	int x, remainder = 0, count = 0;
	int table_height = 0;
	int min_height = 0;
	int *xs;  /* array of column x positions */
	int auto_width;
	int spare_width;
	int relative_sum = 0;
	int border_spacing_h = 0, border_spacing_v = 0;
	int spare_height;
	int positioned_columns = 0;
	struct box *containing_block = NULL;
	struct box *c;
	struct box *row;
	struct box *row_group;
	struct box **row_span_cell;
	struct column *col;
	const css_computed_style *style = table->style;
	enum css_height_e htype;
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	assert(table->type == BOX_TABLE);
	assert(style);
	assert(table->children && table->children->children);
	assert(columns);

	/* allocate working buffers */
	col = malloc(columns * sizeof col[0]);
	excess_y = malloc(columns * sizeof excess_y[0]);
	row_span = malloc(columns * sizeof row_span[0]);
	row_span_cell = malloc(columns * sizeof row_span_cell[0]);
	xs = malloc((columns + 1) * sizeof xs[0]);
	if (!col || !xs || !row_span || !excess_y || !row_span_cell) {
		free(col);
		free(excess_y);
		free(row_span);
		free(row_span_cell);
		free(xs);
		return false;
	}

	memcpy(col, table->col, sizeof(col[0]) * columns);

	/* find margins, paddings, and borders for table and cells */
	layout_find_dimensions(&content->unit_len_ctx, available_width, -1, table,
			style, 0, 0, 0, 0, 0, 0, table->margin, table->padding,
			table->border);
	for (row_group = table->children; row_group &&
			row_group->type == BOX_TABLE_ROW_GROUP;
			row_group = row_group->next) {
		for (row = row_group->children; row; row = row->next) {
			for (c = row->children; c; c = c->next) {
				assert(c->style);
				table_used_border_for_cell(
						&content->unit_len_ctx, c);
				layout_find_dimensions(&content->unit_len_ctx,
						available_width, -1, c,
						c->style, 0, 0, 0, 0, 0, 0,
						0, c->padding, c->border);
			}
		}
	}

	/* border-spacing is used in the separated borders model */
	if (css_computed_border_collapse(style) ==
			CSS_BORDER_COLLAPSE_SEPARATE) {
		css_fixed h = 0, v = 0;
		css_unit hu = CSS_UNIT_PX, vu = CSS_UNIT_PX;

		css_computed_border_spacing(style, &h, &hu, &v, &vu);

		border_spacing_h = FIXTOINT(css_unit_len2device_px(
				style, &content->unit_len_ctx, h, hu));
		border_spacing_v = FIXTOINT(css_unit_len2device_px(
				style, &content->unit_len_ctx, v, vu));
	}

	/* find specified table width, or available width if auto-width */
	if (css_computed_width_px(style, &content->unit_len_ctx,
			available_width, &table_width) == CSS_WIDTH_SET) {
		/* specified width includes border */
		table_width -= table->border[LEFT].width +
				table->border[RIGHT].width;
		table_width = table_width < 0 ? 0 : table_width;

		auto_width = table_width;
	} else {
		table_width = AUTO;
		auto_width = available_width -
				((table->margin[LEFT] == AUTO ? 0 :
						table->margin[LEFT]) +
				 table->border[LEFT].width +
				 table->padding[LEFT] +
				 table->padding[RIGHT] +
				 table->border[RIGHT].width +
				 (table->margin[RIGHT] == AUTO ? 0 :
						table->margin[RIGHT]));
	}

	/* Find any table height specified within CSS/HTML */
	htype = css_computed_height(style, &value, &unit);
	if (htype == CSS_HEIGHT_SET) {
		if (unit == CSS_UNIT_PCT) {
			/* This is the minimum height for the table
			 * (see 17.5.3) */
			if (lh__box_is_absolute(table)) {
				/* Table is absolutely positioned */
				assert(table->float_container);
				containing_block = table->float_container;
			} else if (table->float_container &&
					!lh__box_is_absolute(table) &&
					(css_computed_float(table->style) ==
						CSS_FLOAT_LEFT ||
					css_computed_float(table->style) ==
						CSS_FLOAT_RIGHT)) {
				/* Table is a float */
				assert(table->parent && table->parent->parent &&
						table->parent->parent->parent);
				containing_block =
						table->parent->parent->parent;
			} else if (table->parent && table->parent->type !=
					BOX_INLINE_CONTAINER) {
				/* Table is a block level element */
				containing_block = table->parent;
			} else if (table->parent && table->parent->type ==
					BOX_INLINE_CONTAINER) {
				/* Table is an inline block */
				assert(table->parent->parent);
				containing_block = table->parent->parent;
			}

			/* the viewport, a fixed box's, has no style */
			if (containing_block && containing_block->style) {
				css_fixed ignored = 0;

				htype = (containing_block->flags &
						HEIGHT_GIVEN) != 0 ?
						CSS_HEIGHT_SET :
						css_computed_height(
						containing_block->style,
						&ignored, &unit);
			}

			if (containing_block &&
					containing_block->height != AUTO &&
					(lh__box_is_absolute(table) ||
					htype == CSS_HEIGHT_SET)) {
				/* Table is absolutely positioned or its
				 * containing block has a valid specified
				 * height. (CSS 2.1 Section 10.5) */
				min_height = FPCT_OF_INT_TOINT(value,
						containing_block->height);
			}
		} else {
			/* This is the minimum height for the table
			 * (see 17.5.3) */
			min_height = FIXTOINT(css_unit_len2device_px(
					style, &content->unit_len_ctx,
					value, unit));
		}
	}

	/* calculate width required by cells */
	for (i = 0; i != columns; i++) {

		NSLOG(layout, DEBUG,
		      "table %p, column %u: type %s, width %i, min %i, max %i",
		      table,
		      i,
		      ((const char *[]){
			      "UNKNOWN",
				      "FIXED",
				      "AUTO",
				      "PERCENT",
				      "RELATIVE",
				      })[col[i].type],
		      col[i].width,
		      col[i].min,
		      col[i].max);


		if (col[i].positioned) {
			positioned_columns++;
			continue;
		} else if (col[i].type == COLUMN_WIDTH_FIXED) {
			if (col[i].width < col[i].min)
				col[i].width = col[i].max = col[i].min;
			else
				col[i].min = col[i].max = col[i].width;
			required_width += col[i].width;
		} else if (col[i].type == COLUMN_WIDTH_PERCENT) {
			int width = col[i].width * auto_width / 100;
			required_width += col[i].min < width ? width :
					col[i].min;
		} else
			required_width += col[i].min;

		NSLOG(layout, DEBUG,  "required_width %i", required_width);
	}
	required_width += (columns + 1 - positioned_columns) *
			border_spacing_h;

	NSLOG(layout, DEBUG,
	      "width %i, min %i, max %i, auto %i, required %i", table_width,
	      table->min_width, table->max_width, auto_width, required_width);

	if (auto_width < required_width) {
		/* table narrower than required width for columns:
		 * treat percentage widths as maximums */
		for (i = 0; i != columns; i++) {
			if (col[i].type == COLUMN_WIDTH_RELATIVE)
				continue;
			if (col[i].type == COLUMN_WIDTH_PERCENT) {
				col[i].max = auto_width * col[i].width / 100;
				if (col[i].max < col[i].min)
					col[i].max = col[i].min;
			}
			min_width += col[i].min;
			max_width += col[i].max;
		}
	} else {
		/* take percentages exactly */
		for (i = 0; i != columns; i++) {
			if (col[i].type == COLUMN_WIDTH_RELATIVE)
				continue;
			if (col[i].type == COLUMN_WIDTH_PERCENT) {
				int width = auto_width * col[i].width / 100;
				if (width < col[i].min)
					width = col[i].min;
				col[i].min = col[i].width = col[i].max = width;
				col[i].type = COLUMN_WIDTH_FIXED;
			}
			min_width += col[i].min;
			max_width += col[i].max;
		}
	}

	/* allocate relative widths */
	spare_width = auto_width;
	for (i = 0; i != columns; i++) {
		if (col[i].type == COLUMN_WIDTH_RELATIVE)
			relative_sum += col[i].width;
		else if (col[i].type == COLUMN_WIDTH_FIXED)
			spare_width -= col[i].width;
		else
			spare_width -= col[i].min;
	}
	spare_width -= (columns + 1) * border_spacing_h;
	if (relative_sum != 0) {
		if (spare_width < 0)
			spare_width = 0;
		for (i = 0; i != columns; i++) {
			if (col[i].type == COLUMN_WIDTH_RELATIVE) {
				col[i].min = ceil(col[i].max =
						(float) spare_width
						* (float) col[i].width
						/ relative_sum);
				min_width += col[i].min;
				max_width += col[i].max;
			}
		}
	}
	min_width += (columns + 1) * border_spacing_h;
	max_width += (columns + 1) * border_spacing_h;

	if (auto_width <= min_width) {
		/* not enough space: minimise column widths */
		for (i = 0; i < columns; i++) {
			col[i].width = col[i].min;
		}
		table_width = min_width;
	} else if (max_width <= auto_width) {
		/* more space than maximum width */
		if (table_width == AUTO) {
			/* for auto-width tables, make columns max width */
			for (i = 0; i < columns; i++) {
				col[i].width = col[i].max;
			}
			table_width = max_width;
		} else {
			/* for fixed-width tables, distribute the extra space
			 * too */
			unsigned int flexible_columns = 0;
			for (i = 0; i != columns; i++)
				if (col[i].type != COLUMN_WIDTH_FIXED)
					flexible_columns++;
			if (flexible_columns == 0) {
				int extra = (table_width - max_width) / columns;
				remainder = (table_width - max_width) -
						(extra * columns);
				for (i = 0; i != columns; i++) {
					col[i].width = col[i].max + extra;
					count -= remainder;
					if (count < 0) {
						col[i].width++;
						count += columns;
					}
				}

			} else {
				int extra = (table_width - max_width) /
						flexible_columns;
				remainder = (table_width - max_width) -
						(extra * flexible_columns);
				for (i = 0; i != columns; i++)
					if (col[i].type != COLUMN_WIDTH_FIXED) {
						col[i].width = col[i].max +
								extra;
						count -= remainder;
						if (count < 0) {
							col[i].width++;
							count += flexible_columns;
						}
					}
			}
		}
	} else {
		/* space between min and max: fill it exactly */
		float scale = (float) (auto_width - min_width) /
				(float) (max_width - min_width);
		/* fprintf(stderr, "filling, scale %f\n", scale); */
		for (i = 0; i < columns; i++) {
			col[i].width = col[i].min + (int) (0.5 +
					(col[i].max - col[i].min) * scale);
		}
		table_width = auto_width;
	}

	/* no narrower than a caption's least width, which spans the border */
	for (c = table_first_caption(table); c; c = c->next) {
		int need, extra, rest, flexible = 0;

		if (c->max_width == UNKNOWN_MAX_WIDTH)
			layout_minmax_block(c, content->font_func, content);
		need = c->min_width - table->border[LEFT].width -
				table->padding[LEFT] - table->padding[RIGHT] -
				table->border[RIGHT].width;
		if (table_width >= need)
			continue;
		for (i = 0; i != columns; i++)
			if (!col[i].positioned)
				flexible++;
		if (flexible == 0)
			continue;
		extra = need - table_width;
		rest = extra % flexible;
		for (i = 0; i != columns; i++) {
			if (col[i].positioned)
				continue;
			col[i].width += extra / flexible + (rest > 0);
			if (rest > 0)
				rest--;
		}
		table_width = need;
	}

	xs[0] = x = border_spacing_h;
	for (i = 0; i != columns; i++) {
		if (!col[i].positioned)
			x += col[i].width + border_spacing_h;
		xs[i + 1] = x;
		row_span[i] = 0;
		excess_y[i] = 0;
		row_span_cell[i] = 0;
	}

	/* position cells */
	table_height = border_spacing_v;
	for (row_group = table->children; row_group &&
			row_group->type == BOX_TABLE_ROW_GROUP;
			row_group = row_group->next) {
		int row_group_height = 0;
		for (row = row_group->children; row; row = row->next) {
			int row_height = 0;

			htype = css_computed_height(row->style, &value, &unit);
			if (htype == CSS_HEIGHT_SET && unit != CSS_UNIT_PCT) {
				row_height = FIXTOINT(css_unit_len2device_px(
						row->style,
						&content->unit_len_ctx,
						value, unit));
			}
			for (c = row->children; c; c = c->next) {
				assert(c->style);
				c->width = xs[c->start_column + c->columns] -
						xs[c->start_column] -
						border_spacing_h -
						c->border[LEFT].width -
						c->padding[LEFT] -
						c->padding[RIGHT] -
						c->border[RIGHT].width;
				c->float_children = 0;
				c->cached_place_below_level = 0;

				c->height = AUTO;
				if (!layout_block_context(c, -1, content)) {
					free(col);
					free(excess_y);
					free(row_span);
					free(row_span_cell);
					free(xs);
					return false;
				}
				/* warning: c->descendant_y0 and
				 * c->descendant_y1 used as temporary storage
				 * until after vertical alignment is complete */
				c->descendant_y0 = c->height;
				c->descendant_y1 = c->padding[BOTTOM];

				htype = css_computed_height(c->style,
						&value, &unit);

				if (htype == CSS_HEIGHT_SET &&
						unit != CSS_UNIT_PCT) {
					/* some sites use height="1" or similar
					 * to attempt to make cells as small as
					 * possible, so treat it as a minimum */
					int h = FIXTOINT(css_unit_len2device_px(
							c->style,
							&content->unit_len_ctx,
							value, unit));
					if (c->height < h)
						c->height = h;
				}
				/* specified row height is treated as a minimum
				 */
				if (c->height < row_height)
					c->height = row_height;
				c->x = xs[c->start_column] +
						c->border[LEFT].width;
				c->y = c->border[TOP].width;
				for (i = 0; i != c->columns; i++) {
					row_span[c->start_column + i] = c->rows;
					excess_y[c->start_column + i] =
							c->border[TOP].width +
							c->padding[TOP] +
							c->height +
							c->padding[BOTTOM] +
							c->border[BOTTOM].width;
					row_span_cell[c->start_column + i] = 0;
				}
				row_span_cell[c->start_column] = c;
				c->padding[BOTTOM] = -border_spacing_v -
						c->border[TOP].width -
						c->padding[TOP] -
						c->height -
						c->border[BOTTOM].width;
			}
			for (i = 0; i != columns; i++)
				if (row_span[i] != 0)
					row_span[i]--;
				else
					row_span_cell[i] = 0;
			if (row->next || (row_group->next &&
					row_group->next->type ==
					BOX_TABLE_ROW_GROUP)) {
				/* row height is greatest excess of a cell
				 * which ends in this row */
				for (i = 0; i != columns; i++)
					if (row_span[i] == 0 && row_height <
							excess_y[i])
						row_height = excess_y[i];
			} else {
				/* except in the last row */
				for (i = 0; i != columns; i++)
					if (row_height < excess_y[i])
						row_height = excess_y[i];
			}
			for (i = 0; i != columns; i++) {
				if (row_height < excess_y[i])
					excess_y[i] -= row_height;
				else
					excess_y[i] = 0;
				if (row_span_cell[i] != 0)
					row_span_cell[i]->padding[BOTTOM] +=
							row_height +
							border_spacing_v;
			}

			row->x = 0;
			row->y = row_group_height;
			row->width = table_width;
			row->height = row_height;
			row_group_height += row_height + border_spacing_v;
		}
		row_group->x = 0;
		row_group->y = table_height;
		row_group->width = table_width;
		row_group->height = row_group_height;
		table_height += row_group_height;
	}
	/* Table height is either the height of the contents, or specified
	 * height if greater */
	table_height = max(table_height, min_height);
	/** \todo distribute spare height over the row groups / rows / cells */

	/* Captions are in the table's box, above and below its rows, as wide
	 * as its border box; its own border and background go round the
	 * rows (CSS 2.1 17.4, table_caption_extents()) */
	if (table_first_caption(table) != NULL) {
		int above = 0, below = 0, y0;
		int avail = table->border[LEFT].width + table->padding[LEFT] +
				table_width + table->padding[RIGHT] +
				table->border[RIGHT].width;

		for (c = table_first_caption(table); c; c = c->next) {
			int w, h, max_w, min_w, max_h, min_h;

			layout_find_dimensions(&content->unit_len_ctx, avail,
					-1, c, c->style, &w, &h,
					&max_w, &min_w, &max_h, &min_h,
					c->margin, c->padding, c->border);
			c->width = layout_solve_width(c, avail, w, 0, 0,
					max_w, min_w);
			c->height = AUTO;
			c->float_children = 0;
			c->cached_place_below_level = 0;
			if (!layout_block_context(c, -1, content)) {
				free(col);
				free(excess_y);
				free(row_span);
				free(row_span_cell);
				free(xs);
				return false;
			}
			if (h != AUTO && c->height < h)
				c->height = h;
			if (c->margin[TOP] == AUTO)
				c->margin[TOP] = 0;
			if (c->margin[BOTTOM] == AUTO)
				c->margin[BOTTOM] = 0;
			c->x = -table->border[LEFT].width + c->margin[LEFT] +
					c->border[LEFT].width;
			if (table_caption_below(c))
				continue;
			c->y = -table->border[TOP].width + above +
					c->margin[TOP] + c->border[TOP].width;
			above += c->margin[TOP] + c->border[TOP].width +
					c->padding[TOP] + c->height +
					c->padding[BOTTOM] +
					c->border[BOTTOM].width +
					c->margin[BOTTOM];
		}
		y0 = above + table->padding[TOP] + table_height +
				table->padding[BOTTOM] +
				table->border[BOTTOM].width;
		for (c = table_first_caption(table); c; c = c->next) {
			if (!table_caption_below(c))
				continue;
			c->y = y0 + below + c->margin[TOP] +
					c->border[TOP].width;
			below += c->margin[TOP] + c->border[TOP].width +
					c->padding[TOP] + c->height +
					c->padding[BOTTOM] +
					c->border[BOTTOM].width +
					c->margin[BOTTOM];
		}
		for (row_group = table->children; row_group &&
				row_group->type == BOX_TABLE_ROW_GROUP;
				row_group = row_group->next)
			row_group->y += above;
		table_height += above + below;
	}

	/* perform vertical alignment */
	for (row_group = table->children; row_group &&
			row_group->type == BOX_TABLE_ROW_GROUP;
			row_group = row_group->next) {
		for (row = row_group->children; row; row = row->next) {
			for (c = row->children; c; c = c->next) {
				enum css_vertical_align_e vertical_align;

				/* unextended bottom padding is in
				 * c->descendant_y1, and unextended
				 * cell height is in c->descendant_y0 */
				spare_height = (c->padding[BOTTOM] -
						c->descendant_y1) +
						(c->height - c->descendant_y0);

				vertical_align = css_computed_vertical_align(
						c->style, &value, &unit);

				switch (vertical_align) {
				case CSS_VERTICAL_ALIGN_SUB:
				case CSS_VERTICAL_ALIGN_SUPER:
				case CSS_VERTICAL_ALIGN_TEXT_TOP:
				case CSS_VERTICAL_ALIGN_TEXT_BOTTOM:
				case CSS_VERTICAL_ALIGN_SET:
				case CSS_VERTICAL_ALIGN_BASELINE:
					/* todo: baseline alignment, for now
					 * just use ALIGN_TOP */
				case CSS_VERTICAL_ALIGN_TOP:
					break;
				case CSS_VERTICAL_ALIGN_MIDDLE:
					c->padding[TOP] += spare_height / 2;
					c->padding[BOTTOM] -= spare_height / 2;
					layout_move_children(c, 0,
							spare_height / 2);
					break;
				case CSS_VERTICAL_ALIGN_BOTTOM:
					c->padding[TOP] += spare_height;
					c->padding[BOTTOM] -= spare_height;
					layout_move_children(c, 0,
							spare_height);
					break;
				case CSS_VERTICAL_ALIGN_INHERIT:
					assert(0);
					break;
				}
			}
		}
	}

	/* Top and bottom margins of 'auto' are set to 0.  CSS2.1 10.6.3 */
	if (table->margin[TOP] == AUTO)
		table->margin[TOP] = 0;
	if (table->margin[BOTTOM] == AUTO)
		table->margin[BOTTOM] = 0;

	free(col);
	free(excess_y);
	free(row_span);
	free(row_span_cell);
	free(xs);

	table->width = table_width;
	table->height = table_height;

	return true;
}


/** What min-height or max-height leaves for the contents, without what
 * box-sizing has in it and a scrollbar */
static int content_height(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int height)
{
	layout_handle_box_sizing(unit_len_ctx, box,
			box->parent != NULL ? box->parent->width : 0, false,
			&height);
	return max(height - box_bar_room(box, BOTTOM), 0);
}

/**
 * Manimpulate box height according to CSS min-height and max-height properties
 *
 * \param  unit_len_ctx      CSS length conversion context for document.
 * \param  box		block to modify with any min-height or max-height
 * \param  container	containing block for absolutely positioned elements, or
 *			NULL for non absolutely positioned elements.
 * \return		whether the height has been changed
 */
static bool layout_apply_minmax_height(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		struct box *container)
{
	int h;
	struct box *containing_block = NULL;
	bool updated = false;

	/* Find containing block for percentage heights */
	if (box->style != NULL && lh__box_is_absolute(box)) {
		/* Box is absolutely positioned */
		assert(container);
		containing_block = container;
	} else if (box->float_container && box->style != NULL &&
			(css_computed_float(box->style) == CSS_FLOAT_LEFT ||
			 css_computed_float(box->style) == CSS_FLOAT_RIGHT)) {
		/* Box is a float */
		assert(box->parent && box->parent->parent &&
				box->parent->parent->parent);
		containing_block = box->parent->parent->parent;
	} else if (box->parent && box->parent->type != BOX_INLINE_CONTAINER) {
		/* Box is a block level element */
		containing_block = box->parent;
	} else if (box->parent && box->parent->type == BOX_INLINE_CONTAINER) {
		/* Box is an inline block */
		assert(box->parent->parent);
		containing_block = box->parent->parent;
	}

	if (box->style) {
		enum css_height_e htype = CSS_HEIGHT_AUTO;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;
		int cb_height;

		/* the viewport, a fixed box's, has no style */
		if (containing_block && containing_block->style) {
			htype = (containing_block->flags & HEIGHT_GIVEN) != 0 ?
					CSS_HEIGHT_SET : css_computed_height(
					containing_block->style, &value, &unit);
		}

		/* CSS 2.1 §10.1: containing block for abs/fixed-pos is
		 * the padding box (content + padding) */
		cb_height = containing_block ? containing_block->height : 0;
		if (containing_block &&
				containing_block->height != AUTO &&
				box->style != NULL &&
				(css_computed_position(box->style) ==
					CSS_POSITION_ABSOLUTE ||
				 css_computed_position(box->style) ==
					CSS_POSITION_FIXED)) {
			cb_height += containing_block->padding[TOP] +
					containing_block->padding[BOTTOM];
		}

		/* max-height */
		if (css_computed_max_height(box->style, &value, &unit) ==
				CSS_MAX_HEIGHT_SET) {
			if (unit == CSS_UNIT_PCT) {
				if (containing_block &&
					containing_block->height != AUTO &&
					(lh__box_is_absolute(box) ||
						htype == CSS_HEIGHT_SET)) {
					/* Box is absolutely positioned or its
					 * containing block has a valid
					 * specified height. (CSS 2.1
					 * Section 10.5) */
					h = FPCT_OF_INT_TOINT(value,
						cb_height);
					h = content_height(unit_len_ctx, box, h);
					if (h < box->height) {
						box->height = h;
						updated = true;
					}
				}
			} else {
				h = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						value, unit));
				h = content_height(unit_len_ctx, box, h);
				if (h < box->height) {
					box->height = h;
					updated = true;
				}
			}
		}

		/* min-height */
		if (ns_computed_min_height(box->style, &value, &unit) ==
				CSS_MIN_HEIGHT_SET) {
			if (unit == CSS_UNIT_PCT) {
				if (containing_block &&
					containing_block->height != AUTO &&
					(lh__box_is_absolute(box) ||
						htype == CSS_HEIGHT_SET)) {
					/* Box is absolutely positioned or its
					 * containing block has a valid
					 * specified height. (CSS 2.1
					 * Section 10.5) */
					h = FPCT_OF_INT_TOINT(value,
						cb_height);
					h = content_height(unit_len_ctx, box, h);
					if (h > box->height) {
						box->height = h;
						updated = true;
					}
				}
			} else {
				h = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						value, unit));
				h = content_height(unit_len_ctx, box, h);
				if (h > box->height) {
					box->height = h;
					updated = true;
				}
			}
		}
	}
	return updated;
}


/**
 * Layout a block which contains an object.
 *
 * \param  block  box of type BLOCK, INLINE_BLOCK, TABLE, or TABLE_CELL
 * \return  true on success, false on memory exhaustion
 */
static bool layout_block_object(struct box *block)
{
	assert(block);
	assert(block->type == BOX_BLOCK ||
			block->type == BOX_FLEX ||
			block->type == BOX_INLINE_BLOCK ||
			block->type == BOX_INLINE_FLEX ||
			block->type == BOX_TABLE ||
			block->type == BOX_TABLE_CELL);
	assert(block->object);

	NSLOG(layout, DEBUG,  "block %p, object %p, width %i", block,
	      hlcache_handle_get_url(block->object), block->width);

	if (content_can_reformat(block->object)) {
		content_reformat(block->object, false, block->width, 1);
	} else {
		/* Non-HTML objects */
		/* this case handled already in
		 * layout_block_find_dimensions() */
	}

	return true;
}


/**
 * Insert a float into a container.
 *
 * \param  cont	  block formatting context block, used to contain float
 * \param  b      box to add to float
 *
 * This sorts floats in order of descending bottom edges.
 */
static void add_float_to_container(struct box *cont, struct box *b)
{
	struct box *box = cont->float_children;
	int b_bottom = b->y + b->height;

	assert(b->type == BOX_FLOAT_LEFT || b->type == BOX_FLOAT_RIGHT);

	if (box == NULL) {
		/* No other float children */
		b->next_float = NULL;
		cont->float_children = b;
		return;
	} else if (b_bottom >= box->y + box->height) {
		/* Goes at start of list */
		b->next_float = cont->float_children;
		cont->float_children = b;
	} else {
		struct box *prev = NULL;
		while (box != NULL && b_bottom < box->y + box->height) {
			prev = box;
			box = box->next_float;
		}
		if (prev != NULL) {
			b->next_float = prev->next_float;
			prev->next_float = b;
		}
	}
}


/**
 * Split a text box.
 *
 * \param  content     memory pool for any new boxes
 * \param  fstyle      style for text in text box
 * \param  split_box   box with text to split
 * \param  new_length  new length for text in split_box, after splitting
 * \param  new_width   new width for text in split_box, after splitting
 * \return  true on success, false on memory exhaustion
 *
 * A new box is created and inserted into the box tree after split_box,
 * containing the text after new_length excluding the initial space character.
 */
static bool
layout_text_box_split(html_content *content,
		      plot_font_style_t *fstyle,
		      struct box *split_box,
		      size_t new_length,
		      int new_width)
{
	int space_width = split_box->space;
	struct box *c2;
	const struct gui_layout_table *font_func = content->font_func;
	bool space = (split_box->text[new_length] == ' ');
	int used_length = new_length + (space ? 1 : 0);

	if ((space && space_width == 0) || space_width == UNKNOWN_WIDTH) {
		/* We're need to add a space, and we don't know how big
		 * it's to be, OR we have a space of unknown width anyway;
		 * Calculate space width */
		font_func->width(fstyle, " ", 1, &space_width);
	}

	if (split_box->space == UNKNOWN_WIDTH)
		split_box->space = space_width;
	if (!space)
		space_width = 0;

	/* Create clone of split_box, c2 */
	c2 = talloc_memdup(split_box, split_box, sizeof *c2);
	if (!c2)
		return false;
	c2->flags |= CLONE;
	c2->flags &= ~HYPHENATED;

	/* Set remaining text in c2 */
	c2->text += used_length;

	/* Set c2 according to the remaining text */
	c2->width -= new_width + space_width;
	c2->flags &= ~MEASURED; /* width has been estimated */
	c2->length = split_box->length - used_length;

	/* Update split_box for its reduced text */
	split_box->width = new_width;
	split_box->flags |= MEASURED;
	split_box->length = new_length;
	split_box->space = space_width;

	/* Insert c2 into box list */
	c2->next = split_box->next;
	split_box->next = c2;
	c2->prev = split_box;
	if (c2->next)
		c2->next->prev = c2;
	else
		c2->parent->last = c2;

	NSLOG(layout, DEBUG,
	      "split_box %p len: %" PRIsizet " \"%.*s\"",
	      split_box,
	      split_box->length,
	      (int)split_box->length,
	      split_box->text);
	NSLOG(layout, DEBUG,
	      "  new_box %p len: %" PRIsizet " \"%.*s\"",
	      c2,
	      c2->length,
	      (int)c2->length,
	      c2->text);

	return true;
}


/** Forget that a line ended at the soft hyphen of a text */
static void unhyphenate(struct box *b)
{
	b->flags &= ~(HYPHENATED | MEASURED);
	b->width = UNKNOWN_WIDTH;
}

/**
 * A line that goes on shows a hyphen where it ends at a soft one
 *
 * \param first  The first box of the line
 * \param next   The first of the next line
 * \param x      Where the line ends; updated
 */
static void hyphenate(struct box *first, struct box *next, int *x,
		const html_content *content)
{
	struct box *d, *b;
	plot_font_style_t fstyle;
	int width;

	for (d = next; d != first; d = d->prev) {
		b = d->prev;
		if (b->type == BOX_INLINE_END || lh__box_is_float_box(b) ||
				lh__box_is_off_line(b) || (b->type != BOX_BR &&
				!is_atomic(b) && (b->text == NULL ||
				b->length == 0)))
			continue;
		if (b->type != BOX_TEXT || b->space != 0 ||
				keeps_line(b->style) ||
				!ends_soft(b->text, b->length))
			return;
		font_plot_style_from_css(&content->unit_len_ctx, b->style,
				&fstyle);
		width = hyphen_width(content, &fstyle);
		b->width += width;
		b->flags |= HYPHENATED;
		for (d = b->next; d != next; d = d->next)
			d->x += width;
		*x += width;
		return;
	}
}

/**
 * End a line at a place it may break at
 *
 * \param at  Its box is then the first of the next line
 * \param x   Updated to where the line ends
 * \return  true on success, false on memory exhaustion
 */
static bool line_cut(struct box *first, struct line_break *at, int *x,
		html_content *content)
{
	if (at->where == BREAK_WITHIN) {
		plot_font_style_t fstyle;
		int width;

		font_plot_style_from_css(&content->unit_len_ctx,
				at->box->style, &fstyle);
		content->font_func->width(&fstyle, at->box->text, at->at,
				&width);
		if (!layout_text_box_split(content, &fstyle, at->box, at->at,
				width))
			return false;
		at->box = at->box->next;
	}
	*x = line_end_before(first, at->box);
	return true;
}


/**
 * Compute dimensions of box, margins, paddings, and borders for a floating
 * element using shrink-to-fit. Also used for inline-blocks.
 *
 * \param  unit_len_ctx     CSS length conversion context for document.
 * \param  available_width  Max width available in pixels
 * \param  style            Box's style
 * \param  box              Box for which to find dimensions
 *                            Box margins, borders, paddings, width and
 *                            height are updated.
 */
static void
layout_float_find_dimensions(
		const css_unit_ctx *unit_len_ctx,
		int available_width,
		const css_computed_style *style,
		struct box *box)
{
	int width, height, max_width, min_width, max_height, min_height;
	int *margin = box->margin;
	int *padding = box->padding;
	struct box_border *border = box->border;

	layout_find_dimensions(unit_len_ctx, available_width, -1, box, style,
			&width, &height, &max_width, &min_width,
			&max_height, &min_height, margin, padding, border);

	if (margin[LEFT] == AUTO)
		margin[LEFT] = 0;
	if (margin[RIGHT] == AUTO)
		margin[RIGHT] = 0;

	if (box->object && !(box->flags & REPLACE_DIM) &&
			content_get_type(box->object) != CONTENT_HTML) {
		/* Floating replaced element, with intrinsic width or height.
		 * See 10.3.6 and 10.6.2 */
		layout_get_object_dimensions(unit_len_ctx, box,
				&width, &height,
				min_width, max_width, min_height, max_height);
	} else if (box->gadget && (box->gadget->type == GADGET_TEXTBOX ||
			box->gadget->type == GADGET_PASSWORD ||
			box->gadget->type == GADGET_FILE ||
			box->gadget->type == GADGET_TEXTAREA)) {
		css_fixed size = 0;
		css_unit unit = CSS_UNIT_EM;

		/* Give sensible dimensions to gadgets, with auto width/height,
		 * that don't shrink to fit contained text. */
		assert(box->style);

		if (box->gadget->type == GADGET_TEXTBOX ||
				box->gadget->type == GADGET_PASSWORD ||
				box->gadget->type == GADGET_FILE) {
			if (width == AUTO) {
				size = INTTOFIX(10);
				width = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						size, unit));
			}
			if (box->gadget->type == GADGET_FILE &&
					height == AUTO) {
				size = FLTTOFIX(1.5);
				height = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						size, unit));
			}
		}
		if (box->gadget->type == GADGET_TEXTAREA) {
			if (width == AUTO) {
				size = INTTOFIX(10);
				width = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						size, unit));
			}
			if (height == AUTO) {
				size = INTTOFIX(4);
				height = FIXTOINT(css_unit_len2device_px(
						box->style, unit_len_ctx,
						size, unit));
			}
		}
	} else if (width == AUTO) {
		/* CSS 2.1 section 10.3.5 */
		width = min(max(box->min_width, available_width),
				box->max_width);

		/* width includes margin, borders and padding */
		if (width == available_width) {
			width -= box->margin[LEFT] + box->border[LEFT].width +
					box->padding[LEFT] +
					box->padding[RIGHT] +
					box->border[RIGHT].width +
					box->margin[RIGHT];
		} else {
			/* width was obtained from a min_width or max_width
			 * value, so need to use the same method for calculating
			 * mbp as was used in layout_minmax_block() */
			int fixed = box_bar_room(box, RIGHT);
			float frac = 0;
			calculate_mbp_width(unit_len_ctx, box->style, LEFT,
					true, true, true, &fixed, &frac);
			calculate_mbp_width(unit_len_ctx, box->style, RIGHT,
					true, true, true, &fixed, &frac);
			if (fixed < 0)
				fixed = 0;

			width -= fixed;
		}

		if (max_width >= 0 && width > max_width) width = max_width;
		if (min_width >  0 && width < min_width) width = min_width;

	} else {
		if (max_width >= 0 && width > max_width) width = max_width;
		if (min_width >  0 && width < min_width) width = min_width;
	}

	box->width = width;
	box->height = height;

	if (margin[TOP] == AUTO)
		margin[TOP] = 0;
	if (margin[BOTTOM] == AUTO)
		margin[BOTTOM] = 0;
}


/**
 * Layout the contents of a float or inline block.
 *
 * \param  b	  float or inline block box
 * \param  width  available width
 * \param  content  memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
static bool layout_float(struct box *b, int width, html_content *content)
{
	assert(b->type == BOX_TABLE ||
	       b->type == BOX_BLOCK ||
	       b->type == BOX_INLINE_BLOCK ||
	       b->type == BOX_FLEX ||
	       b->type == BOX_INLINE_FLEX);
	layout_float_find_dimensions(&content->unit_len_ctx, width, b->style, b);
	if (b->type == BOX_TABLE || b->type == BOX_INLINE_FLEX) {
		if (b->type == BOX_TABLE) {
			if (!layout_table(b, width, content))
				return false;
		} else {
			if (!layout_flex(b, width, AUTO, content))
				return false;
		}
		if (b->margin[LEFT] == AUTO)
			b->margin[LEFT] = 0;
		if (b->margin[RIGHT] == AUTO)
			b->margin[RIGHT] = 0;
		if (b->margin[TOP] == AUTO)
			b->margin[TOP] = 0;
		if (b->margin[BOTTOM] == AUTO)
			b->margin[BOTTOM] = 0;
	} else {
		return layout_block_context(b, -1, content);
	}
	return true;
}


/**
 * Position a float in the first available space.
 *
 * \param  c	  float box to position
 * \param  width  available width
 * \param  cx	  x coordinate relative to cont to place float right of
 * \param  y	  y coordinate relative to cont to place float below
 * \param  cont	  ancestor box which defines horizontal space, for floats
 */
static void
place_float_below(struct box *c, int width, int cx, int y, struct box *cont)
{
	int x0, x1, yy;
	struct box *left;
	struct box *right;

	yy = y > cont->cached_place_below_level ?
			y : cont->cached_place_below_level;

	NSLOG(layout, DEBUG,
	      "c %p, width %i, cx %i, y %i, cont %p", c,
	      width, cx, y, cont);

	do {
		y = yy;
		x0 = cx;
		x1 = cx + width;
		find_sides(cont->float_children, y, y + c->height, &x0, &x1,
				&left, &right);
		if (left != 0 && right != 0) {
			yy = (left->y + left->height <
					right->y + right->height ?
					left->y + left->height :
					right->y + right->height);
		} else if (left == 0 && right != 0) {
			yy = right->y + right->height;
		} else if (left != 0 && right == 0) {
			yy = left->y + left->height;
		}
	} while ((left != 0 || right != 0) && (c->width > x1 - x0));

	if (c->type == BOX_FLOAT_LEFT) {
		c->x = x0;
	} else {
		c->x = x1 - c->width;
	}
	c->y = y;
	cont->cached_place_below_level = y;
}


/**
 * Calculate line height from a style.
 */
static int line_height(
		const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style)
{
	enum css_line_height_e lhtype;
	css_fixed lhvalue = 0;
	css_unit lhunit = CSS_UNIT_PX;
	css_fixed line_height;

	assert(style);

	lhtype = css_computed_line_height(style, &lhvalue, &lhunit);
	if (lhtype == CSS_LINE_HEIGHT_NORMAL) {
		/* Normal => use a constant of 1.3 * font-size */
		lhvalue = FLTTOFIX(1.3);
		lhtype = CSS_LINE_HEIGHT_NUMBER;
	}

	if (lhtype == CSS_LINE_HEIGHT_NUMBER ||
			lhunit == CSS_UNIT_PCT) {
		line_height = css_unit_len2device_px(style, unit_len_ctx,
				lhvalue, CSS_UNIT_EM);

		if (lhtype != CSS_LINE_HEIGHT_NUMBER)
			line_height = FDIV(line_height, F_100);
	} else {
		assert(lhunit != CSS_UNIT_PCT);

		line_height = css_unit_len2device_px(style, unit_len_ctx,
				lhvalue, lhunit);
	}

	return FIXTOINT(line_height);
}



/**
 * Where an inline-block's baseline is, from the top of its margin box: that
 * of its last line box, or its bottom margin edge when it has none or does
 * not show what overflows (CSS 2.1 10.8.1).
 */
static int layout_block_baseline(const struct box *box, int *baseline);

static int layout_inline_block_baseline(const struct box *d)
{
	int above = d->margin[TOP] + d->border[TOP].width;
	int r;

	if (d->style != NULL &&
			box_overflow_y(d) ==
					CSS_OVERFLOW_VISIBLE &&
			d->object == NULL && d->gadget == NULL &&
			layout_block_baseline(d, &r))
		return above + r;
	return above + d->padding[TOP] + d->height + d->padding[BOTTOM] +
			d->border[BOTTOM].width + d->margin[BOTTOM];
}

/* the baseline of a block's last line, from its padding box's top */
static int layout_block_baseline(const struct box *box, int *baseline)
{
	const struct box *c;

	for (c = box->last; c != NULL; c = c->prev) {
		int r;

		if (c->type == BOX_INLINE_CONTAINER) {
			if (c->children == NULL)
				continue;
			*baseline = c->y + c->line_baseline;
			return true;
		}
		if (c->type != BOX_BLOCK || c->style == NULL ||
				css_computed_position(c->style) ==
						CSS_POSITION_ABSOLUTE ||
				css_computed_position(c->style) ==
						CSS_POSITION_FIXED ||
				box_overflow_y(c) !=
						CSS_OVERFLOW_VISIBLE)
			continue;
		if (layout_block_baseline(c, &r)) {
			*baseline = c->y + r;
			return true;
		}
	}
	return false;
}

/**
 * How far vertical-align moves a box's baseline up from its parent's
 * (CSS 2.1 10.8.1), but for top and bottom, which the line box places.
 *
 * \param above  the box's height above its own baseline
 * \param below  its height below its baseline
 * \param pa     the ascent of the parent's font
 * \param pd     the descent of the parent's font
 */
static int layout_vertical_shift(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, int above, int below,
		int pa, int pd)
{
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	switch (css_computed_vertical_align(style, &value, &unit)) {
	case CSS_VERTICAL_ALIGN_SET:
		if (unit == CSS_UNIT_PCT)
			return FPCT_OF_INT_TOINT(value,
					line_height(unit_len_ctx, style));
		return FIXTOINT(css_unit_len2device_px(style, unit_len_ctx,
				value, unit));
	case CSS_VERTICAL_ALIGN_SUB:
		/* below by the parent font's descent */
		return -pd;
	case CSS_VERTICAL_ALIGN_SUPER:
		/* up by a third of the parent's em (its ascent and descent) */
		return (pa + pd) / 3;
	case CSS_VERTICAL_ALIGN_TEXT_TOP:
		/* the top at the top of the parent's font */
		return pa - above;
	case CSS_VERTICAL_ALIGN_TEXT_BOTTOM:
		/* the bottom at the bottom of the parent's font */
		return below - pd;
	case CSS_VERTICAL_ALIGN_MIDDLE:
		/* the middle half the parent's x-height above the baseline;
		 * the font tells no x-height: half its ascent */
		return pa / 4 + (below - above) / 2;
	default:
		return 0;
	}
}

static bool layout_vertical_top_or_bottom(const css_computed_style *style,
		bool *top)
{
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	switch (css_computed_vertical_align(style, &value, &unit)) {
	case CSS_VERTICAL_ALIGN_TOP:
		*top = true;
		return true;
	case CSS_VERTICAL_ALIGN_BOTTOM:
		*top = false;
		return true;
	default:
		return false;
	}
}

/**
 * Place the boxes of a line on their baselines and make the line box as
 * high as they reach (CSS 2.1 10.8).
 *
 * Each box has a height above its baseline and below it: text and inline
 * boxes their font's ascent and descent and the half-leading of their
 * line-height, inline-blocks and replaced boxes their margin box. Inline
 * boxes move what is in them with them. The strut, of the block's font and
 * line-height, starts the line.
 *
 * \param first   first box of the line
 * \param end     box after its last
 * \param y       top of the line
 * \param height  height of the line so far (floats it was moved below)
 * \param strut   whether the line has a strut
 * \return the height of the line box
 */
static int layout_line_align(struct box *first, struct box *end, int y,
		int height, bool strut, html_content *content)
{
	enum { DEPTH = 32 };	/* safety: inlines deeper move no further */
	const css_unit_ctx *unit_len_ctx = &content->unit_len_ctx;
	const struct gui_layout_table *font_func = content->font_func;
	const css_computed_style *block = first->parent->parent->style;
	const css_computed_style *parent[DEPTH];
	int shift[DEPTH];
	int depth = 0;
	int top = 0, bottom = 0;	/* of the line, from the baseline */
	int tallest = 0;	/* of those at the line's top or bottom, for
				 * which it grows once the others made it */
	int pa, pd;
	plot_font_style_t fstyle;
	struct box *d;
	int pass;

	font_plot_style_from_css(unit_len_ctx, block, &fstyle);
	html_font_metrics(font_func, &fstyle, &pa, &pd);
	if (strut) {
		int l = line_height(unit_len_ctx, block);
		int half = (l - (pa + pd)) / 2;

		top = -(pa + half);
		bottom = l - (pa + half);
	}
	parent[0] = block;
	shift[0] = 0;

	/* pass 0: each box's baseline (kept in y for now, from the line's
	 * baseline) and the line's extent; pass 1: the top and bottom ones
	 * and the boxes' places */
	for (pass = 0; pass < 2; pass++) {
		depth = 0;
		if (pass == 1 && tallest > bottom - top)
			bottom = top + tallest;
		for (d = first; d != end; d = d->next) {
			const css_computed_style *ps = parent[depth];
			int above, below, base;
			bool at_top;

			if (lh__box_is_float_box(d) || d->style == NULL)
				continue;
			if (lh__box_is_off_line(d))
				continue;

			font_plot_style_from_css(unit_len_ctx, ps, &fstyle);
			html_font_metrics(font_func, &fstyle, &pa, &pd);

			if (d->type == BOX_INLINE_BLOCK ||
					d->type == BOX_INLINE_FLEX ||
					(d->type == BOX_INLINE &&
					 lh__box_is_replace(d))) {
				int h = d->margin[TOP] + d->border[TOP].width +
						d->padding[TOP] + d->height +
						d->padding[BOTTOM] +
						d->border[BOTTOM].width +
						d->margin[BOTTOM];

				above = d->type == BOX_INLINE ? h :
						layout_inline_block_baseline(d);
				below = h - above;
				if (pass == 0) {
					base = shift[depth] -
						layout_vertical_shift(
							unit_len_ctx, d->style,
							above, below, pa, pd);
					if (layout_vertical_top_or_bottom(
							d->style, &at_top)) {
						tallest = max(tallest,
								above + below);
						d->y = INT_MIN;
						continue;
					}
					d->y = base;
					if (base - above < top)
						top = base - above;
					if (base + below > bottom)
						bottom = base + below;
				} else {
					if (d->y == INT_MIN)
						d->y = layout_vertical_top_or_bottom(
							d->style, &at_top) &&
							at_top ? top + above :
							bottom - below;
					base = d->y;
					d->y = y + base - above - top +
							d->margin[TOP] +
							d->border[TOP].width;
				}
				continue;
			}

			/* text, inline boxes and their ends, br */
			{
				int a, ds, l, own = shift[depth];

				font_plot_style_from_css(unit_len_ctx,
						d->style, &fstyle);
				html_font_metrics(font_func, &fstyle, &a, &ds);
				l = line_height(unit_len_ctx, d->style);

				if (d->type == BOX_INLINE &&
						d->inline_end != NULL) {
					/* an inline box: its vertical-align
					 * moves it and what is in it; text
					 * shares its style */
					own -= layout_vertical_shift(
							unit_len_ctx, d->style,
							a, ds, pa, pd);
					if (depth + 1 < DEPTH) {
						depth++;
						parent[depth] = d->style;
						shift[depth] = own;
					}
				} else if (d->type == BOX_INLINE_END &&
						depth > 0) {
					/* placed as the inline it ends */
					depth--;
				}

				if (pass == 0) {
					int half = (l - (a + ds)) / 2;

					if (own - (a + half) < top)
						top = own - (a + half);
					if (own + l - (a + half) > bottom)
						bottom = own + l - (a + half);
					continue;
				}

				if (d->type == BOX_TEXT || d->type == BOX_BR) {
					/* as tall as its line-height, its
					 * baseline html_font_baseline() */
					d->height = l;
					d->y = y + own - top -
						html_font_baseline(font_func,
							&fstyle, l);
				} else {
					/* an inline box's content area is its
					 * font's ascent and descent */
					d->height = a + ds;
					d->y = y + own - top - a -
							d->padding[TOP];
				}
			}
		}
	}

	/* y is from the top of the inline container */
	first->parent->line_baseline = y - top;
	if (height < bottom - top)
		height = bottom - top;
	return height;
}

/**
 * Position a line of boxes in inline formatting context.
 *
 * \param  first   box at start of line
 * \param  width   available width on input, updated with actual width on output
 *                 (may be incorrect if the line gets split?)
 * \param  y	   coordinate of top of line, updated on exit to bottom
 * \param  cx	   coordinate of left of line relative to cont
 * \param  cy	   coordinate of top of line relative to cont
 * \param  cont	   ancestor box which defines horizontal space, for floats
 * \param  indent  apply any first-line indent
 * \param  has_text_children  at least one TEXT in the inline_container
 * \param  next_box  updated to first box for next line, or 0 at end
 * \param  content  memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
static bool
layout_line(struct box *first,
	    int *width,
	    int *y,
	    int cx,
	    int cy,
	    struct box *cont,
	    bool indent,
	    bool has_text_children,
	    html_content *content,
	    struct box **next_box)
{
	int height, used_height;
	int x0 = 0;
	int x1 = *width;
	int x, h, x_previous;
	int fy = cy;
	struct box *left;
	struct box *right;
	struct box *b;
	struct box *split_box = 0;
	struct box *d;
	struct box *br_box = 0;
	bool move_y = false;
	bool place_below = false;
	int space_before = 0, space_after = 0;
	const struct box *whole = NULL;	/* see line_goes_on() */
	bool beside;
	unsigned int inline_count = 0;
	unsigned int i;
	const struct gui_layout_table *font_func = content->font_func;
	plot_font_style_t fstyle;

	NSLOG(layout, DEBUG,
	      "first %p, first->text '%.*s', width %i, y %i, cx %i, cy %i",
	      first,
	      (int)first->length,
	      first->text,
	      *width,
	      *y,
	      cx,
	      cy);

	/* find sides at top of line */
	x0 += cx;
	x1 += cx;
	find_sides(cont->float_children, cy, cy, &x0, &x1, &left, &right);
	x0 -= cx;
	x1 -= cx;


	if (indent)
		x0 += layout_text_indent(&content->unit_len_ctx,
				first->parent->parent->style, *width);

	if (x1 < x0)
		x1 = x0;

	/* get minimum line height from containing block.
	 * this is the line-height if there are text children and also in the
	 * case of an initially empty text input */
	if (has_text_children || first->parent->parent->gadget)
		used_height = height = line_height(&content->unit_len_ctx,
				first->parent->parent->style);
	else
		/* inline containers with no text are usually for layout and
		 * look better with no minimum line-height */
		used_height = height = 0;

	/* pass 1: find height of line assuming sides at top of line: loop
	 * body executed at least once
	 * keep in sync with the loop in layout_minmax_line() */

	NSLOG(layout, DEBUG,  "x0 %i, x1 %i, x1 - x0 %i", x0, x1, x1 - x0);


	for (x = 0, b = first; b != 0 && (x <= x1 - x0 || line_goes_on(first, b,
			left != NULL || right != NULL, &whole));
			b = b->next) {
		int min_width, max_width, min_height, max_height;

		assert(lh__box_is_inline_content(b));

		NSLOG(layout, DEBUG,  "pass 1: b %p, x %i", b, x);

		if (b->flags & HYPHENATED)
			unhyphenate(b);

		if (b->type == BOX_BR)
			break;

		if (lh__box_is_float_box(b))
			continue;
		if (lh__box_is_off_line(b))
			continue;

		assert(b->style != NULL);
		font_plot_style_from_css(&content->unit_len_ctx, b->style, &fstyle);

		x += space_after;

		if (b->type == BOX_INLINE_BLOCK ||
		    b->type == BOX_INLINE_FLEX) {
			if (b->max_width != UNKNOWN_WIDTH)
				if (!layout_float(b, *width, content))
					return false;
			h = b->border[TOP].width + b->padding[TOP] + b->height +
					b->padding[BOTTOM] +
					b->border[BOTTOM].width;
			if (height < h)
				height = h;
			x += b->margin[LEFT] + b->border[LEFT].width +
					b->padding[LEFT] + b->width +
					b->padding[RIGHT] +
					b->border[RIGHT].width +
					b->margin[RIGHT];
			space_after = space_beside(b, content);
			continue;
		}

		if (b->type == BOX_INLINE) {
			/* calculate borders, margins, and padding */
			layout_find_dimensions(&content->unit_len_ctx,
					*width, -1, b, b->style, 0, 0, 0, 0,
					0, 0, b->margin, b->padding, b->border);
			for (i = 0; i != 4; i++)
				if (b->margin[i] == AUTO)
					b->margin[i] = 0;
			x += b->margin[LEFT] + b->border[LEFT].width +
					b->padding[LEFT];
			if (b->inline_end) {
				b->inline_end->margin[RIGHT] = b->margin[RIGHT];
				b->inline_end->padding[RIGHT] =
						b->padding[RIGHT];
				b->inline_end->border[RIGHT] =
						b->border[RIGHT];
			} else {
				x += b->padding[RIGHT] +
						b->border[RIGHT].width +
						b->margin[RIGHT];
			}
		} else if (b->type == BOX_INLINE_END) {
			b->width = 0;
			if (b->space == UNKNOWN_WIDTH) {
				font_func->width(&fstyle, " ", 1, &b->space);
				/** \todo handle errors */
			}
			space_after = b->space;

			x += b->padding[RIGHT] + b->border[RIGHT].width +
					b->margin[RIGHT];
			continue;
		}

		if (lh__box_is_replace(b) == false) {
			/* inline non-replaced, 10.3.1 and 10.6.1 */
			b->height = line_height(&content->unit_len_ctx,
					b->style ? b->style :
					b->parent->parent->style);
			if (height < b->height)
				height = b->height;

			if (!b->text) {
				b->width = 0;
				space_after = 0;
				continue;
			}

			if (b->width == UNKNOWN_WIDTH) {
				/** \todo handle errors */

				/* If it's a select element, we must use the
				 * width of the widest option text */
				if (b->parent->parent->gadget &&
						b->parent->parent->gadget->type
						== GADGET_SELECT) {
					int opt_maxwidth = 0;
					struct form_option *o;

					for (o = b->parent->parent->gadget->
							data.select.items; o;
							o = o->next) {
						int opt_width;
						font_func->width(&fstyle,
								o->text,
								strlen(o->text),
								&opt_width);

						if (opt_maxwidth < opt_width)
							opt_maxwidth =opt_width;
					}
					b->width = opt_maxwidth;
					if (nsoption_bool(core_select_menu))
						b->width += SCROLLBAR_WIDTH;
				} else {
					font_func->width(&fstyle, b->text,
							b->length, &b->width);
					b->flags |= MEASURED;
				}
			}

			/* If the current text has not been measured (i.e. its
			 * width was estimated after splitting), and it fits on
			 * the line, measure it properly, so next box is placed
			 * correctly. */
			if (b->text && (x + b->width < x1 - x0) &&
					!(b->flags & MEASURED) &&
					b->next) {
				font_func->width(&fstyle, b->text,
						 b->length, &b->width);
				b->flags |= MEASURED;
			}

			x += b->width;
			if (b->space == UNKNOWN_WIDTH) {
				font_func->width(&fstyle, " ", 1, &b->space);
				/** \todo handle errors */
			}
			space_after = b->space;
			continue;
		}

		/* inline replaced, 10.3.2 and 10.6.2 */
		assert(b->style);

		layout_find_dimensions(&content->unit_len_ctx,
				*width, -1, b, b->style,
				&b->width, &b->height,
				&max_width, &min_width,
				&max_height, &min_height,
				NULL, NULL, NULL);

		if (b->object && !(b->flags & REPLACE_DIM)) {
			layout_get_object_dimensions(&content->unit_len_ctx,
					b, &b->width, &b->height,
					min_width, max_width,
					min_height, max_height);
		} else if (b->flags & IFRAME) {
			/* TODO: should we look at the content dimensions? */
			if (b->width == AUTO)
				b->width = 400;
			if (b->height == AUTO)
				b->height = 300;

			/* We reformat the iframe browser window to new
			 * dimensions in pass 2 */
		} else {
			/* form control with no object */
			if (b->width == AUTO)
				b->width = FIXTOINT(css_unit_len2device_px(
						b->style,
						&content->unit_len_ctx, INTTOFIX(1),
						CSS_UNIT_EM));
			if (b->height == AUTO)
				b->height = FIXTOINT(css_unit_len2device_px(
						b->style,
						&content->unit_len_ctx, INTTOFIX(1),
						CSS_UNIT_EM));
		}

		/* Reformat object to new box size */
		if (b->object && content_can_reformat(b->object) &&
				b->width !=
				content_get_available_width(b->object)) {
			css_fixed value = 0;
			css_unit unit = CSS_UNIT_PX;
			enum css_height_e htype = css_computed_height(b->style,
					&value, &unit);

			content_reformat(b->object, false, b->width, b->height);

			/* a document scales to no ratio of its own */
			if (htype == CSS_HEIGHT_AUTO && b->height <= 0 &&
					!html_object_is_document(b->object))
				b->height = content_get_height(b->object);
		}

		if (height < b->height)
			height = b->height;

		x += b->width;

		/* Replaced inline with inline_end: box_construct leaves
		 * fallback children (e.g. "ERROR" text) in the box tree
		 * even when the object loaded.  The right MBP was already
		 * copied to the inline_end by the BOX_INLINE handler above.
		 * Add it to x now and jump to the inline_end so the fallback
		 * children are not measured as line content. */
		if (b->inline_end) {
			x += b->inline_end->padding[RIGHT] +
					b->inline_end->border[RIGHT].width +
					b->inline_end->margin[RIGHT];
			b = b->inline_end;
		}
		space_after = space_beside(b, content);
	}

	/* the same for the boxes that are placed as for those measured */
	beside = left != NULL || right != NULL;

	/* find new sides using this height */
	x0 = cx;
	x1 = cx + *width;
	find_sides(cont->float_children, cy, cy + height, &x0, &x1,
			&left, &right);
	x0 -= cx;
	x1 -= cx;


	if (indent)
		x0 += layout_text_indent(&content->unit_len_ctx,
				first->parent->parent->style, *width);

	if (x1 < x0)
		x1 = x0;

	space_after = space_before = 0;

	/* pass 2: place boxes in line: loop body executed at least once */

	NSLOG(layout, DEBUG,  "x0 %i, x1 %i, x1 - x0 %i", x0, x1, x1 - x0);

	whole = NULL;
	for (x = x_previous = 0, b = first; b && (x <= x1 - x0 ||
			line_goes_on(first, b, beside, &whole)); b = b->next) {

		NSLOG(layout, DEBUG,  "pass 2: b %p, x %i", b, x);

		if (lh__box_is_off_line(b)) {
			b->x = x + space_after;

		} else if (lh__box_is_inline_flow(b)) {
			assert(b->width != UNKNOWN_WIDTH);

			x_previous = x;
			x += space_after;
			b->x = x;

			if ((b->type == BOX_INLINE && !b->inline_end) ||
					b->type == BOX_INLINE_BLOCK ||
					b->type == BOX_INLINE_FLEX) {
				b->x += b->margin[LEFT] + b->border[LEFT].width;
				x = b->x + b->padding[LEFT] + b->width +
						b->padding[RIGHT] +
						b->border[RIGHT].width +
						b->margin[RIGHT];
			} else if (b->type == BOX_INLINE) {
				b->x += b->margin[LEFT] + b->border[LEFT].width;
				x = b->x + b->padding[LEFT] + b->width;
				/* Replaced inline with inline_end: add right MBP and
				 * skip fallback children (same reason as pass 1).
				 * The inline_end is placed as below: its place says
				 * where the right padding and border are painted,
				 * and it may be from a layout before the object
				 * came. */
				if (lh__box_is_replace(b) && b->inline_end) {
					struct box *end = b->inline_end;

					end->x = x;
					end->width = 0;
					end->height = b->height;
					x += end->padding[RIGHT] +
							end->border[RIGHT].width +
							end->margin[RIGHT];
					b = end;
				}
			} else if (b->type == BOX_INLINE_END) {
				b->height = b->inline_end->height;
				x += b->padding[RIGHT] +
						b->border[RIGHT].width +
						b->margin[RIGHT];
			} else {
				x += b->width;
			}

			space_before = space_after;
			space_after = b->text || b->type != BOX_INLINE ||
					lh__box_is_replace(b) ?
					space_beside(b, content) : 0;
			split_box = b;
			move_y = true;
			inline_count++;
		} else if (b->type == BOX_BR) {
			b->x = x;
			b->width = 0;
			br_box = b;
			b = b->next;
			split_box = 0;
			move_y = true;
			break;

		} else {
			/* float */
			NSLOG(layout, DEBUG,  "float %p", b);

			d = b->children;
			d->float_children = 0;
			d->cached_place_below_level = 0;
			b->float_container = d->float_container = cont;

			if (!layout_float(d, *width, content))
				return false;

			NSLOG(layout, DEBUG,
			      "%p : %d %d",
			      d,
			      d->margin[TOP],
			      d->border[TOP].width);

			d->x = d->margin[LEFT] + d->border[LEFT].width;
			d->y = d->margin[TOP] + d->border[TOP].width;
			b->width = d->margin[LEFT] + d->border[LEFT].width +
					d->padding[LEFT] + d->width +
					d->padding[RIGHT] +
					d->border[RIGHT].width +
					d->margin[RIGHT];
			b->height = d->margin[TOP] + d->border[TOP].width +
					d->padding[TOP] + d->height +
					d->padding[BOTTOM] +
					d->border[BOTTOM].width +
					d->margin[BOTTOM];

			if (b->width > (x1 - x0) - x)
				place_below = true;
			if (d->style && (css_computed_clear(d->style) ==
						CSS_CLEAR_NONE ||
					(css_computed_clear(d->style) ==
						CSS_CLEAR_LEFT && left == 0) ||
					(css_computed_clear(d->style) ==
						CSS_CLEAR_RIGHT &&
						right == 0) ||
					(css_computed_clear(d->style) ==
						CSS_CLEAR_BOTH &&
						left == 0 && right == 0)) &&
					(!place_below ||
					(left == 0 && right == 0 && x == 0)) &&
					cy >= cont->clear_level &&
					cy >= cont->cached_place_below_level) {
				/* + not cleared or,
				 *   cleared and there are no floats to clear
				 * + fits without needing to be placed below or,
				 *   this line is empty with no floats
				 * + current y, cy, is below the clear level
				 *
				 * Float affects current line */
				if (b->type == BOX_FLOAT_LEFT) {
					b->x = cx + x0;
					if (b->width > 0)
						x0 += b->width;
					left = b;
				} else {
					b->x = cx + x1 - b->width;
					if (b->width > 0)
						x1 -= b->width;
					right = b;
				}
				b->y = cy;
			} else {
				/* cleared or doesn't fit on line */
				/* place below into next available space */
				int fcy = (cy > cont->clear_level) ? cy :
						cont->clear_level;
				fcy = (fcy > cont->cached_place_below_level) ?
						fcy :
						cont->cached_place_below_level;
				fy = (fy > fcy) ? fy : fcy;
				fy = (fy == cy) ? fy + height : fy;

				place_float_below(b, *width, cx, fy, cont);
				fy = b->y;
				if (d->style && (
						(css_computed_clear(d->style) ==
						CSS_CLEAR_LEFT && left != 0) ||
						(css_computed_clear(d->style) ==
						CSS_CLEAR_RIGHT &&
						right != 0) ||
						(css_computed_clear(d->style) ==
						CSS_CLEAR_BOTH &&
						(left != 0 || right != 0)))) {
					/* to be cleared below existing
					 * floats */
					if (b->type == BOX_FLOAT_LEFT)
						b->x = cx;
					else
						b->x = cx + *width - b->width;

					fcy = layout_clear(cont->float_children,
						css_computed_clear(d->style));
					if (fcy > cont->clear_level)
						cont->clear_level = fcy;
					if (b->y < fcy)
						b->y = fcy;
				}
				if (b->type == BOX_FLOAT_LEFT)
					left = b;
				else
					right = b;
			}
			add_float_to_container(cont, b);

			split_box = 0;
		}
	}

	if (x1 - x0 < x && split_box && split_box->type == BOX_INLINE_END) {
		/* What is right of an inline's contents stays beside them, and
		 * so does what is beside that */
		struct line_break before = { BREAK_NONE, NULL, 0 };

		if (b != NULL && !lh__box_is_float_box(b))
			before = find_break(first, b, first);
		if (b == NULL || (before.where == BREAK_BEFORE &&
				before.box == b)) {
			/* the line cannot end after it either: it is over */
			struct line_break sooner = find_break(first,
					split_box, first);

			if (sooner.where != BREAK_NONE &&
					sooner.where != BREAK_FLOAT)
				before = sooner;
			else if (b == NULL)
				before = sooner;
		}
		if ((left != NULL || right != NULL) &&
				(before.where == BREAK_NONE ||
				before.where == BREAK_FLOAT) &&
				x1 - x0 < x) {
			if (before.where == BREAK_FLOAT &&
					before.box != first) {
				/* what is after the float leaves it */
				before.where = BREAK_BEFORE;
			} else if (before.where == BREAK_NONE) {
				/* below the float there is more room */
				int below = 0;

				/* but not with a float of this line, which
				 * would be placed a second time */
				for (d = first; d != b &&
						!lh__box_is_float_box(d);
						d = d->next)
					;
				if (d == b) {
					if (left != NULL)
						below = left->y + left->height -
								cy + 1;
					if (right != NULL && below < right->y +
							right->height - cy + 1)
						below = right->y +
								right->height -
								cy + 1;
					used_height = below < 0 ? 0 : below;
					b = first;
				}
			}
		}
		if (before.where == BREAK_WITHIN ||
				(before.where == BREAK_BEFORE &&
				before.box != b)) {
			if (!line_cut(first, &before, &x, content))
				return false;
			b = before.box;
		}
		move_y = true;
	} else if (x1 - x0 < x && split_box) {
		/* the last box went over the end */
		size_t split = 0;
		int w, hyphen = 0;
		struct line_break before = { BREAK_NONE, NULL, 0 };
		bool no_wrap = css_computed_white_space(
				split_box->style) == CSS_WHITE_SPACE_NOWRAP ||
				css_computed_white_space(
				split_box->style) == CSS_WHITE_SPACE_PRE;

		x = x_previous;

		if (!no_wrap &&
		    (split_box->type == BOX_INLINE ||
		     split_box->type == BOX_TEXT) &&
		    !split_box->object &&
		    !(split_box->flags & REPLACE_DIM) &&
		    !(split_box->flags & IFRAME) &&
		    !split_box->gadget && split_box->text) {

			font_plot_style_from_css(&content->unit_len_ctx,
					split_box->style, &fstyle);
			split_text(content, &fstyle, split_box->text,
					split_box->length,
					x1 - x0 - x - space_before,
					&split, &w, &hyphen);
		}

		/* split == 0 implies that text can't be split */

		if (split == 0)
			w = split_box->width;


		NSLOG(layout, DEBUG,
		      "splitting: split_box %p \"%.*s\", spilt %"PRIsizet
		      ", w %i, left %p, right %p, inline_count %u",
		      split_box,
		      (int)split_box->length,
		      split_box->text,
		      split,
		      w,
		      left,
		      right,
		      inline_count);

		if (split == 0 || x1 - x0 < x + space_before + w + hyphen) {
			before = find_break(first, split_box,
					first);
			if (before.where == BREAK_NONE) {
				/* all from the first on stays together */
				inline_count = 1;
				if (left || right)
					split_box = before.box;
			}
		}

		if ((split == 0 || x1 - x0 < x + space_before + w + hyphen) &&
				!left && !right && inline_count == 1) {
			/* first word of box doesn't fit, but no floats and
			 * first box on line so force in */
			if (split == 0 || split == split_box->length) {
				/* only one word in this box, or not text
				 * or white-space:nowrap */
				b = split_box->next;
			} else {
				/* cut off first word for this line */
				if (!layout_text_box_split(content, &fstyle,
						split_box, split, w))
					return false;
				b = split_box->next;
			}
			x += space_before + w;

			NSLOG(layout, DEBUG,  "forcing");

		} else if ((split == 0 || x1 - x0 < x + space_before + w + hyphen) &&
				inline_count == 1) {
			/* first word of first box doesn't fit, but a float is
			 * taking some of the width so move below it */
			assert(left || right);
			used_height = 0;
			if (left) {

				NSLOG(layout, DEBUG,
				      "cy %i, left->y %i, left->height %i",
				      cy,
				      left->y,
				      left->height);

				used_height = left->y + left->height - cy + 1;

				NSLOG(layout, DEBUG,  "used_height %i",
				      used_height);

			}
			if (right && used_height <
					right->y + right->height - cy + 1)
				used_height = right->y + right->height - cy + 1;

			if (used_height < 0)
				used_height = 0;

			b = split_box;

			NSLOG(layout, DEBUG,  "moving below float");

		} else if (split == 0 || x1 - x0 < x + space_before + w + hyphen) {
			/* first word of box doesn't fit so leave box for next
			 * line, and what is beside it without a space */
			if (before.where == BREAK_FLOAT) {
				b = split_box;
			} else {
				if (!line_cut(first, &before, &x, content))
					return false;
				b = before.box;
			}

			NSLOG(layout, DEBUG,  "leaving for next line");

		} else {
			/* fit as many words as possible */
			assert(split != 0);

			NSLOG(layout, DEBUG,
			      "'%.*s' %i %"PRIsizet" %i",
			      (int)split_box->length, split_box->text,
			      x1 - x0, split, w);

			if (split != split_box->length) {
				if (!layout_text_box_split(content, &fstyle,
						split_box, split, w))
					return false;
				b = split_box->next;
			}
			x += space_before + w;

			NSLOG(layout, DEBUG,  "fitting words");

		}
		move_y = true;
	}

	/* a <br> after a word that is too wide ends its line, not one more */
	if (b != NULL && b->type == BOX_BR && br_box == NULL && b != first) {
		b->x = x;
		b->width = 0;
		br_box = b;
		b = b->next;
		move_y = true;
	}

	if (b != NULL && br_box == NULL)
		hyphenate(first, b, &x, content);

	/* set positions */
	switch (css_computed_text_align(first->parent->parent->style)) {
	case CSS_TEXT_ALIGN_RIGHT:
	case CSS_TEXT_ALIGN_LIBCSS_RIGHT:
		x0 = x1 - x;
		break;
	case CSS_TEXT_ALIGN_CENTER:
	case CSS_TEXT_ALIGN_LIBCSS_CENTER:
		x0 = (x0 + (x1 - x)) / 2;
		break;
	case CSS_TEXT_ALIGN_LEFT:
	case CSS_TEXT_ALIGN_LIBCSS_LEFT:
	case CSS_TEXT_ALIGN_JUSTIFY:
		/* leave on left */
		break;
	case CSS_TEXT_ALIGN_DEFAULT:
		/* None; consider text direction */
		switch (css_computed_direction(first->parent->parent->style)) {
		case CSS_DIRECTION_LTR:
			/* leave on left */
			break;
		case CSS_DIRECTION_RTL:
			x0 = x1 - x;
			break;
		}
		break;
	}

	for (d = first; d != b; d = d->next) {
		d->flags &= ~NEW_LINE;

		if (lh__box_is_off_line(d)) {
			/* positioned inline-blocks:
			 * set static position (x,y) only, rest of positioning
			 * is handled later */
			d->x += x0;
			d->y = *y;
			continue;
		} else if ((d->type == BOX_INLINE &&
				lh__box_is_replace(d) == false) ||
				d->type == BOX_BR ||
				d->type == BOX_TEXT ||
				d->type == BOX_INLINE_END) {
			/* regular (non-replaced) inlines */
			d->x += x0;
			d->y = *y - d->padding[TOP];

			if (d->type == BOX_TEXT && d->height > used_height) {
				/* text */
				used_height = d->height;
			}
		} else if (d->type == BOX_INLINE ||
				d->type == BOX_INLINE_BLOCK ||
				d->type == BOX_INLINE_FLEX) {
			/* replaced inlines and inline-blocks */
			d->x += x0;
			d->y = *y + d->border[TOP].width + d->margin[TOP];
			h = d->margin[TOP] + d->border[TOP].width +
					d->padding[TOP] + d->height +
					d->padding[BOTTOM] +
					d->border[BOTTOM].width +
					d->margin[BOTTOM];
			if (used_height < h)
				used_height = h;
		}
	}

	first->flags |= NEW_LINE;

	assert(b != first || (move_y && 0 < used_height && (left || right)));

	/* vertical alignment: the line box (CSS 2.1 10.8) */
	if (b != first)
		used_height = layout_line_align(first, b, *y, used_height,
				has_text_children ||
				first->parent->parent->gadget != NULL,
				content);

	/* handle clearance for br */
	if (br_box && css_computed_clear(br_box->style) != CSS_CLEAR_NONE) {
		int clear_y = layout_clear(cont->float_children,
				css_computed_clear(br_box->style));
		if (used_height < clear_y - cy)
			used_height = clear_y - cy;
	}

	if (move_y)
		*y += used_height;
	*next_box = b;
	*width = x; /* return actual width */
	return true;
}


/**
 * Blocks that margins collapse through, and how far down each is
 *
 * The margins are applied below such a block, but its own place is where it were
 * if it had a border: after the margins above it and its own (CSS 2.1 8.3.1).
 * It shows by what is positioned in it. It is moved there once all is laid out,
 * as those after it are placed by where it was.
 */
struct shifts {
	struct shift {
		struct box *box;
		int down;	/**< From where the margins began */
	} *shift;
	size_t n, size;
	const struct box *open;	/**< Of the last: we are in it, and no margin
				 * was applied there */
};

/** \param down  The margins above, with that of the box */
static void shifts_add(struct shifts *s, struct box *box, int down)
{
	if (s->open != NULL) {
		/* It stays in the corner of the one it is in, down which its
		 * margins go too */
		s->shift[s->n - 1].down = down;
		return;
	}
	if (down == 0 && box->children == NULL)
		return;
	if (s->n == s->size) {
		size_t size = s->size * 2 + 8;
		struct shift *more = realloc(s->shift, size * sizeof(*more));

		if (more == NULL)
			return;
		s->shift = more;
		s->size = size;
	}
	s->shift[s->n].box = box;
	s->shift[s->n++].down = down;
	s->open = box;
}

/** A box ends, whose bottom margin goes on */
static void shifts_leave(struct shifts *s, const struct box *box, int down)
{
	if (box == s->open)
		s->open = NULL;
	else if (s->open != NULL)
		s->shift[s->n - 1].down = down;
}

/** A margin is applied to a box: what it is in moved by that */
static void shifts_end(struct shifts *s)
{
	if (s->open != NULL)
		s->shift[s->n - 1].down = 0;
	s->open = NULL;
}

/** Move them, and free the list */
static void shifts_apply(struct shifts *s)
{
	size_t i;

	for (i = 0; i < s->n; i++)
		s->shift[i].box->y += s->shift[i].down;
	free(s->shift);
	s->shift = NULL;
	s->n = s->size = 0;
}

/** Whether a box is below another, both in a block */
static bool is_in(const struct box *box, const struct box *top,
		const struct box *block)
{
	while (box != NULL && box != top && box != block)
		box = box->parent;
	return box == top;
}

/**
 * Layout lines of text or inline boxes with floats.
 *
 * \param box inline container box
 * \param width horizontal space available
 * \param cont ancestor box which defines horizontal space, for floats
 * \param cx box position relative to cont
 * \param cy box position relative to cont
 * \param content  memory pool for any new boxes
 * \return true on success, false on memory exhaustion
 */
static bool layout_inline_container(struct box *inline_container, int width,
		struct box *cont, int cx, int cy, html_content *content)
{
	bool first_line = true;
	bool has_text_children;
	struct box *c, *next;
	int y = 0;
	int curwidth,maxwidth = width;

	assert(inline_container->type == BOX_INLINE_CONTAINER);

	NSLOG(layout, DEBUG,
	      "inline_container %p, width %i, cont %p, cx %i, cy %i",
	      inline_container,
	      width,
	      cont,
	      cx,
	      cy);


	has_text_children = false;
	for (c = inline_container->children; c; c = c->next) {
		bool is_pre = false;

		if (c->style) {
			enum css_white_space_e whitespace;

			whitespace = css_computed_white_space(c->style);

			is_pre = (whitespace == CSS_WHITE_SPACE_PRE ||
				whitespace == CSS_WHITE_SPACE_PRE_LINE ||
				whitespace == CSS_WHITE_SPACE_PRE_WRAP);
		}

		if ((lh__box_is_object(c) == false &&
				c->text && (c->length || is_pre)) ||
				c->type == BOX_BR ||
				lh__box_is_replace(c))
			has_text_children = true;
	}

	/** \todo fix wrapping so that a box with horizontal scrollbar will
	 * shrink back to 'width' if no word is wider than 'width' (Or just set
	 * curwidth = width and have the multiword lines wrap to the min width)
	 */
	for (c = inline_container->children; c; ) {

		NSLOG(layout, DEBUG, "c %p", c);

		curwidth = inline_container->width;
		if (!layout_line(c, &curwidth, &y, cx, cy + y, cont, first_line,
				has_text_children, content, &next))
			return false;
		maxwidth = max(maxwidth,curwidth);
		c = next;
		first_line = false;
	}

	if (has_text_children == false && layout_has_no_line(&content->unit_len_ctx,
				inline_container))
		y = 0;
	inline_container->width = maxwidth;
	inline_container->height = y;

	return true;
}


/* Documented in layout_intertnal.h */
bool layout_block_context(
		struct box *block,
		int viewport_height,
		html_content *content)
{
	struct box *box;
	int cx, cy;  /**< current coordinates */
	int max_pos_margin = 0;
	int max_neg_margin = 0;
	int y = 0;
	int lm, rm;
	struct box *margin_collapse = NULL;
	bool in_margin = false;
	int had;
	int above_pos = 0, above_neg = 0; /* of those not applied, the ones
					   * above the current box */
	struct shifts shifts = { NULL, 0, 0, NULL };
	css_fixed gadget_size;
	css_unit gadget_unit; /* Checkbox / radio buttons */

	assert(block->type == BOX_BLOCK ||
			block->type == BOX_INLINE_BLOCK ||
			block->type == BOX_TABLE_CELL ||
			block->type == BOX_FLEX ||
			block->type == BOX_INLINE_FLEX);
	assert(block->width != UNKNOWN_WIDTH);
	assert(block->width != AUTO);

	block->float_children = NULL;
	block->cached_place_below_level = 0;
	block->clear_level = 0;

	/* special case if the block contains an object */
	if (block->object) {
		int temp_width = block->width;
		if (!layout_block_object(block))
			return false;
		layout_get_object_dimensions(&content->unit_len_ctx,
				block, &temp_width,
				&block->height, INT_MIN, INT_MAX,
				INT_MIN, INT_MAX);
		return true;
	} else if (block->flags & REPLACE_DIM) {
		return true;
	}

	/* special case if the block contains an radio button or checkbox */
	if (block->gadget && (block->gadget->type == GADGET_RADIO ||
			block->gadget->type == GADGET_CHECKBOX)) {
		/* form checkbox or radio button
		 * if width or height is AUTO, set it to 1em */
		gadget_unit = CSS_UNIT_EM;
		gadget_size = INTTOFIX(1);
		if (block->height == AUTO)
			block->height = FIXTOINT(css_unit_len2device_px(
					block->style,
					&content->unit_len_ctx,
					gadget_size, gadget_unit));
	}

	box = block->children;
	/* set current coordinates to top-left of the block */
	cx = 0;
	y = cy = block->padding[TOP];
	if (box)
		box->y = block->padding[TOP];

	/* Step through the descendants of the block in depth-first order, but
	 * not into the children of boxes which aren't blocks. For example, if
	 * the tree passed to this function looks like this (box->type shown):
	 *
	 *  block -> BOX_BLOCK
	 *             BOX_BLOCK * (1)
	 *               BOX_INLINE_CONTAINER * (2)
	 *                 BOX_INLINE
	 *                 BOX_TEXT
	 *                 ...
	 *             BOX_BLOCK * (3)
	 *               BOX_TABLE * (4)
	 *                 BOX_TABLE_ROW
	 *                   BOX_TABLE_CELL
	 *                     ...
	 *                   BOX_TABLE_CELL
	 *                     ...
	 *               BOX_BLOCK * (5)
	 *                 BOX_INLINE_CONTAINER * (6)
	 *                   BOX_TEXT
	 *                   ...
	 * then the while loop will visit each box marked with *, setting box
	 * to each in the order shown. */
	while (box) {
		enum css_overflow_e overflow_x = CSS_OVERFLOW_VISIBLE;
		enum css_overflow_e overflow_y = CSS_OVERFLOW_VISIBLE;

		assert(box->type == BOX_BLOCK ||
				box->type == BOX_FLEX ||
				box->type == BOX_TABLE ||
				box->type == BOX_INLINE_CONTAINER);

		/* Tables are laid out before being positioned, because the
		 * position depends on the width which is calculated in
		 * table layout. Blocks and inline containers are positioned
		 * before being laid out, because width is not dependent on
		 * content, and the position is required during layout for
		 * correct handling of floats.
		 */

		if (box->style &&
				(css_computed_position(box->style) ==
					CSS_POSITION_ABSOLUTE ||
				 css_computed_position(box->style) ==
					CSS_POSITION_FIXED)) {
			box->x = box->parent->padding[LEFT];
			/* absolute positioned; this element will establish
			 * its own block context when it gets laid out later,
			 * so no need to look at its children now. */
			goto advance_to_next_box;
		}

		/* If we don't know which box the current margin collapses
		 * through to, find out.  Update the pos/neg margin values. */
		if (margin_collapse == NULL) {
			margin_collapse = layout_next_margin_block(
					&content->unit_len_ctx, box, block,
					viewport_height,
					&max_pos_margin, &max_neg_margin);
			/* We have a margin that has not yet been applied. */
			in_margin = true;
		}

		/* Clearance. */
		y = 0;
		if (box->style && css_computed_clear(box->style) !=
				CSS_CLEAR_NONE)
			y = layout_clear(block->float_children,
					css_computed_clear(box->style));

		/* Find box's overflow properties */
		if (box->style) {
			overflow_x = box_overflow_x(box);
			overflow_y = box_overflow_y(box);
		}

		/* Blocks establishing a block formatting context get minimum
		 * left and right margins to avoid any floats. */
		lm = rm = 0;

		if (box->type == BOX_FLEX ||
		    box->type == BOX_BLOCK ||
		    box->flags & IFRAME) {
			if (lh__box_is_object(box) == false &&
					box->style && is_own_context(box)) {
				/* box establishes new block formatting context
				 * so available width may be diminished due to
				 * floats. */
				int x0, x1, top;
				struct box *left, *right;
				top = cy + max_pos_margin - max_neg_margin;
				top = (top > y) ? top : y;
				x0 = cx;
				x1 = cx + box->parent->width -
						box->parent->padding[LEFT] -
						box->parent->padding[RIGHT];
				find_sides(block->float_children, top, top,
						&x0, &x1, &left, &right);
				/* calculate min required left & right margins
				 * needed to avoid floats */
				lm = x0 - cx;
				rm = cx + box->parent->width -
						box->parent->padding[LEFT] -
						box->parent->padding[RIGHT] -
						x1;
			}
			layout_block_find_dimensions(&content->unit_len_ctx,
					box->parent->width,
					viewport_height, lm, rm, box);
		} else if (box->type == BOX_TABLE) {
			if (box->style != NULL) {
				enum css_width_e wtype;
				css_fixed width = 0;
				css_unit unit = CSS_UNIT_PX;

				wtype = css_computed_width(box->style, &width,
						&unit);

				if (wtype == CSS_WIDTH_AUTO) {
					/* max available width may be
					 * diminished due to floats. */
					int x0, x1, top;
					struct box *left, *right;
					top = cy + max_pos_margin -
							max_neg_margin;
					top = (top > y) ? top : y;
					x0 = cx;
					x1 = cx + box->parent->width -
						box->parent->padding[LEFT] -
						box->parent->padding[RIGHT];
					find_sides(block->float_children,
						top, top, &x0, &x1,
						&left, &right);
					/* calculate min required left & right
					 * margins needed to avoid floats */
					lm = x0 - cx;
					rm = cx + box->parent->width -
						box->parent->padding[LEFT] -
						box->parent->padding[RIGHT] -
						x1;
				}
			}
			if (!layout_table(box, box->parent->width - lm - rm,
					content))
				goto failed;
			layout_solve_width(box, box->parent->width, box->width,
					lm, rm, -1, -1);
		}

		/* Position box: horizontal. */
		box->x = box->parent->padding[LEFT] + box->margin[LEFT] +
				box->border[LEFT].width;
		cx += box->x;

		/* Position box: vertical. */
		if (box->border[TOP].width) {
			box->y += box->border[TOP].width;
			cy += box->border[TOP].width;
		}

		/* Vertical margin */
		if (((box->type == BOX_BLOCK && (box->flags & HAS_HEIGHT)) ||
		     box->type == BOX_FLEX ||
		     box->type == BOX_TABLE ||
		     (box->type == BOX_INLINE_CONTAINER &&
		      !layout_margins_go_through(&content->unit_len_ctx,
				box)) ||
		     margin_collapse == box ||
		     (box->type == BOX_BLOCK &&
		      is_in(margin_collapse, box, block))) &&
		    in_margin == true) {
			/* Margin goes above this box. */
			cy += max_pos_margin - max_neg_margin;
			box->y += max_pos_margin - max_neg_margin;

			/* Current margin has been applied. */
			in_margin = false;
			max_pos_margin = max_neg_margin = 0;
		}

		if (in_margin == false) {
			shifts_end(&shifts);
			above_pos = above_neg = 0;
		} else if (box->type == BOX_BLOCK) {
			add_margin(box->margin[TOP], &above_pos, &above_neg);
			shifts_add(&shifts, box, above_pos - above_neg);
		}

		/* Handle clearance */
		if (box->type != BOX_INLINE_CONTAINER &&
				(y > 0) && (cy < y)) {
			/* box clears something*/
			box->y += y - cy;
			cy = y;
		}

		/* Unless the box has an overflow style of visible, the box
		 * establishes a new block context. */
		if (box->type == BOX_FLEX ||
				(box->type == BOX_BLOCK && box->style &&
				 is_own_context(box))) {

			if (box->type == BOX_FLEX) {
				if (!layout_flex(box, box->width, AUTO, content)) {
					goto failed;
				}
			} else {
				layout_block_context(box,
						viewport_height, content);
			}

			cy += box->padding[TOP];

			if (box->height == AUTO)
				box->height = 0;

			cx -= box->x;
			cy += box->height + box->padding[BOTTOM] +
					box->border[BOTTOM].width;
			y = box->y + box->padding[TOP] + box->height +
					box->padding[BOTTOM] +
					box->border[BOTTOM].width;

			/* Skip children, because they are done in the new
			 * block context */
			goto advance_to_next_box;
		}

		NSLOG(layout, DEBUG,  "box %p, cx %i, cy %i, width %i",
				box, cx, cy, box->width);

		/* Layout (except tables). */
		if (box->object) {
			if (!layout_block_object(box))
				goto failed;

		} else if (box->type == BOX_INLINE_CONTAINER) {
			box->width = box->parent->width;
			if (!layout_inline_container(box, box->width, block,
					cx, cy, content))
				goto failed;

		} else if (box->type == BOX_TABLE) {
			/* Move down to avoid floats if necessary. */
			int x0, x1;
			struct box *left, *right;
			y = cy;
			while (1) {
				enum css_width_e wtype;
				css_fixed width = 0;
				css_unit unit = CSS_UNIT_PX;

				wtype = css_computed_width(box->style,
						&width, &unit);

				x0 = cx;
				x1 = cx + box->parent->width;
				find_sides(block->float_children, y,
						y + box->height,
						&x0, &x1, &left, &right);
				if (wtype == CSS_WIDTH_AUTO)
					break;
				if (box->width <= x1 - x0)
					break;
				if (!left && !right)
					break;
				else if (!left)
					y = right->y + right->height + 1;
				else if (!right)
					y = left->y + left->height + 1;
				else if (left->y + left->height <
						right->y + right->height)
					y = left->y + left->height + 1;
				else
					y = right->y + right->height + 1;
			}
			box->x += x0 - cx;
			cx = x0;
			box->y += y - cy;
			cy = y;
		}

		/* Advance to next box. */
		if (box->type == BOX_BLOCK && !box->object && !(box->iframe) &&
				box->children) {
			/* Down into children. */

			if (box == margin_collapse &&
					(box->padding[TOP] != 0 ||
					box->border[TOP].width != 0)) {
				/* Current margin collapsed though to this box.
				 * Unset margin_collapse. If the box is open
				 * above, the margin has that of all in it. */
				margin_collapse = NULL;
			}

			y = box->padding[TOP];
			box = box->children;
			box->y = y;
			cy += y;
			continue;
		} else if (box->type == BOX_BLOCK || box->object ||
				box->flags & IFRAME)
			cy += box->padding[TOP];

		if (box->type == BOX_BLOCK && box->height == AUTO)
			box->height = 0;
		if (box->type == BOX_BLOCK && box->object == NULL &&
				box->style != NULL && !lh__box_is_absolute(box))
			layout_apply_minmax_height(&content->unit_len_ctx, box,
					NULL);

		cy += box->height + box->padding[BOTTOM] +
				box->border[BOTTOM].width;
		cx -= box->x;
		y = box->y + box->padding[TOP] + box->height +
				box->padding[BOTTOM] +
				box->border[BOTTOM].width;

	advance_to_next_box:
		if (!box->next) {
			/* No more siblings:
			 * up to first ancestor with a sibling. */

			do {
				if (box == margin_collapse) {
					/* Current margin collapsed though to
					 * this box.  Unset margin_collapse. */
					margin_collapse = NULL;
				}

				/* Apply bottom margin, unless it is among those
				 * that were applied to a box around it */
				if (margin_collapse == NULL || in_margin)
					add_margin(margin_below(box),
							&max_pos_margin,
							&max_neg_margin);
				add_margin(margin_below(box), &above_pos,
						&above_neg);
				shifts_leave(&shifts, box,
						above_pos - above_neg);

				box = box->parent;
				if (box == block)
					break;

				if (box->height != AUTO ||
						closed_below(box)) {
					/* What is below does not collapse with
					 * margins in it: they make it higher,
					 * if its height is not given */
					if (box->height == AUTO &&
							(in_margin || box !=
							margin_collapse)) {
						y += max_pos_margin -
								max_neg_margin;
						cy += max_pos_margin -
								max_neg_margin;
					}
					margin_collapse = NULL;
					in_margin = false;
					max_pos_margin = max_neg_margin = 0;
					above_pos = above_neg = 0;
				}

				if (box->height == AUTO) {
					box->height = y - box->padding[TOP];
				} else
					cy += box->height -
							(y - box->padding[TOP]);
				had = box->height;

				/* Apply any min-height and max-height to
				 * boxes in normal flow */
				if (box->style &&
					!lh__box_is_absolute(box) &&
						layout_apply_minmax_height(
							&content->unit_len_ctx,
							box, NULL)) {
					/* Height altered */
					/* Set current cy */
					cy += box->height - had;
					if (box->height > had) {
						/* Margins in it end in the
						 * room there is now */
						margin_collapse = NULL;
						in_margin = false;
						max_pos_margin = 0;
						max_neg_margin = 0;
						above_pos = above_neg = 0;
					}
				}

				cy += box->padding[BOTTOM] +
						box->border[BOTTOM].width;
				cx -= box->x;
				y = box->y + box->padding[TOP] + box->height +
						box->padding[BOTTOM] +
						box->border[BOTTOM].width;

			} while (box->next == NULL);
			if (box == block)
				break;
		}

		/* To next sibling. */

		if (box == margin_collapse) {
			/* Current margin collapsed though to this box.
			 * Unset margin_collapse. */
			margin_collapse = NULL;
		}

		if (margin_collapse == NULL || in_margin)
			add_margin(margin_below(box), &max_pos_margin,
					&max_neg_margin);
		add_margin(margin_below(box), &above_pos, &above_neg);
		shifts_leave(&shifts, box, above_pos - above_neg);

		box = box->next;
		box->y = y;
	}
	shifts_apply(&shifts);

	/* Account for bottom margin of last contained block */
	cy += max_pos_margin - max_neg_margin;

	/* Increase height to contain any floats inside (CSS 2.1 10.6.7). */
	for (box = block->float_children; box; box = box->next_float) {
		y = box->y + box->height + box->padding[BOTTOM] +
				box->border[BOTTOM].width + box->margin[BOTTOM];
		if (cy < y)
			cy = y;
	}

	if (block->height == AUTO) {
		block->height = contained(block) == CSS_CONTAINER_TYPE_SIZE ?
				0 : cy - block->padding[TOP];
	}

	if (block->style && !lh__box_is_absolute(block)) {
		/* Block is in normal flow */
		layout_apply_minmax_height(&content->unit_len_ctx, block, NULL);
	}

	if (block->gadget != NULL && (block->gadget->type == GADGET_SUBMIT ||
			block->gadget->type == GADGET_RESET ||
			block->gadget->type == GADGET_BUTTON)) {
		/* What is in a button is in its middle (HTML 15.5.2) */
		int room = block->height - (cy - block->padding[TOP]);

		if (room > 1)
			layout_move_children(block, 0, room / 2);
	}

	if (block->gadget &&
			(block->gadget->type == GADGET_TEXTAREA ||
			block->gadget->type == GADGET_PASSWORD ||
			block->gadget->type == GADGET_TEXTBOX)) {
		plot_font_style_t fstyle;
		int ta_width = block->padding[LEFT] + block->width +
				block->padding[RIGHT];
		int ta_height = block->padding[TOP] + block->height +
				block->padding[BOTTOM];
		font_plot_style_from_css(&content->unit_len_ctx,
				block->style, &fstyle);
		fstyle.background = NS_TRANSPARENT;
		textarea_set_layout(block->gadget->data.text.ta,
				&fstyle, ta_width, ta_height,
				block->padding[TOP], block->padding[RIGHT],
				block->padding[BOTTOM], block->padding[LEFT]);
	}

	return true;

failed:
	shifts_apply(&shifts);
	return false;
}

/**
 * Get a dom node's element tag type.
 *
 * \param[in]  node  Node to get tag type of.
 * \param[in]  type  Returns element tag type on success.
 * \return true if on success, false otherwise.
 */
static bool
layout__get_element_tag(
		const dom_node *node,
		dom_html_element_type *type)
{
	dom_html_element_type element_type;
	dom_node_type node_type;
	dom_exception exc;

	exc = dom_node_get_node_type(node, &node_type);
	if (exc != DOM_NO_ERR ||
	    node_type != DOM_ELEMENT_NODE) {
		return false;
	}

	exc = dom_html_element_get_tag_type(node, &element_type);
	if (exc != DOM_NO_ERR) {
		return false;
	}

	*type = element_type;
	return true;
}


/**
 * Check a node's tag type.
 *
 * \param[in]  node  Node to check tag type of.
 * \param[in]  type  Tag type to test for.
 * \return true if if node has given type, false otherwise.
 */
static inline bool
layout__check_element_type(
		const dom_node *node,
		dom_html_element_type type)
{
	dom_html_element_type element_type;

	if (!layout__get_element_tag(node, &element_type)) {
		return false;
	}

	return element_type == type;
}


/**
 * Helper to get attribute value from a LI node.
 *
 * \param[in]  li_node    DOM node for the LI element;
 * \param[out] value_out  Returns the value on success.
 * \return true if node has value, otherwise false.
 */
static bool
layout__get_li_value(dom_node *li_node, dom_long *value_out)
{
	dom_exception exc;
	dom_long value;
	bool has_value;

	/** \todo
	 * dom_html_li_element_get_value() is rubbish and we can't tell
	 * a lack of value attribute or invalid value from a perfectly
	 * valid '-1'.
	 *
	 * This helps for the common case of no value.  However we should
	 * fix libdom to have some kind of sane interface to get numerical
	 * attributes.
	 */
	exc = dom_element_has_attribute(li_node,
			corestring_dom_value,
			&has_value);
	if (exc != DOM_NO_ERR || has_value == false) {
		return false;
	}

	exc = dom_html_li_element_get_value(
			(dom_html_li_element *)li_node,
			&value);
	if (exc != DOM_NO_ERR) {
		return false;
	}

	*value_out = value;
	return true;
}


/**
 * Helper to get start attribute value from a OL node.
 *
 * \param[in]  ol_node    DOM node for the OL element;
 * \param[out] start_out  Returns the value on success.
 * \return true if node has value, otherwise false.
 */
static bool
layout__get_ol_start(dom_node *ol_node, dom_long *start_out)
{
	dom_exception exc;
	dom_long start;
	bool has_start;

	/** \todo
	 * see layout__get_li_value().
	 */
	exc = dom_element_has_attribute(ol_node,
			corestring_dom_start,
			&has_start);
	if (exc != DOM_NO_ERR || has_start == false) {
		return false;
	}

	exc = dom_html_olist_element_get_start(
			(dom_html_olist_element *)ol_node,
			&start);
	if (exc != DOM_NO_ERR) {
		return false;
	}

	*start_out = start;
	return true;
}


/**
 * Helper to get reversed attribute value from a OL node.
 *
 * \param[in]  ol_node    DOM node for the OL element;
 * \return true if node has reversed, otherwise false.
 */
static bool
layout__get_ol_reversed(dom_node *ol_node)
{
	dom_exception exc;
	bool has_reversed;

	exc = dom_element_has_attribute(ol_node,
			corestring_dom_reversed,
			&has_reversed);
	if (exc != DOM_NO_ERR) {
		return false;
	}

	return has_reversed;
}


/** Whether an element has no box, but what is in it has (display: contents) */
static bool layout__is_boxless(dom_node *n)
{
	css_select_results *styles = box_for_node(n) == NULL ?
			html_kept_style(n) : NULL;

	return styles != NULL && css_computed_display_static(styles->styles[
			CSS_PSEUDO_ELEMENT_NONE]) == CSS_DISPLAY_CONTENTS;
}

/**
 * Step through what a list shows directly in it
 *
 * That is its children in the flat tree, with those of its children that have
 * no box, as slots, in their place.
 *
 * \param owner  The list
 * \param n      The node before, whose reference is taken over; NULL to begin
 * \return the next node, with a reference, or NULL
 */
static dom_node *layout__next_in_list(dom_node *owner, dom_node *n)
{
	dom_node *next;

	if (n == NULL || layout__is_boxless(n)) {
		next = dom_node_flat_first_child(n != NULL ? n : owner);
		if (next != NULL || n == NULL) {
			if (n != NULL)
				dom_node_unref(n);
			return next;
		}
	}
	while (n != NULL && n != owner) {
		next = dom_node_flat_next_sibling(n);
		if (next == NULL) {
			next = dom_node_flat_parent(n);
			dom_node_unref(n);
			n = next;
			continue;
		}
		dom_node_unref(n);
		return next;
	}
	if (n != NULL)
		dom_node_unref(n);
	return NULL;
}


/**
 * Get the number of list items for a list owner.
 *
 * \param[in]  list_owner  DOM node to count list items for.
 * \param[in]  count_out   Returns list item count on success.
 * \return true on success, otherwise false.
 */
static bool
layout__get_list_item_count(
		dom_node *list_owner, dom_long *count_out)
{
	dom_html_element_type tag_type;
	dom_node *child;
	int count;

	if (list_owner == NULL) {
		return false;
	}

	if (!layout__get_element_tag(list_owner, &tag_type)) {
		return false;
	}

	if (tag_type != DOM_HTML_ELEMENT_TYPE_OL &&
	    tag_type != DOM_HTML_ELEMENT_TYPE_UL) {
		return false;
	}

	count = 0;
	child = layout__next_in_list(list_owner, NULL);
	while (child != NULL) {
		if (layout__check_element_type(child,
				DOM_HTML_ELEMENT_TYPE_LI)) {
			struct box *child_box;
			if (dom_node_get_user_data(child,
					corestring_dom___ns_key_box_node_data,
					&child_box) != DOM_NO_ERR) {
				dom_node_unref(child);
				return false;
			}

			if (child_box != NULL &&
			    child_box->list_marker != NULL) {
				count++;
			}
		}

		child = layout__next_in_list(list_owner, child);
	}

	*count_out = count;
	return true;
}


/**
 * Handle list item counting, if this is a list owner box.
 *
 * \param[in]  box  Box to do list item counting for.
 */
static void
layout__ordered_list_count(
		struct box *box)
{
	dom_html_element_type tag_type;
	dom_node *child;
	int step = 1;
	dom_long next;

	if (box->node == NULL) {
		return;
	}

	if (!layout__get_element_tag(box->node, &tag_type)) {
		return;
	}

	if (tag_type != DOM_HTML_ELEMENT_TYPE_OL &&
	    tag_type != DOM_HTML_ELEMENT_TYPE_UL) {
		return;
	}

	next = 1;
	if (tag_type == DOM_HTML_ELEMENT_TYPE_OL) {
		bool have_start = layout__get_ol_start(box->node, &next);
		bool have_reversed = layout__get_ol_reversed(box->node);

		if (have_reversed) {
			step = -1;
		}

		if (!have_start && have_reversed) {
			layout__get_list_item_count(box->node, &next);
		}
	}

	child = layout__next_in_list(box->node, NULL);
	while (child != NULL) {
		if (layout__check_element_type(child,
				DOM_HTML_ELEMENT_TYPE_LI)) {
			struct box *child_box;

			if (dom_node_get_user_data(child,
					corestring_dom___ns_key_box_node_data,
					&child_box) != DOM_NO_ERR) {
				dom_node_unref(child);
				return;
			}

			if (child_box != NULL &&
			    child_box->list_marker != NULL) {
				dom_long value;
				struct box *marker = child_box->list_marker;
				if (layout__get_li_value(child, &value)) {
					marker->list_value = value;
					next = marker->list_value;
				} else {
					marker->list_value = next;
				}
				next += step;
			}
		}

		child = layout__next_in_list(box->node, child);
	}
}

/**
 * Set up the marker text for a numerical list item.
 *
 * \param[in]  content  The HTML content.
 * \param[in]  box      The list item's main box.
 */
static void
layout__set_numerical_marker_text(
		const html_content *content,
		struct box *box)
{
	struct box *marker = box->list_marker;
	size_t counter_len;
	css_error css_res;
	enum {
		/**
		 * initial length of a list marker buffer
		 *
		 * enough for 9,999,999,999,999,999,999 in decimal
		 * or five characters for 4-byte UTF-8.
		 */
		LIST_MARKER_SIZE = 20,
	};

	marker->text = talloc_array(marker, char, LIST_MARKER_SIZE);
	if (marker->text == NULL) {
		return;
	}

	css_res = css_computed_format_list_style(box->style, marker->list_value,
			marker->text, LIST_MARKER_SIZE, &counter_len);
	if (css_res == CSS_OK) {
		if (counter_len > LIST_MARKER_SIZE) {
			/* Use computed size as marker did not fit in
			 * default allocation. */
			marker->text = talloc_realloc(marker,
					marker->text,
					char,
					counter_len);
			if (marker->text == NULL) {
				return;
			}
			css_computed_format_list_style(box->style,
					marker->list_value, marker->text,
					counter_len, &counter_len);
		}
		marker->length = counter_len;
	}
}

/**
 * Find out if box's style represents a numerical list style type.
 *
 * \param[in]  b  Box with style to test.
 * \return true if box has numerical list style type, false otherwise.
 */
static bool
layout__list_item_is_numerical(
		const struct box *b)
{
	enum css_list_style_type_e t = css_computed_list_style_type(b->style);

	switch (t) {
	case CSS_LIST_STYLE_TYPE_DISC:   /* Fall through. */
	case CSS_LIST_STYLE_TYPE_CIRCLE: /* Fall through. */
	case CSS_LIST_STYLE_TYPE_SQUARE: /* Fall through. */
	case CSS_LIST_STYLE_TYPE_NONE:
		return false;

	default:
		return true;
	}
}

/**
 * Layout list markers.
 */
static void
layout_lists(const html_content *content, struct box *box)
{
	struct box *child;

	layout__ordered_list_count(box);

	for (child = box->children; child; child = child->next) {
		if (child->list_marker) {
			struct box *marker = child->list_marker;

			if (layout__list_item_is_numerical(child)) {
				if (marker->text == NULL) {
					layout__set_numerical_marker_text(
							content, child);
				}
			}
			if (marker->object) {
				marker->width = html_object_width(
						&content->unit_len_ctx,
						marker->object);
				marker->x = -marker->width;
				marker->height = html_object_height(
						&content->unit_len_ctx,
						marker->object);
				marker->y = (line_height(
						&content->unit_len_ctx,
						marker->style) -
						marker->height) / 2;
			} else if (marker->text) {
				if (marker->width == UNKNOWN_WIDTH) {
					plot_font_style_t fstyle;
					font_plot_style_from_css(
							&content->unit_len_ctx,
							marker->style,
							&fstyle);
					content->font_func->width(&fstyle,
							marker->text,
							marker->length,
							&marker->width);
					marker->flags |= MEASURED;
				}
				marker->x = -marker->width;
				marker->y = 0;
				marker->height = line_height(
						&content->unit_len_ctx,
						marker->style);
			} else {
				marker->x = 0;
				marker->y = 0;
				marker->width = 0;
				marker->height = 0;
			}
			/* Gap between marker and content */
			marker->x -= 4;
		}
		layout_lists(content, child);
	}
}


/**
 * Compute box offsets for a relatively or absolutely positioned box with
 * respect to a box.
 *
 * \param  unit_len_ctx           Length conversion context
 * \param  box               box to compute offsets for
 * \param  containing_block  box to compute percentages with respect to
 * \param  top               updated to top offset, or AUTO
 * \param  right             updated to right offset, or AUTO
 * \param  bottom            updated to bottom offset, or AUTO
 * \param  left              updated to left offset, or AUTO
 *
 * See CSS 2.1 9.3.2. containing_block must have width and height.
 */
static void
layout_compute_offsets(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		struct box *containing_block,
		int *top,
		int *right,
		int *bottom,
		int *left)
{
	uint32_t type;
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	assert(containing_block->width != UNKNOWN_WIDTH);
	assert(containing_block->width != AUTO);
	assert(containing_block->height != AUTO);

	/* left */
	type = css_computed_left(box->style, &value, &unit);
	if (type == CSS_LEFT_SET) {
		if (unit == CSS_UNIT_PCT) {
			*left = FPCT_OF_INT_TOINT(value,
					containing_block->width);
		} else {
			*left = FIXTOINT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					value, unit));
		}
	} else {
		*left = AUTO;
	}

	/* right */
	type = css_computed_right(box->style, &value, &unit);
	if (type == CSS_RIGHT_SET) {
		if (unit == CSS_UNIT_PCT) {
			*right = FPCT_OF_INT_TOINT(value,
					containing_block->width);
		} else {
			*right = FIXTOINT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					value, unit));
		}
	} else {
		*right = AUTO;
	}

	/* top */
	type = css_computed_top(box->style, &value, &unit);
	if (type == CSS_TOP_SET) {
		if (unit == CSS_UNIT_PCT) {
			*top = FPCT_OF_INT_TOINT(value,
					containing_block->height);
		} else {
			*top = FIXTOINT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					value, unit));
		}
	} else {
		*top = AUTO;
	}

	/* bottom */
	type = css_computed_bottom(box->style, &value, &unit);
	if (type == CSS_BOTTOM_SET) {
		if (unit == CSS_UNIT_PCT) {
			*bottom = FPCT_OF_INT_TOINT(value,
					containing_block->height);
		} else {
				*bottom = FIXTOINT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					value, unit));
		}
	} else {
		*bottom = AUTO;
	}
}


/** Whether what is absolute in a box is placed by its padding edge
 * \todo inline ones */
static bool is_padded_container(const struct box *box)
{
	return box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
			box->type == BOX_TABLE_CELL || box->type == BOX_FLEX ||
			box->type == BOX_INLINE_FLEX;
}

/**
 * Layout and position an absolutely positioned box.
 *
 * \param  box               absolute box to layout and position
 * \param  containing_block  containing block
 * \param  cx                position of box relative to containing_block
 * \param  cy                position of box relative to containing_block
 * \param  content           memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
static bool
layout_absolute(struct box *box,
		struct box *containing_block,
		int cx, int cy,
		html_content *content)
{
	int static_left, static_top;  /* static position */
	int top, right, bottom, left;
	int width, height, max_width, min_width, max_height, min_height;
	int given = AUTO;	/* the height by top and bottom */
	bool limited = false;	/* that is by min-height or max-height */
	int *margin = box->margin;
	int *padding = box->padding;
	struct box_border *border = box->border;
	int available_width;
	int space;

	assert(box->type == BOX_BLOCK || box->type == BOX_TABLE ||
			box->type == BOX_INLINE_BLOCK ||
			box->type == BOX_FLEX ||
			box->type == BOX_INLINE_FLEX);

	/* The static position is where the box would be if it was not
	 * absolutely positioned. The x and y are filled in by
	 * layout_block_context(). */
	static_left = cx + box->x;
	static_top = cy + box->y;

	if (is_padded_container(containing_block)) {
		/* Block level container => temporarily increase containing
		 * block dimensions to include padding (we restore this
		 * again at the end) */
		containing_block->width += containing_block->padding[LEFT] +
				containing_block->padding[RIGHT] -
				box_bar_room(containing_block, RIGHT);
		containing_block->height += containing_block->padding[TOP] +
				containing_block->padding[BOTTOM] -
				box_bar_room(containing_block, BOTTOM);
	}

	/* CSS 2.1 §10.1: containing block for abs-pos is the padding box,
	 * so percentage widths resolve against the padded width */
	available_width = containing_block->width;

	layout_compute_offsets(&content->unit_len_ctx, box, containing_block,
			&top, &right, &bottom, &left);

	/* Pass containing block into layout_find_dimensions via the float
	 * containing block box member. This is unused for absolutely positioned
	 * boxes because a box can't be floated and absolutely positioned. */
	box->float_container = containing_block;
	layout_find_dimensions(&content->unit_len_ctx, available_width, -1,
			box, box->style, &width, &height,
			&max_width, &min_width, &max_height, &min_height,
			margin, padding, border);
	box->float_container = NULL;

	/* What is in the box may be by that height (Position 3, 5.1), so it has
	 * to be known before; 10.6.4 below comes to the same */
	if (top != AUTO && bottom != AUTO && height == AUTO &&
			(box->type == BOX_FLEX ||
			box->type == BOX_INLINE_FLEX ||
			((box->type == BOX_BLOCK ||
			box->type == BOX_INLINE_BLOCK) &&
			box->object == NULL && box->gadget == NULL &&
			(box->flags & IFRAME) == 0))) {
		given = containing_block->height - top - bottom -
				(margin[TOP] == AUTO ? 0 : margin[TOP]) -
				(margin[BOTTOM] == AUTO ? 0 : margin[BOTTOM]) -
				border[TOP].width - padding[TOP] -
				padding[BOTTOM] - border[BOTTOM].width;
		space = given;
		if (max_height >= 0 && given > max_height)
			given = max_height;
		given = max(given, max(min_height, 0));
		limited = given != space;
	}

	/* 10.3.7 */
	NSLOG(layout, DEBUG,
	      "%i + %i + %i + %i + %i + %i + %i + %i + %i = %i",
	      left, margin[LEFT], border[LEFT].width, padding[LEFT], width,
	      padding[RIGHT], border[RIGHT].width, margin[RIGHT], right,
	      containing_block->width);


	if (left == AUTO && width == AUTO && right == AUTO) {
		if (margin[LEFT] == AUTO)
			margin[LEFT] = 0;
		if (margin[RIGHT] == AUTO)
			margin[RIGHT] = 0;
		left = static_left;

		width = min(max(box->min_width, available_width),
			box->max_width);
		width -= box->margin[LEFT] + box->border[LEFT].width +
			box->padding[LEFT] + box->padding[RIGHT] +
			box->border[RIGHT].width + box->margin[RIGHT];

		/* Adjust for {min|max}-width */
		if (max_width >= 0 && width > max_width) width = max_width;
		if (width < min_width) width = min_width;

		right = containing_block->width -
			left -
			margin[LEFT] - border[LEFT].width - padding[LEFT] -
			width -
			padding[RIGHT] - border[RIGHT].width - margin[RIGHT];
	} else if (left != AUTO && width != AUTO && right != AUTO) {

		/* Adjust for {min|max}-width */
		if (max_width >= 0 && width > max_width) width = max_width;
		if (min_width >  0 && width < min_width) width = min_width;

		if (margin[LEFT] == AUTO && margin[RIGHT] == AUTO) {
			space = containing_block->width -
					left - border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - right;
			if (space < 0) {
				margin[LEFT] = 0;
				margin[RIGHT] = space;
			} else {
				margin[LEFT] = margin[RIGHT] = space / 2;
			}
		} else if (margin[LEFT] == AUTO) {
			margin[LEFT] = containing_block->width -
					left - border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT] -
					right;
		} else if (margin[RIGHT] == AUTO) {
			margin[RIGHT] = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - right;
		} else {
			right = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT];
		}
	} else {
		if (margin[LEFT] == AUTO)
			margin[LEFT] = 0;
		if (margin[RIGHT] == AUTO)
			margin[RIGHT] = 0;

		if (left == AUTO && width == AUTO && right != AUTO) {
			available_width -= right;

			width = min(max(box->min_width, available_width),
				box->max_width);
			width -= box->margin[LEFT] + box->border[LEFT].width +
				box->padding[LEFT] + box->padding[RIGHT] +
				box->border[RIGHT].width + box->margin[RIGHT];

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (width < min_width)
				width = min_width;

			left = containing_block->width -
					margin[LEFT] - border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT] -
					right;
		} else if (left == AUTO && width != AUTO && right == AUTO) {

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (min_width >  0 && width < min_width)
				width = min_width;

			left = static_left;
			right = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT];
		} else if (left != AUTO && width == AUTO && right == AUTO) {
			available_width -= left;

			width = min(max(box->min_width, available_width),
				box->max_width);
			width -= box->margin[LEFT] + box->border[LEFT].width +
				box->padding[LEFT] + box->padding[RIGHT] +
				box->border[RIGHT].width + box->margin[RIGHT];

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (width < min_width)
				width = min_width;

			right = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT];
		} else if (left == AUTO && width != AUTO && right != AUTO) {

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (width < min_width)
				width = min_width;

			left = containing_block->width -
					margin[LEFT] - border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT] -
					right;
		} else if (left != AUTO && width == AUTO && right != AUTO) {
			width = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT] -
					right;

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (width < min_width)
				width = min_width;

		} else if (left != AUTO && width != AUTO && right == AUTO) {

			/* Adjust for {min|max}-width */
			if (max_width >= 0 && width > max_width)
				width = max_width;
			if (width < min_width)
				width = min_width;

			right = containing_block->width -
					left - margin[LEFT] -
					border[LEFT].width -
					padding[LEFT] - width - padding[RIGHT] -
					border[RIGHT].width - margin[RIGHT];
		}
	}

	NSLOG(layout, DEBUG,
	      "%i + %i + %i + %i + %i + %i + %i + %i + %i = %i",
	      left, margin[LEFT], border[LEFT].width, padding[LEFT], width,
	      padding[RIGHT], border[RIGHT].width, margin[RIGHT], right,
	      containing_block->width);

	box->x = left + margin[LEFT] + border[LEFT].width - cx;
	if (is_padded_container(containing_block)) {
		/* Block-level ancestor => reset container's width */
		containing_block->width -= containing_block->padding[LEFT] +
				containing_block->padding[RIGHT] -
				box_bar_room(containing_block, RIGHT);
	} else {
		/** \todo inline ancestors */
	}
	box->width = width;
	box->height = given != AUTO ? given : height;

	if (given != AUTO)
		box->flags |= HEIGHT_GIVEN;
	if (box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
			box->object || box->flags & IFRAME) {
		if (!layout_block_context(box, -1, content))
			return false;
	} else if (box->type == BOX_TABLE) {
		/* layout_table also expects the containing block to be
		 * stored in the float_container field */
		box->float_container = containing_block;
		/* \todo  layout_table considers margins etc. again */
		if (!layout_table(box, width, content))
			return false;
		box->float_container = NULL;
		layout_solve_width(box, box->parent->width, box->width, 0, 0,
				-1, -1);
	} else if (box->type == BOX_FLEX || box->type == BOX_INLINE_FLEX) {
		/* layout_table also expects the containing block to be
		 * stored in the float_container field */
		box->float_container = containing_block;
		if (!layout_flex(box, width, given, content))
			return false;
		box->float_container = NULL;
	}
	box->flags &= ~HEIGHT_GIVEN;

	if (limited)	/* then it counts as set, and auto margins as well */
		height = given;

	/* 10.6.4 */
	NSLOG(layout, DEBUG,
	      "%i + %i + %i + %i + %i + %i + %i + %i + %i = %i",
	      top, margin[TOP], border[TOP].width, padding[TOP], height,
	      padding[BOTTOM], border[BOTTOM].width, margin[BOTTOM], bottom,
	      containing_block->height);

	if (top == AUTO && height == AUTO && bottom == AUTO) {
		top = static_top;
		height = box->height;
		if (margin[TOP] == AUTO)
			margin[TOP] = 0;
		if (margin[BOTTOM] == AUTO)
			margin[BOTTOM] = 0;
		bottom = containing_block->height -
				top - margin[TOP] - border[TOP].width -
				padding[TOP] - height - padding[BOTTOM] -
				border[BOTTOM].width - margin[BOTTOM];
	} else if (top != AUTO && height != AUTO && bottom != AUTO) {
		if (margin[TOP] == AUTO && margin[BOTTOM] == AUTO) {
			space = containing_block->height -
					top - border[TOP].width - padding[TOP] -
					height - padding[BOTTOM] -
					border[BOTTOM].width - bottom;
			margin[TOP] = margin[BOTTOM] = space / 2;
		} else if (margin[TOP] == AUTO) {
			margin[TOP] = containing_block->height -
					top - border[TOP].width - padding[TOP] -
					height - padding[BOTTOM] -
					border[BOTTOM].width - margin[BOTTOM] -
					bottom;
		} else if (margin[BOTTOM] == AUTO) {
			margin[BOTTOM] = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					bottom;
		} else {
			bottom = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM];
		}
	} else {
		if (margin[TOP] == AUTO)
			margin[TOP] = 0;
		if (margin[BOTTOM] == AUTO)
			margin[BOTTOM] = 0;
		if (top == AUTO && height == AUTO && bottom != AUTO) {
			height = box->height;
			top = containing_block->height -
					margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM] - bottom;
		} else if (top == AUTO && height != AUTO && bottom == AUTO) {
			top = static_top;
			bottom = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM];
		} else if (top != AUTO && height == AUTO && bottom == AUTO) {
			height = box->height;
			bottom = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM];
		} else if (top == AUTO && height != AUTO && bottom != AUTO) {
			top = containing_block->height -
					margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM] - bottom;
		} else if (top != AUTO && height == AUTO && bottom != AUTO) {
			height = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - padding[BOTTOM] -
					border[BOTTOM].width - margin[BOTTOM] -
					bottom;
		} else if (top != AUTO && height != AUTO && bottom == AUTO) {
			bottom = containing_block->height -
					top - margin[TOP] - border[TOP].width -
					padding[TOP] - height -
					padding[BOTTOM] - border[BOTTOM].width -
					margin[BOTTOM];
		}
	}

	NSLOG(layout, DEBUG,
	      "%i + %i + %i + %i + %i + %i + %i + %i + %i = %i",
	      top, margin[TOP], border[TOP].width, padding[TOP], height,
	      padding[BOTTOM], border[BOTTOM].width, margin[BOTTOM], bottom,
	      containing_block->height);

	box->y = top + margin[TOP] + border[TOP].width - cy;
	if (is_padded_container(containing_block)) {
		/* Block-level ancestor => reset container's height */
		containing_block->height -= containing_block->padding[TOP] +
				containing_block->padding[BOTTOM] -
				box_bar_room(containing_block, BOTTOM);
	} else {
		/** \todo Inline ancestors */
	}
	box->height = height;
	if (given == AUTO)
		layout_apply_minmax_height(&content->unit_len_ctx, box,
				containing_block);

	return true;
}


static bool layout_position_absolute(struct box *box,
		struct box *containing_block, int cx, int cy,
		struct box *viewport, int vx, int vy, html_content *content);

/** Go on in a box that contains what is absolute in it, and, if it is
 * transformed, also what is fixed (CSS Transforms 1, 3) */
static bool position_in(struct box *box, struct box *viewport, int vx, int vy,
		html_content *content)
{
	if (box_is_transformed(box))
		return layout_position_absolute(box, box, 0, 0, box, 0, 0,
				content);
	return layout_position_absolute(box, box, 0, 0, viewport,
			vx + box->x, vy + box->y, content);
}

/** Tell the boxes around a fixed one of it: see box_at_point() */
static void hold_fixed(struct box *box)
{
	for (; box != NULL && (box->flags & HOLDS_FIXED) == 0;
			box = box->parent)
		box->flags |= HOLDS_FIXED;
}

/**
 * Recursively layout and position absolutely positioned boxes.
 *
 * \param  box               tree of boxes to layout
 * \param  viewport          what contains fixed boxes: the window, which has
 *                           no style, or a transformed box
 * \param  vx                position of box relative to viewport
 * \param  vy                position of box relative to viewport
 * \param  containing_block  current containing block
 * \param  cx                position of box relative to containing_block
 * \param  cy                position of box relative to containing_block
 * \param  content           memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
static bool
layout_position_absolute(struct box *box,
			 struct box *containing_block,
			 int cx, int cy,
			 struct box *viewport, int vx, int vy,
			 html_content *content)
{
	struct box *c;

	for (c = box->children; c; c = c->next) {
		if ((c->type == BOX_BLOCK || c->type == BOX_TABLE ||
				c->type == BOX_INLINE_BLOCK ||
				c->type == BOX_FLEX ||
				c->type == BOX_INLINE_FLEX) &&
				(css_computed_position(c->style) ==
						CSS_POSITION_ABSOLUTE ||
				 css_computed_position(c->style) ==
						CSS_POSITION_FIXED)) {
			/* CSS 2.1 10.1: the containing block of a fixed box
			 * is the viewport, not the html box; (vx, vy) is
			 * where "box" is in it */
			if (css_computed_position(c->style) ==
					CSS_POSITION_FIXED) {
				if (viewport->style != NULL) {
					c->flags |= FIXED_WITHIN;
				} else {
					c->flags &= ~FIXED_WITHIN;
					content->layout_has_fixed = true;
					hold_fixed(c->parent);
				}
				if (!layout_absolute(c, viewport,
						vx, vy, content))
					return false;
			} else if (containing_block == content->layout &&
					(containing_block->style == NULL ||
					 css_computed_position(
						containing_block->style) ==
						CSS_POSITION_STATIC)) {
				/* no positioned box around it: the initial
				 * containing block, the viewport's size at
				 * the page's corner (CSS 2.1 10.1) */
				if (!layout_absolute(c, viewport,
						vx, vy, content))
					return false;
			} else if (!layout_absolute(c, containing_block,
					cx, cy, content)) {
				return false;
			}
			if (!position_in(c, viewport, vx, vy, content))
				return false;
		} else if (c->style && (css_computed_position(c->style) ==
				CSS_POSITION_RELATIVE ||
				box_is_transformed(c))) {
			if (!position_in(c, viewport, vx, vy, content))
				return false;
		} else {
			int px, py;
			if (c->style && (css_computed_float(c->style) ==
						CSS_FLOAT_LEFT ||
					css_computed_float(c->style) ==
						CSS_FLOAT_RIGHT)) {
				/* Float x/y coords are relative to nearest
				 * ansestor with float_children, rather than
				 * relative to parent. Need to get x/y relative
				 * to parent */
				struct box *p;
				px = c->x;
				py = c->y;
				for (p = box->parent; p && !p->float_children;
						p = p->parent) {
					px -= p->x;
					py -= p->y;
				}
			} else {
				/* Not a float, so box x/y coords are relative
				 * to parent */
				px = c->x;
				py = c->y;
			}
			if (!layout_position_absolute(c, containing_block,
					cx + px, cy + py, viewport,
					vx + px, vy + py, content))
				return false;
		}
	}

	return true;
}


/**
 * Compute a box's relative offset as per CSS 2.1 9.4.3
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box	Box to compute relative offsets for.
 * \param  x	Receives relative offset in x.
 * \param  y	Receives relative offset in y.
 */
static void layout_compute_relative_offset(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		int *x,
		int *y)
{
	int left, right, top, bottom;
	struct box *containing_block;

	assert(box && box->parent && box->style &&
			css_computed_position(box->style) ==
			CSS_POSITION_RELATIVE);

	if (box->float_container &&
			(css_computed_float(box->style) == CSS_FLOAT_LEFT ||
			css_computed_float(box->style) == CSS_FLOAT_RIGHT)) {
		containing_block = box->float_container;
	} else {
		containing_block = box->parent;
	}

	layout_compute_offsets(unit_len_ctx, box, containing_block,
			&top, &right, &bottom, &left);

	if (left == AUTO && right == AUTO)
		left = right = 0;
	else if (left == AUTO)
		/* left is auto => computed = -right */
		left = -right;
	else if (right == AUTO)
		/* right is auto => computed = -left */
		right = -left;
	else {
		/* over constrained => examine direction property
		 * of containing block */
		if (containing_block->style &&
				css_computed_direction(
				containing_block->style) ==
				CSS_DIRECTION_RTL) {
			/* right wins */
			left = -right;
		} else {
			/* assume LTR in all other cases */
			right = -left;
		}
	}

	assert(left == -right);

	if (top == AUTO && bottom == AUTO) {
		top = bottom = 0;
	} else if (top == AUTO) {
		top = -bottom;
	} else {
		/* bottom is AUTO, or neither are AUTO */
		bottom = -top;
	}

	NSLOG(layout, DEBUG,  "left %i, right %i, top %i, bottom %i", left,
	      right, top, bottom);

	*x = left;
	*y = top;
}


/**
 * Adjust positions of relatively positioned and of transformed boxes.
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  root  box to adjust the position of
 * \param  fp    box which forms the block formatting context for children of
 *		 "root" which are floats
 * \param  fx    x offset due to intervening relatively positioned boxes
 *               between current box, "root", and the block formatting context
 *               box, "fp", for float children of "root"
 * \param  fy    y offset due to intervening relatively positioned boxes
 *               between current box, "root", and the block formatting context
 *               box, "fp", for float children of "root"
 * \param  rx    x offset of the relatively positioned boxes "root" is in,
 *               since the last fixed box: one in it is not moved by them
 * \param  ry    y offset of the same
 */
static void
layout_position_relative(
		const css_unit_ctx *unit_len_ctx,
		struct box *root,
		struct box *fp,
		int fx,
		int fy,
		int rx,
		int ry)
{
	struct box *box; /* for children of "root" */
	struct box *fn;  /* for block formatting context box for children of
			  * "box" */
	struct box *fc;  /* for float children of the block formatting context,
			  * "fp" */
	int x, y;	 /* for the offsets resulting from any relative
			  * positioning on the current block, or transform */
	bool transformed;
	int fnx, fny;    /* for affsets which apply to flat children of "box" */

	/**\todo ensure containing box is large enough after moving boxes */

	assert(root);

	/* Normal children */
	for (box = root->children; box; box = box->next) {

		if (box->type == BOX_TEXT)
			continue;

		/* Before the floats in it, which come below */
		box->flags &= ~(FLOAT_WITHIN | PAINTS_FLOATS);
		if (box->type == BOX_FLOAT_LEFT ||
				box->type == BOX_FLOAT_RIGHT) {
			struct box *painter = box_float_painter(box);

			if (painter != NULL) {
				box->flags |= FLOAT_WITHIN;
				painter->flags |= PAINTS_FLOATS;
			}
		}

		/* If relatively positioned, get offsets */
		if (box->style && css_computed_position(box->style) ==
				CSS_POSITION_RELATIVE)
			layout_compute_relative_offset(
					unit_len_ctx, box, &x, &y);
		else
			x = y = 0;
		transformed = box_is_transformed(box);
		if (transformed) {
			int tx, ty;

			box_transform_shift(unit_len_ctx, box, &tx, &ty);
			x += tx;
			y += ty;
		}

		/* Adjust float coordinates.
		 * (note float x and y are relative to their block formatting
		 * context box and not their parent) */
		if (box->style && (css_computed_float(box->style) ==
					CSS_FLOAT_LEFT ||
				css_computed_float(box->style) ==
					CSS_FLOAT_RIGHT) &&
				(fx != 0 || fy != 0)) {
			/* box is a float and there is a float offset to
			 * apply */
			for (fc = fp->float_children; fc; fc = fc->next_float) {
				if (box == fc->children) {
					/* Box is floated in the block
					 * formatting context block, fp.
					 * Apply float offsets. */
					box->x += fx;
					box->y += fy;
					fx = fy = 0;
				}
			}
		}

		if (box->float_children) {
			fn = box;
			fnx = fny = 0;
		} else {
			fn = fp;
			fnx = fx + x;
			fny = fy + y;
		}

		if (box->style && css_computed_position(box->style) ==
					CSS_POSITION_FIXED &&
				box->type != BOX_INLINE &&
				box->type != BOX_TEXT &&
				box->type != BOX_INLINE_END) {
			/* its containing block is the viewport, or a
			 * transformed box: rx and ry begin there */
			box->x += x - rx;
			box->y += y - ry;
			layout_position_relative(unit_len_ctx, box, fn,
					fnx, fny, 0, 0);
			continue;
		}

		/* recurse first */
		layout_position_relative(unit_len_ctx, box, fn, fnx, fny,
				transformed ? 0 : rx + x,
				transformed ? 0 : ry + y);

		/* Ignore things we're not interested in. */
		if (x == 0 && y == 0)
			continue;

		box->x += x;
		box->y += y;

		/* Handle INLINEs - their "children" are in fact
		 * the sibling boxes between the INLINE and
		 * INLINE_END boxes */
		if (box->type == BOX_INLINE && box->inline_end) {
			struct box *b;
			for (b = box->next; b && b != box->inline_end;
					b = b->next) {
				b->x += x;
				b->y += y;
			}
		}
	}
}


/**
 * Find a box's bounding box relative to itself, i.e. the box's border edge box
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box      box find bounding box of
 * \param  desc_x0  updated to left of box's bbox
 * \param  desc_y0  updated to top of box's bbox
 * \param  desc_x1  updated to right of box's bbox
 * \param  desc_y1  updated to bottom of box's bbox
 */
static void
layout_get_box_bbox(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		int *desc_x0, int *desc_y0,
		int *desc_x1, int *desc_y1)
{
	*desc_x0 = -box->border[LEFT].width;
	*desc_y0 = -box->border[TOP].width;
	*desc_x1 = box->padding[LEFT] + box->width + box->padding[RIGHT] +
			box->border[RIGHT].width;
	*desc_y1 = box->padding[TOP] + box->height + box->padding[BOTTOM] +
			box->border[BOTTOM].width;

	/* To stop the top of text getting clipped when css line-height is
	 * reduced, we increase the top of the descendant bbox. */
	if (box->type == BOX_BLOCK && box->style != NULL &&
			box_overflow_y(box) ==
					CSS_OVERFLOW_VISIBLE &&
			box->object == NULL) {
		css_fixed font_size = 0;
		css_unit font_unit = CSS_UNIT_PT;
		int text_height;

		css_computed_font_size(box->style, &font_size, &font_unit);
		text_height = css_unit_len2device_px(box->style, unit_len_ctx,
				font_size, font_unit);
		text_height = FIXTOINT(text_height * 3 / 4);
		*desc_y0 = (*desc_y0 < -text_height) ? *desc_y0 : -text_height;
	}
}


/**
 * Apply changes to box descendant_[xy][01] values due to given child.
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box      box to update
 * \param  child    a box, which may affect box's descendant bbox
 * \param  off_x    offset to apply to child->x coord to treat as child of box
 * \param  off_y    offset to apply to child->y coord to treat as child of box
 */
static void
layout_update_descendant_bbox(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		struct box *child,
		int off_x,
		int off_y)
{
	int child_desc_x0, child_desc_y0, child_desc_x1, child_desc_y1;

	/* get coordinates of child relative to box */
	int child_x = child->x - off_x;
	int child_y = child->y - off_y;

	bool html_object = (child->object &&
			content_get_type(child->object) == CONTENT_HTML);

	enum css_overflow_e overflow_x = CSS_OVERFLOW_VISIBLE;
	enum css_overflow_e overflow_y = CSS_OVERFLOW_VISIBLE;

	if (child->style != NULL) {
		overflow_x = box_overflow_x(child);
		overflow_y = box_overflow_y(child);
	}

	/* Get child's border edge */
	layout_get_box_bbox(unit_len_ctx, child,
			&child_desc_x0, &child_desc_y0,
			&child_desc_x1, &child_desc_y1);

	if (overflow_x == CSS_OVERFLOW_VISIBLE &&
			html_object == false) {
		/* get child's descendant bbox relative to box */
		child_desc_x0 = child->descendant_x0;
		child_desc_x1 = child->descendant_x1;
	}
	if (overflow_y == CSS_OVERFLOW_VISIBLE &&
			html_object == false) {
		/* get child's descendant bbox relative to box */
		child_desc_y0 = child->descendant_y0;
		child_desc_y1 = child->descendant_y1;
	}

	/* where a transform has it all go */
	if (box_is_transformed(child)) {
		struct box_transform t;
		struct rect r = { child_desc_x0, child_desc_y0,
				child_desc_x1, child_desc_y1 };

		if (box_transform_is_flat(unit_len_ctx, child))
			return;
		if (box_transform_rest(unit_len_ctx, child, 0, 0, 1, &t)) {
			box_transform_rect(&t, &r);
			child_desc_x0 = r.x0;
			child_desc_y0 = r.y0;
			child_desc_x1 = r.x1;
			child_desc_y1 = r.y1;
		}
	}

	child_desc_x0 += child_x;
	child_desc_y0 += child_y;
	child_desc_x1 += child_x;
	child_desc_y1 += child_y;

	/* increase box's descendant bbox to contain descendants */
	if (child_desc_x0 < box->descendant_x0)
		box->descendant_x0 = child_desc_x0;
	if (child_desc_y0 < box->descendant_y0)
		box->descendant_y0 = child_desc_y0;
	if (box->descendant_x1 < child_desc_x1)
		box->descendant_x1 = child_desc_x1;
	if (box->descendant_y1 < child_desc_y1)
		box->descendant_y1 = child_desc_y1;
}


/** Let the box that paints a float, and those it is in, reach as far as the
 * float does, whose place is in box, its container */
static void extend_to_float(const css_unit_ctx *unit_len_ctx, struct box *box,
		struct box *flt)
{
	struct box *b, *painter = box_float_painter(flt);
	int x = 0, y = 0;

	for (b = painter; b != NULL && b != box; b = b->parent) {
		x += b->x;
		y += b->y;
	}
	if (painter == NULL)
		return;
	layout_update_descendant_bbox(unit_len_ctx, painter, flt, x, y);
	/* those around it by where that shows: it can be transformed */
	for (b = painter; b != box && b->parent != NULL; b = b->parent)
		layout_update_descendant_bbox(unit_len_ctx, b->parent, b, 0, 0);
}


/** Which scrollbars a layout turns out to need */
struct bars {
	bool only_more;	/**< Leave those that are no longer needed */
	bool changed;	/**< Room was left for other ones */
};


/**
 * Recursively calculate the descendant_[xy][01] values for a laid-out box tree
 * and inform iframe browser windows of their size and position.
 *
 * \param  unit_len_ctx  Length conversion context
 * \param  box      tree of boxes to update
 * \param  bars     what is known of their scrollbars, updated
 */
static void layout_calculate_descendant_bboxes(
		const css_unit_ctx *unit_len_ctx,
		struct box *box, struct bars *bars)
{
	struct box *child;

	assert(box->width != UNKNOWN_WIDTH);
	assert(box->height != AUTO);
	/* assert((box->width >= 0) && (box->height >= 0)); */

	box->ink = html_shadow_reach(box->style, unit_len_ctx);

	/* Initialise box's descendant box to border edge box */
	layout_get_box_bbox(unit_len_ctx, box,
			&box->descendant_x0, &box->descendant_y0,
			&box->descendant_x1, &box->descendant_y1);

	/* Extend it to contain HTML contents if box is replaced */
	if (box->object && content_get_type(box->object) == CONTENT_HTML) {
		if (box->descendant_x1 < content_get_width(box->object))
			box->descendant_x1 = content_get_width(box->object);
		if (box->descendant_y1 < content_get_height(box->object))
			box->descendant_y1 = content_get_height(box->object);
	}

	if (box->iframe != NULL) {
		int x, y;
		box_coords(box, &x, &y);

		browser_window_set_position(box->iframe, x, y);
		browser_window_set_dimensions(box->iframe,
				box->width, box->height);
		browser_window_reformat(box->iframe, true,
				box->width, box->height);
	}

	if (box->type == BOX_INLINE || box->type == BOX_TEXT)
		return;

	if (box->type == BOX_INLINE_END) {
		box = box->inline_end;
		/* Layout did not place an object's fallback, only its end */
		for (child = lh__box_is_replace(box) ? box->inline_end :
				box->next; child; child = child->next) {
			if (child->type == BOX_FLOAT_LEFT ||
					child->type == BOX_FLOAT_RIGHT)
				continue;

			layout_update_descendant_bbox(unit_len_ctx, box, child,
					box->x, box->y);

			if (child == box->inline_end)
				break;
		}
		return;
	}

	if (box->object || (box->flags & REPLACE_DIM))
		/* Box's children aren't displayed if the box is replaced: an
		 * object that came is laid out without its fallback, which may
		 * have boxes no layout has given a width */
		return;

	for (child = box->children; child; child = child->next) {
		if (child->type == BOX_FLOAT_LEFT ||
				child->type == BOX_FLOAT_RIGHT)
			continue;

		layout_calculate_descendant_bboxes(unit_len_ctx, child, bars);
		box->ink = max(box->ink, child->ink);

		if (!(box->style && box_overflow_x(box) ==
				CSS_OVERFLOW_HIDDEN &&
				box_overflow_y(box) ==
				CSS_OVERFLOW_HIDDEN))
			layout_update_descendant_bbox(unit_len_ctx, box,
					child, 0, 0);

		/* As layout_line, on at a replaced inline's end */
		if (child->type == BOX_INLINE && child->inline_end &&
				lh__box_is_replace(child))
			child = child->inline_end->prev;
	}

	for (child = box->float_children; child; child = child->next_float) {
		assert(child->type == BOX_FLOAT_LEFT ||
				child->type == BOX_FLOAT_RIGHT);

		layout_calculate_descendant_bboxes(unit_len_ctx, child, bars);
		box->ink = max(box->ink, child->ink);

		layout_update_descendant_bbox(unit_len_ctx, box, child, 0, 0);
		if (child->flags & FLOAT_WITHIN)
			extend_to_float(unit_len_ctx, box, child);
	}

	if (box->list_marker) {
		child = box->list_marker;
		layout_calculate_descendant_bboxes(unit_len_ctx, child, bars);
		box->ink = max(box->ink, child->ink);

		layout_update_descendant_bbox(unit_len_ctx, box, child, 0, 0);
	}

	if (box_note_bars(unit_len_ctx, box, bars->only_more))
		bars->changed = true;
}


/** Whether the style of a box gives it a height that holds */
static bool has_height(const struct box *box)
{
	css_fixed height = 0;
	css_unit unit = CSS_UNIT_PX;

	return box->style != NULL && css_computed_height(box->style, &height,
			&unit) == CSS_HEIGHT_SET;
}

/** Lay the document out once, with room for the scrollbars that are known of */
static bool lay_out_once(html_content *content, int width, int height,
		struct bars *bars)
{
	bool ret;
	struct box *doc = content->layout;
	const struct gui_layout_table *font_func = content->font_func;
	int viewport_width = width;

	NSLOG(layout, DEBUG, "Doing layout to %ix%i of %s",
			width, height, nsurl_access(content_get_url(
					&content->base)));

	layout_minmax_block(doc, font_func, content);

	layout_block_find_dimensions(&content->unit_len_ctx,
			width, height, 0, 0, doc);
	doc->x = doc->margin[LEFT] + doc->border[LEFT].width;
	doc->y = doc->margin[TOP] + doc->border[TOP].width;
	width -= doc->margin[LEFT] + doc->border[LEFT].width +
			doc->padding[LEFT] + doc->padding[RIGHT] +
			doc->border[RIGHT].width + doc->margin[RIGHT];
	if (width < 0) {
		width = 0;
	}
	doc->width = width;

	ret = layout_block_context(doc, height, content);

	/* make <html> and <body> fill available height, unless they have one
	 * \todo only in quirks mode (HTML 15.3.2), once what is placed by the
	 * initial containing block is not placed by <html> */
	if (has_height(doc) == false && doc->y + doc->padding[TOP] + doc->height + doc->padding[BOTTOM] +
			doc->border[BOTTOM].width + doc->margin[BOTTOM] <
			height) {
		doc->height = height - (doc->y + doc->padding[TOP] +
				doc->padding[BOTTOM] +
				doc->border[BOTTOM].width +
				doc->margin[BOTTOM]);
		if (doc->children && has_height(doc->children) == false)
			doc->children->height = doc->height -
					(doc->children->margin[TOP] +
					 doc->children->border[TOP].width +
					 doc->children->padding[TOP] +
					 doc->children->padding[BOTTOM] +
					 doc->children->border[BOTTOM].width +
					 doc->children->margin[BOTTOM]);
	}

	layout_lists(content, doc);
	{
		/* the initial containing block, for fixed boxes (CSS 2.1
		 * 10.1): the window's width and height, at the page's
		 * top left corner */
		struct box viewport;
		memset(&viewport, 0, sizeof viewport);
		viewport.type = BOX_BLOCK;
		viewport.width = viewport_width;
		viewport.height = height;
		content->layout_has_fixed = false;
		if (box_is_transformed(doc))
			position_in(doc, &viewport, 0, 0, content);
		else
			layout_position_absolute(doc, doc, 0, 0, &viewport,
					doc->x, doc->y, content);
	}
	layout_position_relative(&content->unit_len_ctx, doc, doc, 0, 0, 0, 0);

	layout_calculate_descendant_bboxes(&content->unit_len_ctx, doc, bars);

	return ret;
}


/* exported function documented in html/layout.h */
bool layout_document(html_content *content, int width, int height)
{
	STAGE(LAYOUT);
	struct bars bars = { false, false };
	bool ret;

	/* What needs a scrollbar is known once it is laid out, but has less
	 * room beside one. It ends, as after the first time they only get
	 * more: each may have another one need its own. */
	do {
		bars.changed = false;
		ret = lay_out_once(content, width, height, &bars);
		bars.only_more = true;
	} while (ret && bars.changed);

	return ret;
}
