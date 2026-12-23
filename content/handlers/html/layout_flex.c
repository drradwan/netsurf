/*
 * Copyright 2022 Michael Drake <tlsa@netsurf-browser.org>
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
 * HTML layout implementation: display: flex.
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
 *
 * The steps are those of CSS Flexbox 1, 9. Not here: baselines, with which an
 * item is in the middle of its line.
 */

#include <stdlib.h>
#include <string.h>

#include "utils/log.h"
#include "utils/utils.h"
#include "netsurf/content.h"

#include "html/box.h"
#include "html/html.h"
#include "html/private.h"
#include "html/box_inspect.h"
#include "html/form_internal.h"
#include "html/layout_internal.h"

/** No limit to the size of an item */
#define UNLIMITED INT_MAX

/**
 * Flex item data. The main sizes are those of the margin box, in which auto
 * margins count as 0.
 */
struct flex_item_data {
	struct box *box;
	int32_t order;
	size_t index;

	css_fixed shrink;
	css_fixed grow;

	int base_size;
	int main_size;		/**< hypothetical, between the limits */
	int target_main_size;
	int min_main;
	int max_main;

	/** Of the content box; the maximum is negative if there is none */
	int min_width, max_width;
	int min_height, max_height;

	bool freeze;
	int violation;
};

/**
 * Flex line data
 */
struct flex_line_data {
	size_t first;
	size_t count;
	int cross_size;
	int pos;
};

/**
 * Flex layout context
 */
struct flex_ctx {
	html_content *content;
	struct box *flex;
	const css_unit_ctx *unit_len_ctx;

	bool horizontal;
	bool main_reversed;
	enum css_flex_wrap_e wrap;

	int available_width;
	int available_main;	/**< AUTO if it depends on the items */
	int available_cross;	/**< likewise */
	int main_gap;
	int cross_gap;

	struct flex_item_data *item;
	size_t items;
	struct flex_line_data *line;
	size_t lines;
};

static bool layout_container(struct box *flex, int available_width, int height,
		html_content *content);

/* Documented in layout_internal.h */
bool layout_item_box(struct box *b, int available_width, int height,
		html_content *content)
{
	bool success;

	switch (b->type) {
	case BOX_BLOCK:
		success = layout_block_context(b, -1, content);
		break;
	case BOX_TABLE:
		b->float_container = b->parent;
		success = layout_table(b, available_width, content);
		b->float_container = NULL;
		break;
	case BOX_FLEX:
		b->float_container = b->parent;
		success = layout_container(b, available_width, height,
				content);
		b->float_container = NULL;
		break;
	default:
		assert(0 && "Bad flex item back type");
		success = false;
		break;
	}

	if (!success) {
		NSLOG(flex, ERROR, "box %p: layout failed", b);
	}

	return success;
}

/** Whether something in a block is by the height of that */
static bool has_part_of_height(const struct box *b)
{
	const struct box *c;

	for (c = b->children; c != NULL; c = c->next) {
		css_fixed v = 0;
		css_unit unit = CSS_UNIT_PX;

		if (c->style != NULL && ((css_computed_height(c->style, &v,
				&unit) == CSS_HEIGHT_SET &&
				unit == CSS_UNIT_PCT) ||
				(css_computed_min_height(c->style, &v,
				&unit) == CSS_MIN_HEIGHT_SET &&
				unit == CSS_UNIT_PCT && v != 0)))
			return true;
	}
	return false;
}

/* Documented in layout_internal.h */
bool layout_stretch_item(struct box *b, int height, html_content *content)
{
	/* Little in a block that is no control depends on a height its style
	 * does not give (Flexbox 9.8), so
	 * it need not be laid out again: containers in containers would be
	 * laid out twice as often with each level */
	if (b->type != BOX_BLOCK || b->gadget != NULL ||
			has_part_of_height(b)) {
		bool done;

		b->height = height;
		b->flags |= HEIGHT_GIVEN;
		done = layout_item_box(b, b->width, height, content);
		b->flags &= ~HEIGHT_GIVEN;
		if (done == false)
			return false;
	}
	b->height = height;
	return true;
}

/** Whether an item fills its line if nothing gives its cross size */
static bool layout_flex__is_stretched(const struct flex_ctx *ctx,
		struct box *b)
{
	enum css_align_self_e align = lh__box_align_self(ctx->flex, b);
	css_fixed w, h;

	if (align != CSS_ALIGN_SELF_STRETCH || lh__box_is_object(b) ||
			(b->gadget != NULL &&
			(b->gadget->type == GADGET_CHECKBOX ||
			b->gadget->type == GADGET_RADIO)) ||
			lh__box_size_cross_is_auto(ctx->horizontal, b) ==
				false ||
			css_computed_aspect_ratio(b->style, &w, &h) ==
				CSS_ASPECT_RATIO_RATIO)
		return false;
	return ctx->horizontal ?
			b->margin[TOP] != AUTO && b->margin[BOTTOM] != AUTO :
			b->margin[LEFT] != AUTO && b->margin[RIGHT] != AUTO;
}

static int layout_flex__clamp(int size, int min_size, int max_size)
{
	if (max_size >= 0 && size > max_size)
		size = max_size;
	return max(size, max(min_size, 0));
}

/** Lay out an item at its width; its height is then known and within limits */
static bool layout_flex__item(struct flex_ctx *ctx,
		struct flex_item_data *item, int height)
{
	struct box *b = item->box;

	b->height = height;
	if (layout_item_box(b, b->width, AUTO, ctx->content) == false)
		return false;
	if (b->height == AUTO)
		b->height = 0;
	b->height = layout_flex__clamp(b->height, item->min_height,
			item->max_height);
	return true;
}

/** The length of flex-basis for the margin box, or AUTO if it is as content or
 * width say */
static int layout_flex__basis(const struct flex_ctx *ctx, const struct box *b,
		int outer, bool *is_content)
{
	css_fixed length = 0;
	css_unit unit = CSS_UNIT_PX;
	uint8_t type = css_computed_flex_basis(b->style, &length, &unit);
	int size;

	*is_content = type == CSS_FLEX_BASIS_CONTENT;
	if (type != CSS_FLEX_BASIS_SET)
		return AUTO;
	if (unit == CSS_UNIT_PCT) {
		if (ctx->available_main == AUTO) {
			*is_content = true;
			return AUTO;
		}
		size = FPCT_OF_INT_TOINT(length, ctx->available_main);
	} else {
		size = FIXTOINT(css_unit_len2device_px(b->style,
				ctx->unit_len_ctx, length, unit));
	}
	layout_handle_box_sizing(ctx->unit_len_ctx, b, ctx->available_width,
			ctx->horizontal, &size);
	/* outer has the scrollbar, which is within that length */
	if (ctx->horizontal)
		size = max(size - box_bar_room(b, RIGHT), 0);
	return size + outer;
}

/**
 * Find the base size of an item and its limits (steps 3 and 4.5)
 *
 * In a column, the item is laid out for this.
 */
static bool layout_flex__size_item(struct flex_ctx *ctx,
		struct flex_item_data *item)
{
	struct box *b = item->box;
	int width, height, outer, least;
	bool is_content;

	b->float_container = b->parent;
	layout_find_dimensions(ctx->unit_len_ctx, ctx->available_width, -1,
			b, b->style, &width, &height,
			&item->max_width, &item->min_width,
			&item->max_height, &item->min_height,
			b->margin, b->padding, b->border);
	b->float_container = NULL;
	b->height = height;

	if (b->object != NULL && (b->flags & REPLACE_DIM) == 0 &&
			content_get_type(b->object) != CONTENT_HTML) {
		int object_height = height;

		layout_get_object_dimensions(ctx->unit_len_ctx,
				b, &width, &object_height,
				item->min_width, item->max_width,
				item->min_height, item->max_height);
	}

	css_computed_flex_shrink(b->style, &item->shrink);
	css_computed_flex_grow(b->style, &item->grow);

	if (ctx->horizontal) {
		outer = lh__delta_outer_width(b);
		item->base_size = layout_flex__basis(ctx, b, outer,
				&is_content);
		if (item->base_size == AUTO)
			item->base_size = is_content || width == AUTO ?
					b->max_width : width + outer;
		item->min_main = item->min_width + outer;
		item->max_main = item->max_width < 0 ? UNLIMITED :
				item->max_width + outer;
		if (css_computed_min_width_is_auto(b->style) &&
				box_overflow_x(b) ==
				CSS_OVERFLOW_VISIBLE) {
			least = b->min_width;
			if (width != AUTO)
				least = min(least, width + outer);
			item->min_main = min(least, item->max_main);
		}
		b->width = width;
	} else {
		outer = lh__delta_outer_width(b);
		if (width == AUTO && ctx->wrap == CSS_FLEX_WRAP_NOWRAP &&
				layout_flex__is_stretched(ctx, b))
			width = ctx->available_width - outer;
		else if (width == AUTO)
			width = min(max(b->min_width, ctx->available_width),
					b->max_width) - outer;
		b->width = layout_flex__clamp(width, item->min_width,
				item->max_width);
		if (layout_flex__item(ctx, item, height) == false)
			return false;

		outer = lh__delta_outer_height(b);
		item->base_size = layout_flex__basis(ctx, b, outer,
				&is_content);
		if (item->base_size == AUTO)
			item->base_size = b->height + outer;
		item->min_main = item->min_height + outer;
		item->max_main = item->max_height < 0 ? UNLIMITED :
				item->max_height + outer;
		/* What the content of one with a height needs is not known */
		if (height == AUTO && item->min_height == 0 &&
				box_overflow_y(b) ==
				CSS_OVERFLOW_VISIBLE)
			item->min_main = min(b->height + outer,
					item->max_main);
	}
	item->base_size = max(item->base_size, outer);
	item->main_size = max(min(item->base_size, item->max_main),
			item->min_main);
	item->target_main_size = item->main_size;
	return true;
}

static int layout_flex__compare_order(const void *a, const void *b)
{
	const struct flex_item_data *x = a, *y = b;

	if (x->order != y->order)
		return x->order < y->order ? -1 : 1;
	return x->index < y->index ? -1 : 1;
}

/** Find the items; positioned boxes are not among them */
static bool layout_flex__find_items(struct flex_ctx *ctx)
{
	struct box *b;

	ctx->item = calloc(max(box_count_children(ctx->flex), 1),
			sizeof(*ctx->item));
	if (ctx->item == NULL)
		return false;
	for (b = ctx->flex->children; b != NULL; b = b->next) {
		struct flex_item_data *item = &ctx->item[ctx->items];

		if (lh__box_is_absolute(b)) {
			b->x = ctx->flex->padding[LEFT];
			b->y = ctx->flex->padding[TOP];
			continue;
		}
		item->box = b;
		item->index = ctx->items++;
		css_computed_order(b->style, &item->order);
		if (layout_flex__size_item(ctx, item) == false)
			return false;
	}
	qsort(ctx->item, ctx->items, sizeof(*ctx->item),
			layout_flex__compare_order);
	return true;
}

/** Collect the items into lines (step 5) */
static bool layout_flex__collect_lines(struct flex_ctx *ctx)
{
	struct flex_line_data *line = NULL;
	size_t i;
	int used = 0;

	/* No more lines than items */
	ctx->line = calloc(max(ctx->items, 1), sizeof(*ctx->line));
	if (ctx->line == NULL)
		return false;
	for (i = 0; i < ctx->items; i++) {
		int size = ctx->item[i].main_size;

		if (line == NULL || (ctx->wrap != CSS_FLEX_WRAP_NOWRAP &&
				ctx->available_main != AUTO &&
				used + ctx->main_gap + size >
				ctx->available_main)) {
			line = &ctx->line[ctx->lines++];
			line->first = i;
			used = 0;
		} else {
			used += ctx->main_gap;
		}
		used += size;
		line->count++;
	}
	return true;
}

/** What is left of the main size of a line, with the gaps */
static int layout_flex__free_main(const struct flex_ctx *ctx,
		const struct flex_line_data *line)
{
	int left = ctx->available_main;
	size_t i;

	if (line->count > 1)
		left -= (line->count - 1) * ctx->main_gap;
	for (i = line->first; i < line->first + line->count; i++)
		left -= ctx->item[i].target_main_size;
	return left;
}

/** Resolve the flexible lengths of a line (9.7) */
static void layout_flex__resolve_line(struct flex_ctx *ctx,
		const struct flex_line_data *line)
{
	struct flex_item_data *item = &ctx->item[line->first];
	size_t i, unfrozen = 0;
	int initial_free = 0;
	bool grow;

	if (ctx->available_main == AUTO)
		return;
	grow = layout_flex__free_main(ctx, line) > 0;

	for (i = 0; i < line->count; i++) {
		item[i].freeze = grow ? item[i].grow == 0 ||
				item[i].base_size > item[i].main_size :
				item[i].shrink == 0 ||
				item[i].base_size < item[i].main_size;
		if (item[i].freeze == false) {
			item[i].target_main_size = item[i].base_size;
			unfrozen++;
		}
	}
	initial_free = layout_flex__free_main(ctx, line);

	while (unfrozen > 0) {
		int64_t factors = 0, weights = 0, done = 0;
		int left, shared = 0, violations = 0;

		for (i = 0; i < line->count; i++) {
			if (item[i].freeze)
				continue;
			item[i].target_main_size = item[i].base_size;
			factors += grow ? item[i].grow : item[i].shrink;
			weights += grow ? item[i].grow :
					(int64_t) item[i].shrink *
					item[i].base_size;
		}
		left = layout_flex__free_main(ctx, line);
		if (factors < F_1) {
			int part = initial_free * factors / F_1;

			if (abs(part) < abs(left))
				left = part;
		}
		for (i = 0; i < line->count; i++) {
			struct flex_item_data *it = &item[i];
			int size, part;

			if (it->freeze)
				continue;
			if (weights > 0 && (left > 0) == grow) {
				/* Of the sum so far, so that no pixel is
				 * lost to rounding */
				done += grow ? it->grow : (int64_t)
						it->shrink * it->base_size;
				part = left * done / weights - shared;
				shared += part;
				it->target_main_size += part;
			}
			size = max(min(it->target_main_size, it->max_main),
					it->min_main);
			it->violation = size - it->target_main_size;
			it->target_main_size = size;
			violations += it->violation;
		}
		for (i = 0; i < line->count; i++) {
			if (item[i].freeze == false && (violations == 0 ||
					(violations > 0 &&
						item[i].violation > 0) ||
					(violations < 0 &&
						item[i].violation < 0))) {
				item[i].freeze = true;
				unfrozen--;
			}
		}
	}
}

/** Whether the height that an item is stretched to is known before its own:
 * then it is laid out once, or items in items would be twice as often with
 * each level */
static bool layout_flex__fills_line(const struct flex_ctx *ctx,
		const struct flex_item_data *item)
{
	return ctx->wrap == CSS_FLEX_WRAP_NOWRAP &&
			ctx->available_cross != AUTO &&
			item->box->type != BOX_TABLE &&
			layout_flex__is_stretched(ctx, item->box);
}

static bool layout_flex__item_of_height(struct flex_ctx *ctx,
		const struct flex_item_data *item)
{
	struct box *b = item->box;
	int height = layout_flex__clamp(ctx->available_cross -
			lh__delta_outer_height(b), item->min_height,
			item->max_height);
	bool done;

	b->height = height;
	b->flags |= HEIGHT_GIVEN;
	done = layout_item_box(b, b->width, height, ctx->content);
	b->flags &= ~HEIGHT_GIVEN;
	b->height = height;
	return done;
}

/** Give the items of a line their main size, and find its cross size */
static bool layout_flex__size_line(struct flex_ctx *ctx,
		struct flex_line_data *line)
{
	size_t i;

	for (i = line->first; i < line->first + line->count; i++) {
		struct flex_item_data *item = &ctx->item[i];
		struct box *b = item->box;
		int size;

		if (ctx->horizontal) {
			b->width = max(item->target_main_size -
					lh__delta_outer_width(b), 0);
			if (layout_flex__fills_line(ctx, item) ?
					layout_flex__item_of_height(ctx, item)
					== false : layout_flex__item(ctx, item,
					b->height) == false)
				return false;
			size = b->height + lh__delta_outer_height(b);
		} else {
			int height = max(item->target_main_size -
					lh__delta_outer_height(b), 0);

			if (height != b->height && layout_stretch_item(b,
					height, ctx->content) == false)
				return false;
			size = b->width + lh__delta_outer_width(b);
		}
		line->cross_size = max(line->cross_size, size);
	}
	return true;
}

/**
 * Where the first of some parts goes and what is between them
 *
 * \param left     What they leave of the space, may be negative
 * \param between  Updated to what is added to each gap
 * \return in 1/64 of a pixel, as between, so that no pixel is lost
 */
static int layout_flex__distribute(enum css_justify_content_e how, int left,
		int count, int *between)
{
	left *= 64;
	*between = 0;
	switch (how) {
	case CSS_JUSTIFY_CONTENT_FLEX_END:
		return left;
	case CSS_JUSTIFY_CONTENT_CENTER:
		return left / 2;
	case CSS_JUSTIFY_CONTENT_SPACE_BETWEEN:
		if (left > 0 && count > 1)
			*between = left / (count - 1);
		return 0;
	case CSS_JUSTIFY_CONTENT_SPACE_AROUND:
		if (left > 0 && count > 0)
			*between = left / count;
		return *between / 2;
	case CSS_JUSTIFY_CONTENT_SPACE_EVENLY:
		if (left > 0)
			*between = left / (count + 1);
		return *between;
	default:
		return 0;
	}
}

/** Place the items along their line (step 12) */
static void layout_flex__place_main(struct flex_ctx *ctx,
		const struct flex_line_data *line)
{
	const enum box_side start = ctx->horizontal ? LEFT : TOP;
	const enum box_side end = ctx->horizontal ? RIGHT : BOTTOM;
	int left = layout_flex__free_main(ctx, line);
	int pos = 0, extra, between = 0, autos = 0;
	size_t i;

	for (i = line->first; i < line->first + line->count; i++) {
		const struct box *b = ctx->item[i].box;

		autos += (b->margin[start] == AUTO) + (b->margin[end] == AUTO);
	}
	extra = autos > 0 ? 0 : layout_flex__distribute(
			css_computed_justify_content(ctx->flex->style), left,
			line->count, &between);
	left = max(left, 0);

	for (i = line->first; i < line->first + line->count; i++) {
		struct box *b = ctx->item[i].box;
		int size = ctx->item[i].target_main_size;
		int at;

		if (b->margin[start] == AUTO) {
			b->margin[start] = left / autos;
			left -= left / autos--;
			size += b->margin[start];
		}
		if (b->margin[end] == AUTO) {
			b->margin[end] = left / autos;
			left -= left / autos--;
			size += b->margin[end];
		}
		at = pos + ((extra + 32) >> 6);
		if (ctx->main_reversed)
			at = ctx->available_main - at - size;
		at += ctx->flex->padding[start] + b->margin[start] +
				b->border[start].width;
		if (ctx->horizontal)
			b->x = at;
		else
			b->y = at;
		pos += size + ctx->main_gap;
		extra += between;
	}
}

/** Place an item across its line, and stretch it (steps 11, 13, 14) */
static bool layout_flex__place_cross(struct flex_ctx *ctx,
		const struct flex_line_data *line, struct flex_item_data *item)
{
	const enum box_side start = ctx->horizontal ? TOP : LEFT;
	const enum box_side end = ctx->horizontal ? BOTTOM : RIGHT;
	struct box *b = item->box;
	int outer = ctx->horizontal ? lh__delta_outer_height(b) :
			lh__delta_outer_width(b);
	int left, pos = line->pos;

	if (layout_flex__is_stretched(ctx, b)) {
		int size = line->cross_size - outer;

		if (ctx->horizontal) {
			size = layout_flex__clamp(size, item->min_height,
					item->max_height);
			if (size != b->height && layout_stretch_item(b, size,
					ctx->content) == false)
				return false;
		} else {
			int height = b->height;

			size = layout_flex__clamp(size, item->min_width,
					item->max_width);
			if (size != b->width) {
				b->width = size;
				if (layout_item_box(b, size, height,
						ctx->content) == false)
					return false;
				b->height = height;
			}
		}
	}
	left = line->cross_size - outer -
			(ctx->horizontal ? b->height : b->width);

	if (b->margin[start] == AUTO || b->margin[end] == AUTO) {
		int part = max(left, 0);

		if (b->margin[start] == b->margin[end]) {
			b->margin[start] = part / 2;
			b->margin[end] = part - part / 2;
		} else {
			b->margin[b->margin[start] == AUTO ? start : end] =
					part;
		}
	} else {
		enum css_align_self_e align = lh__box_align_self(ctx->flex, b);
		bool reversed = ctx->wrap == CSS_FLEX_WRAP_WRAP_REVERSE;

		if (align == CSS_ALIGN_SELF_CENTER ||
				align == CSS_ALIGN_SELF_BASELINE)
			pos += left / 2;
		else if ((align == CSS_ALIGN_SELF_FLEX_END) != reversed)
			pos += left;
	}
	pos += ctx->flex->padding[start] + b->margin[start] +
			b->border[start].width;
	if (ctx->horizontal)
		b->y = pos;
	else
		b->x = pos;
	return true;
}

/** Place the lines in the container (steps 8, 9 and 15) */
static void layout_flex__place_lines(struct flex_ctx *ctx)
{
	enum css_align_content_e align =
			css_computed_align_content(ctx->flex->style);
	/* By the values of css_align_content_e */
	static const enum css_justify_content_e as_justify[] = {
		CSS_JUSTIFY_CONTENT_NORMAL, CSS_JUSTIFY_CONTENT_NORMAL,
		CSS_JUSTIFY_CONTENT_FLEX_START, CSS_JUSTIFY_CONTENT_FLEX_END,
		CSS_JUSTIFY_CONTENT_CENTER, CSS_JUSTIFY_CONTENT_SPACE_BETWEEN,
		CSS_JUSTIFY_CONTENT_SPACE_AROUND,
		CSS_JUSTIFY_CONTENT_SPACE_EVENLY
	};
	int left = ctx->available_cross, pos = 0, extra, between;
	size_t i;

	if (ctx->lines == 0)
		return;
	if (ctx->wrap == CSS_FLEX_WRAP_NOWRAP) {
		ctx->line[0].cross_size = ctx->available_cross;
		ctx->line[0].pos = 0;
		return;
	}
	left -= (ctx->lines - 1) * ctx->cross_gap;
	for (i = 0; i < ctx->lines; i++)
		left -= ctx->line[i].cross_size;
	if (align == CSS_ALIGN_CONTENT_STRETCH && left > 0) {
		for (i = 0; i < ctx->lines; i++) {
			int part = left / (ctx->lines - i);

			ctx->line[i].cross_size += part;
			left -= part;
		}
	}
	extra = layout_flex__distribute(as_justify[align], left, ctx->lines,
			&between);
	for (i = 0; i < ctx->lines; i++) {
		struct flex_line_data *line = &ctx->line[i];

		line->pos = pos + ((extra + 32) >> 6);
		if (ctx->wrap == CSS_FLEX_WRAP_WRAP_REVERSE)
			line->pos = ctx->available_cross - line->pos -
					line->cross_size;
		pos += line->cross_size + ctx->cross_gap;
		extra += between;
	}
}

static bool layout_flex__all(struct flex_ctx *ctx, int min_height,
		int max_height)
{
	struct box *flex = ctx->flex;
	size_t i;
	int size = 0;

	if (layout_flex__find_items(ctx) == false ||
			layout_flex__collect_lines(ctx) == false)
		return false;

	if (ctx->horizontal == false && ctx->available_main == AUTO) {
		/* As high as its items, within the limits of its style */
		struct flex_line_data whole = { 0, ctx->items, 0, 0 };

		ctx->available_main = 0;
		size = -layout_flex__free_main(ctx, &whole);
		flex->height = layout_flex__clamp(size, min_height,
				max_height);
		ctx->available_main = flex->height;
	}

	size = 0;
	for (i = 0; i < ctx->lines; i++) {
		layout_flex__resolve_line(ctx, &ctx->line[i]);
		if (layout_flex__size_line(ctx, &ctx->line[i]) == false)
			return false;
		size += ctx->line[i].cross_size + (i > 0 ? ctx->cross_gap : 0);
	}

	if (ctx->horizontal && ctx->available_cross == AUTO) {
		flex->height = layout_flex__clamp(size, min_height,
				max_height);
		ctx->available_cross = flex->height;
	}
	layout_flex__place_lines(ctx);

	for (i = 0; i < ctx->lines; i++) {
		const struct flex_line_data *line = &ctx->line[i];
		size_t j;

		for (j = line->first; j < line->first + line->count; j++) {
			if (layout_flex__place_cross(ctx, line,
					&ctx->item[j]) == false)
				return false;
		}
		layout_flex__place_main(ctx, line);
	}
	return true;
}

/**
 * Layout a flex or grid container.
 *
 * \param[in] flex             container to layout
 * \param[in] available_width  width of containing block
 * \param[in] height           height if it has been stretched, otherwise AUTO
 * \param[in] content          memory pool for any new boxes
 * \return  true on success, false on memory exhaustion
 */
static bool layout_container(struct box *flex, int available_width, int height,
		html_content *content)
{
	struct flex_ctx ctx;
	int max_height, min_height;
	int row_gap, column_gap;
	bool success;

	if (lh__box_is_grid_container(flex))
		return layout_grid(flex, available_width, height, content);

	memset(&ctx, 0, sizeof(ctx));
	ctx.flex = flex;
	ctx.content = content;
	ctx.unit_len_ctx = &content->unit_len_ctx;
	ctx.wrap = css_computed_flex_wrap(flex->style);
	ctx.horizontal = lh__flex_main_is_horizontal(flex);
	ctx.main_reversed = lh__flex_direction_reversed(flex);

	layout_find_dimensions(ctx.unit_len_ctx, available_width, -1,
			flex, flex->style, NULL, &flex->height,
			NULL, NULL, &max_height, &min_height,
			flex->margin, flex->padding, flex->border);
	if (height != AUTO)
		flex->height = height;
	if (flex->height != AUTO)
		flex->height = layout_flex__clamp(flex->height, min_height,
				max_height);

	ctx.available_width = min(available_width, flex->width);
	column_gap = lh__gap(flex, ctx.unit_len_ctx, COLUMNS,
			ctx.available_width);
	row_gap = lh__gap(flex, ctx.unit_len_ctx, ROWS, flex->height);
	if (ctx.horizontal) {
		ctx.available_main = ctx.available_width;
		ctx.available_cross = flex->height;
		ctx.main_gap = column_gap;
		ctx.cross_gap = row_gap;
	} else {
		ctx.available_main = flex->height;
		ctx.available_cross = ctx.available_width;
		ctx.main_gap = row_gap;
		ctx.cross_gap = column_gap;
	}

	success = layout_flex__all(&ctx, min_height, max_height);

	free(ctx.item);
	free(ctx.line);
	NSLOG(flex, DEEPDEBUG, "box %p: %s: w: %i, h: %i", flex,
			success ? "success" : "failure",
			flex->width, flex->height);
	return success;
}

/* Documented in layout_internal.h */
bool layout_flex(struct box *flex, int available_width, int height,
		html_content *content)
{
	return layout_container(flex, available_width, height, content);
}
