/*
 * Copyright 2003 James Bursa <bursa@users.sourceforge.net>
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
 * HTML layout private interface.
 */

#ifndef NETSURF_HTML_LAYOUT_INTERNAL_H
#define NETSURF_HTML_LAYOUT_INTERNAL_H

#define AUTO INT_MIN

/**
 * Layout a block formatting context.
 *
 * \param  block            BLOCK, INLINE_BLOCK, or TABLE_CELL to layout
 * \param  viewport_height  Height of viewport in pixels or -ve if unknown
 * \param  content          Memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 *
 * This function carries out layout of a block and its children, as described
 * in CSS 2.1 9.4.1.
 */
bool layout_block_context(
		struct box *block,
		int viewport_height,
		html_content *content);

/**
 * Layout a table.
 *
 * \param  table            table to layout
 * \param  available_width  width of containing block
 * \param  content          memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
bool layout_table(
		struct box *table,
		int available_width,
		html_content *content);

/**
 * Layout a flex container.
 *
 * \param[in] flex             table to layout
 * \param[in] available_width  width of containing block
 * \param[in] height           height given from outside, or AUTO
 * \param[in] content          memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
bool layout_flex(
		struct box *flex,
		int available_width,
		int height,
		html_content *content);

/** Layout a grid container, as layout_flex
 *
 * \param height  its height if it has been stretched, otherwise AUTO
 */
bool layout_grid(
		struct box *grid,
		int available_width,
		int height,
		html_content *content);

/**
 * Find the least and the greatest width of the contents of a grid container
 *
 * Those of its children have to be known.
 */
bool layout_minmax_grid(
		struct box *grid,
		const html_content *content,
		int *min_width,
		int *max_width);

/**
 * Layout an item of a flex or grid container, whose width is known
 *
 * \param height  its height if it has been stretched, otherwise AUTO; only a
 *                container in it looks at this
 */
bool layout_item_box(
		struct box *box,
		int available_width,
		int height,
		html_content *content);

/** Give an item that has been laid out another height */
bool layout_stretch_item(
		struct box *box,
		int height,
		html_content *content);

/** Find the size of an object from its own and the limits */
void layout_get_object_dimensions(
		const css_unit_ctx *unit_len_ctx,
		struct box *box,
		int *width, int *height,
		int min_width, int max_width,
		int min_height, int max_height);

typedef uint8_t (*css_len_func)(
		const css_computed_style *style,
		css_fixed *length, css_unit *unit);
typedef uint8_t (*css_border_width_px_func)(
		const css_computed_style *style,
		const css_unit_ctx *unit_ctx,
		int *px_out);
typedef uint8_t (*css_border_style_func)(
		const css_computed_style *style);
typedef uint8_t (*css_border_color_func)(
		const css_computed_style *style,
		css_color *color);

/** Array of per-side access functions for computed style margins. */
extern const css_len_func margin_funcs[4];

/** Array of per-side access functions for computed style paddings. */
extern const css_len_func padding_funcs[4];

/** Array of per-side access functions for border widths in device pixels. */
extern const css_border_width_px_func border_width_px_funcs[4];

/** Array of per-side access functions for computed style border styles. */
extern const css_border_style_func border_style_funcs[4];

/** Array of per-side access functions for computed style border colors. */
extern const css_border_color_func border_color_funcs[4];

/** Layout helper: Check whether box is a float. */
static inline bool lh__box_is_float_box(const struct box *b)
{
	return b->type == BOX_FLOAT_LEFT ||
	       b->type == BOX_FLOAT_RIGHT;
}

/** Layout helper: Check whether box takes part in inline flow. */
static inline bool lh__box_is_inline_flow(const struct box *b)
{
	return b->type == BOX_INLINE ||
	       b->type == BOX_INLINE_FLEX ||
	       b->type == BOX_INLINE_BLOCK ||
	       b->type == BOX_TEXT ||
	       b->type == BOX_INLINE_END;
}

/** Layout helper: Check whether box takes part in inline flow. */
static inline bool lh__box_is_flex_container(const struct box *b)
{
	return b->type == BOX_FLEX ||
	       b->type == BOX_INLINE_FLEX;
}

/** Layout helper: Check whether box is a grid container. */
static inline bool lh__box_is_grid_container(const struct box *b)
{
	uint8_t display;

	if (lh__box_is_flex_container(b) == false || b->style == NULL)
		return false;
	display = css_computed_display_static(b->style);
	return display == CSS_DISPLAY_GRID ||
	       display == CSS_DISPLAY_INLINE_GRID;
}

/** Layout helper: Check whether box takes part in inline flow. */
static inline bool lh__box_is_flex_item(const struct box *b)
{
	return (b->parent != NULL) && lh__box_is_flex_container(b->parent);
}

/** Layout helper: Check whether box is inline level. (Includes BR.) */
static inline bool lh__box_is_inline_level(const struct box *b)
{
	return lh__box_is_inline_flow(b) ||
	       b->type == BOX_BR;
}

/** Layout helper: Check whether box is inline level. (Includes BR, floats.) */
static inline bool lh__box_is_inline_content(const struct box *b)
{
	return lh__box_is_float_box(b) ||
	       lh__box_is_inline_level(b);
}

/** Layout helper: Check whether box is an object. */
static inline bool lh__box_is_object(const struct box *b)
{
	return b->object ||
	       (b->flags & (IFRAME | REPLACE_DIM));
}

/** Layout helper: Check whether box is replaced. */
static inline bool lh__box_is_replace(const struct box *b)
{
	return b->gadget ||
	       lh__box_is_object(b);
}

static inline bool lh__box_is_absolute(const struct box *b)
{
	return css_computed_position(b->style) == CSS_POSITION_ABSOLUTE ||
	       css_computed_position(b->style) == CSS_POSITION_FIXED;
}

/** Whether a box is among those of a line, but placed elsewhere */
static inline bool lh__box_is_off_line(const struct box *b)
{
	return (b->type == BOX_INLINE_BLOCK || b->type == BOX_INLINE_FLEX) &&
			b->style != NULL && lh__box_is_absolute(b);
}

static inline bool lh__flex_main_is_horizontal(const struct box *flex)
{
	const css_computed_style *style = flex->style;

	assert(style != NULL);

	switch (css_computed_flex_direction(style)) {
	default:                        /* Fallthrough. */
	case CSS_FLEX_DIRECTION_ROW:    /* Fallthrough. */
	case CSS_FLEX_DIRECTION_ROW_REVERSE:
		return true;
	case CSS_FLEX_DIRECTION_COLUMN: /* Fallthrough. */
	case CSS_FLEX_DIRECTION_COLUMN_REVERSE:
		return false;
	}
}

static inline bool lh__flex_direction_reversed(const struct box *flex)
{
	switch (css_computed_flex_direction(flex->style)) {
	default:                             /* Fallthrough. */
	case CSS_FLEX_DIRECTION_ROW_REVERSE: /* Fallthrough. */
	case CSS_FLEX_DIRECTION_COLUMN_REVERSE:
		return true;
	case CSS_FLEX_DIRECTION_ROW: /* Fallthrough. */
	case CSS_FLEX_DIRECTION_COLUMN:
		return false;
	}
}

static inline int lh__non_auto_margin(const struct box *b, enum box_side side)
{
	return (b->margin[side] == AUTO) ? 0 : b->margin[side];
}

static inline int lh__delta_outer_height(const struct box *b)
{
	return b->padding[TOP] +
	       b->padding[BOTTOM] +
	       b->border[TOP].width +
	       b->border[BOTTOM].width +
	       lh__non_auto_margin(b, TOP) +
	       lh__non_auto_margin(b, BOTTOM);
}

static inline int lh__delta_outer_width(const struct box *b)
{
	return b->padding[LEFT] +
	       b->padding[RIGHT] +
	       b->border[LEFT].width +
	       b->border[RIGHT].width +
	       lh__non_auto_margin(b, LEFT) +
	       lh__non_auto_margin(b, RIGHT);
}

static inline int lh__delta_outer_main(
		const struct box *flex,
		const struct box *b)
{
	if (lh__flex_main_is_horizontal(flex)) {
		return lh__delta_outer_width(b);
	} else {
		return lh__delta_outer_height(b);
	}
}

static inline int lh__delta_outer_cross(
		const struct box *flex,
		const struct box *b)
{
	if (lh__flex_main_is_horizontal(flex) == false) {
		return lh__delta_outer_width(b);
	} else {
		return lh__delta_outer_height(b);
	}
}

static inline int *lh__box_size_main_ptr(
		bool horizontal,
		struct box *b)
{
	return horizontal ? &b->width : &b->height;
}

static inline int *lh__box_size_cross_ptr(
		bool horizontal,
		struct box *b)
{
	return horizontal ? &b->height : &b->width;
}

static inline int lh__box_size_main(
		bool horizontal,
		const struct box *b)
{
	return horizontal ? b->width : b->height;
}

static inline int lh__box_size_cross(
		bool horizontal,
		const struct box *b)
{
	return horizontal ? b->height : b->width;
}

static inline bool lh__box_size_cross_is_auto(
		bool horizontal,
		struct box *b)
{
	css_fixed length;
	css_unit unit;

	if (horizontal) {
		return css_computed_height(b->style,
				&length, &unit) == CSS_HEIGHT_AUTO;
	} else {
		return css_computed_width(b->style,
				&length, &unit) == CSS_WIDTH_AUTO;
	}
}

enum axis_e { COLUMNS, ROWS };

/**
 * The gap between the columns or rows of a flex or grid container
 *
 * \param size  Of the container on this axis, negative if not known
 */
static inline int lh__gap(
		const struct box *b,
		const css_unit_ctx *unit_len_ctx,
		enum axis_e axis,
		int size)
{
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	if (axis == COLUMNS ?
			css_computed_column_gap(b->style, &value, &unit) !=
				CSS_COLUMN_GAP_SET :
			css_computed_row_gap(b->style, &value, &unit) !=
				CSS_ROW_GAP_SET)
		return 0;
	if (unit == CSS_UNIT_PCT)
		return size < 0 ? 0 : FPCT_OF_INT_TOINT(value, size);
	return FIXTOINT(css_unit_len2device_px(b->style, unit_len_ctx, value,
			unit));
}

static inline enum css_align_self_e lh__box_align_self(
		const struct box *flex,
		const struct box *item)
{
	enum css_align_self_e align_self = css_computed_align_self(item->style);

	if (align_self == CSS_ALIGN_SELF_AUTO) {
		align_self = css_computed_align_items(flex->style);
	}

	return align_self;
}

/**
 * Determine width of margin, borders, and padding on one side of a box.
 *
 * \param unit_len_ctx  CSS length conversion context for document
 * \param style    style to measure
 * \param side     side of box to measure
 * \param margin   whether margin width is required
 * \param border   whether border width is required
 * \param padding  whether padding width is required
 * \param fixed    increased by sum of fixed margin, border, and padding
 * \param frac     increased by sum of fractional margin and padding
 */
static inline void calculate_mbp_width(
		const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style,
		unsigned int side,
		bool margin,
		bool border,
		bool padding,
		int *fixed,
		float *frac)
{
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;

	assert(style);

	/* margin */
	if (margin) {
		enum css_margin_e type;

		type = margin_funcs[side](style, &value, &unit);
		if (type == CSS_MARGIN_SET) {
			if (unit == CSS_UNIT_PCT) {
				*frac += FIXTOFLT(FDIV(value, F_100));
			} else {
				*fixed += FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		}
	}

	/* border */
	if (border) {
		int width = 0;

		border_width_px_funcs[side](style, unit_len_ctx, &width);
		*fixed += width;
	}

	/* padding */
	if (padding) {
		padding_funcs[side](style, &value, &unit);
		if (unit == CSS_UNIT_PCT) {
			*frac += FIXTOFLT(FDIV(value, F_100));
		} else {
			*fixed += FIXTOINT(css_unit_len2device_px(
					style, unit_len_ctx,
					value, unit));
		}
	}
}

/**
 * Adjust a specified width or height for the box-sizing property.
 *
 * This turns the specified dimension into a content-box dimension.
 *
 * \param  unit_len_ctx          Length conversion context
 * \param  box		    gadget to adjust dimensions of
 * \param  available_width  width of containing block
 * \param  setwidth	    set true if the dimension to be tweaked is a width,
 *				else set false for a height
 * \param  dimension	    current value for given width/height dimension.
 *				updated to new value after consideration of
 *				gadget properties.
 */
static inline void layout_handle_box_sizing(
		const css_unit_ctx *unit_len_ctx,
		const struct box *box,
		int available_width,
		bool setwidth,
		int *dimension)
{
	enum css_box_sizing_e bs;

	assert(box && box->style);

	bs = css_computed_box_sizing(box->style);

	if (bs == CSS_BOX_SIZING_BORDER_BOX) {
		int orig = *dimension;
		int fixed = 0;
		float frac = 0;

		calculate_mbp_width(unit_len_ctx, box->style,
				setwidth ? LEFT : TOP,
				false, true, true, &fixed, &frac);
		calculate_mbp_width(unit_len_ctx, box->style,
				setwidth ? RIGHT : BOTTOM,
				false, true, true, &fixed, &frac);
		orig -= frac * available_width + fixed;
		*dimension = orig > 0 ? orig : 0;
	}
}

/** What a height in percent of a box is of, or AUTO (CSS 2.1 10.5) */
static inline int lh__percent_height_base(const struct box *box,
		int viewport_height)
{
	const struct box *around = NULL;
	css_fixed f = 0;
	css_unit u = CSS_UNIT_PX;
	bool absolute = box->style != NULL && lh__box_is_absolute(box);

	if (absolute && box->parent != NULL) {
		around = box->float_container;
	} else if (box->style != NULL && box->float_container &&
			(css_computed_float(box->style) == CSS_FLOAT_LEFT ||
			css_computed_float(box->style) == CSS_FLOAT_RIGHT)) {
		assert(box->parent && box->parent->parent &&
				box->parent->parent->parent);
		around = box->parent->parent->parent;
	} else if (box->parent != NULL) {
		around = box->parent->type == BOX_INLINE_CONTAINER ?
				box->parent->parent : box->parent;
	}

	if (around != NULL && around->height != AUTO &&
			(absolute || (around->flags & HEIGHT_GIVEN) != 0 ||
			(around->style != NULL &&
			css_computed_height(around->style, &f, &u) ==
					CSS_HEIGHT_SET)))
		return around->height;
	/* the root element, or its child */
	if ((box->parent == NULL || box->parent->parent == NULL) &&
			viewport_height >= 0)
		return viewport_height;
	return AUTO;
}

/** Whether a type of css_computed_width() is one of those by the contents */
static inline bool lh__is_width_of_contents(uint8_t type)
{
	return type == CSS_WIDTH_FIT_CONTENT || type == CSS_WIDTH_MAX_CONTENT ||
			type == CSS_WIDTH_MIN_CONTENT;
}

/** Whether a box is a control that is as wide as it likes, not as something in
 * it: layout gives it a width where that is auto */
static inline bool lh__is_field(const struct box *box)
{
	return box->gadget != NULL && (box->gadget->type == GADGET_TEXTBOX ||
			box->gadget->type == GADGET_PASSWORD ||
			box->gadget->type == GADGET_FILE ||
			box->gadget->type == GADGET_TEXTAREA);
}

/** The content width of such a box (CSS Sizing 3, 5.1) */
static inline int lh__width_of_contents(const css_unit_ctx *unit_len_ctx,
		const struct box *box, uint8_t type, int available_width)
{
	int outer = 0, width;
	float frac = 0;

	calculate_mbp_width(unit_len_ctx, box->style, LEFT, true, true, true,
			&outer, &frac);
	calculate_mbp_width(unit_len_ctx, box->style, RIGHT, true, true, true,
			&outer, &frac);
	outer += frac * available_width;
	width = type == CSS_WIDTH_MIN_CONTENT ? box->min_width : box->max_width;
	if (type == CSS_WIDTH_FIT_CONTENT && available_width >= 0)
		width = min(max(box->min_width, available_width), width);
	return max(width - outer, 0);
}

/**
 * Calculate width, height, and thickness of margins, paddings, and borders.
 *
 * \param  unit_len_ctx     Length conversion context
 * \param  available_width  width of containing block
 * \param  viewport_height  height of viewport in pixels or -ve if unknown
 * \param  box              current box
 * \param  style            style giving width, height, margins, paddings,
 *                          and borders
 * \param  width            updated to width, may be NULL
 * \param  height           updated to height, may be NULL
 * \param  max_width        updated to max-width, may be NULL
 * \param  min_width        updated to min-width, may be NULL
 * \param  max_height       updated to max-height, may be NULL
 * \param  min_height       updated to min-height, may be NULL
 * \param  margin           filled with margins, may be NULL
 * \param  padding          filled with paddings, may be NULL
 * \param  border           filled with border widths, may be NULL
 */
static inline void layout_find_dimensions(
		const css_unit_ctx *unit_len_ctx,
		int available_width,
		int viewport_height,
		const struct box *box,
		const css_computed_style *style,
		int *width,
		int *height,
		int *max_width,
		int *min_width,
		int *max_height,
		int *min_height,
		int margin[4],
		int padding[4],
		struct box_border border[4])
{
	unsigned int i;
	int bar;

	if (width) {
		uint8_t type = css_computed_width_px(style, unit_len_ctx,
				available_width, width);

		if (type == CSS_WIDTH_SET) {
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, true, width);
		} else if (lh__is_width_of_contents(type) &&
				lh__is_field(box) == false &&
				box->max_width != UNKNOWN_MAX_WIDTH) {
			*width = lh__width_of_contents(unit_len_ctx, box,
					type, available_width);
		} else {
			*width = AUTO;
		}
	}

	if (height) {
		enum css_height_e htype;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		htype = css_computed_height(style, &value, &unit);

		if (htype == CSS_HEIGHT_SET) {
			if (unit == CSS_UNIT_PCT) {
				int base = lh__percent_height_base(box,
						viewport_height);

				/* where that is not known, it is auto */
				*height = base == AUTO ? AUTO :
						FPCT_OF_INT_TOINT(value, base);
			} else {
				*height = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		} else {
			*height = AUTO;
		}

		if (*height != AUTO) {
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, false, height);
		}
	}

	if (width && height) {
		css_fixed ar_w, ar_h;
		uint8_t ar_type = css_computed_aspect_ratio(style,
				&ar_w, &ar_h);
		if (ar_type == CSS_ASPECT_RATIO_RATIO &&
				ar_w > 0 && ar_h > 0) {
			if (*width == AUTO && *height != AUTO) {
				*width = (int64_t) *height * ar_w / ar_h;
			} else if (*height == AUTO && *width != AUTO) {
				*height = (int64_t) *width * ar_h / ar_w;
			}
		}
	}

	/* An image still coming has no size of its own yet */
	if (box != NULL && (box->flags & PENDING_DIM)) {
		if (width && *width == AUTO)
			*width = 0;
		if (height && *height == AUTO)
			*height = 0;
	}

	if (max_width) {
		enum css_max_width_e type;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		type = css_computed_max_width(style, &value, &unit);

		if (type == CSS_MAX_WIDTH_SET) {
			if (unit == CSS_UNIT_PCT) {
				*max_width = FPCT_OF_INT_TOINT(value,
						available_width);
			} else {
				*max_width = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		} else {
			/* Inadmissible */
			*max_width = -1;
		}

		if (*max_width != -1) {
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, true, max_width);
		}
	}

	if (min_width) {
		enum css_min_width_e type;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		type = ns_computed_min_width(style, &value, &unit);

		if (type == CSS_MIN_WIDTH_SET) {
			if (unit == CSS_UNIT_PCT) {
				*min_width = FPCT_OF_INT_TOINT(value,
						available_width);
			} else {
				*min_width = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		} else {
			/* Inadmissible */
			*min_width = 0;
		}

		if (*min_width != 0) {
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, true, min_width);
		}
	}

	if (max_height) {
		enum css_max_height_e type;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		type = css_computed_max_height(style, &value, &unit);

		if (type == CSS_MAX_HEIGHT_SET) {
			if (unit == CSS_UNIT_PCT) {
				int base = lh__percent_height_base(box,
						viewport_height);

				*max_height = base == AUTO ? -1 :
						FPCT_OF_INT_TOINT(value, base);
			} else {
				*max_height = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		} else {
			/* Inadmissible */
			*max_height = -1;
		}
		if (*max_height != -1)
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, false, max_height);
	}

	if (min_height) {
		enum css_min_height_e type;
		css_fixed value = 0;
		css_unit unit = CSS_UNIT_PX;

		type = ns_computed_min_height(style, &value, &unit);

		if (type == CSS_MIN_HEIGHT_SET) {
			if (unit == CSS_UNIT_PCT) {
				int base = lh__percent_height_base(box,
						viewport_height);

				*min_height = base == AUTO ? 0 :
						FPCT_OF_INT_TOINT(value, base);
			} else {
				*min_height = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		} else {
			/* Inadmissible */
			*min_height = 0;
		}
		if (*min_height != 0)
			layout_handle_box_sizing(unit_len_ctx, box,
					available_width, false, min_height);
	}

	/* A height by the ratio goes with the width there will be */
	if ((box->flags & RATIO_DIM) && width && height && max_width &&
			*max_width >= 0 && *width > *max_width) {
		css_fixed ar_w, ar_h;

		css_computed_aspect_ratio(style, &ar_w, &ar_h);
		*height = (int64_t) *max_width * ar_h / ar_w;
	}

	for (i = 0; i != 4; i++) {
		if (margin) {
			enum css_margin_e type = CSS_MARGIN_AUTO;
			css_fixed value = 0;
			css_unit unit = CSS_UNIT_PX;

			type = margin_funcs[i](style, &value, &unit);

			if (type == CSS_MARGIN_SET) {
				if (unit == CSS_UNIT_PCT) {
					margin[i] = FPCT_OF_INT_TOINT(value,
							available_width);
				} else {
					margin[i] = FIXTOINT(css_unit_len2device_px(
							style, unit_len_ctx,
							value, unit));
				}
			} else {
				margin[i] = AUTO;
			}
		}

		if (padding) {
			css_fixed value = 0;
			css_unit unit = CSS_UNIT_PX;

			padding_funcs[i](style, &value, &unit);

			if (unit == CSS_UNIT_PCT) {
				padding[i] = FPCT_OF_INT_TOINT(value,
						available_width);
			} else {
				padding[i] = FIXTOINT(css_unit_len2device_px(
						style, unit_len_ctx,
						value, unit));
			}
		}

		/* Table cell borders are populated in table.c */
		if (border && box->type != BOX_TABLE_CELL) {
			css_color color = 0;
			int width = 0;

			border_width_px_funcs[i](style, unit_len_ctx, &width);
			border_color_funcs[i](style, &color);

			border[i].style = border_style_funcs[i](style);
			border[i].c = color;
			border[i].width = width;

			/* Special case for border-collapse: make all borders
			 * on table/table-row-group/table-row zero width. */
			if (css_computed_border_collapse(style) ==
					CSS_BORDER_COLLAPSE_COLLAPSE &&
					(box->type == BOX_TABLE ||
					 box->type == BOX_TABLE_ROW_GROUP ||
					 box->type == BOX_TABLE_ROW))
				border[i].width = 0;
		}
	}

	/* A scrollbar is between the padding and the border and takes its
	 * room from a size that is given (CSS Overflow 3, 3.2) */
	bar = box_bar_room(box, RIGHT);
	if (bar != 0) {
		if (width && *width != AUTO)
			*width = max(*width - bar, 0);
		if (max_width && *max_width != -1)
			*max_width = max(*max_width - bar, 0);
		if (min_width)
			*min_width = max(*min_width - bar, 0);
		if (padding)
			padding[RIGHT] += bar;
	}
	bar = box_bar_room(box, BOTTOM);
	if (bar != 0) {
		if (height && *height != AUTO)
			*height = max(*height - bar, 0);
		if (max_height && *max_height != -1)
			*max_height = max(*max_height - bar, 0);
		if (min_height)
			*min_height = max(*min_height - bar, 0);
		if (padding)
			padding[BOTTOM] += bar;
	}
}

#endif
