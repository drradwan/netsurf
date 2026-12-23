/*
 * redraw-box.c — Box tree traversal and rendering
 * Auto-generated from redraw.c refactor.
 */

#include "utils/config.h"
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>
#include <dom/dom.h>

#include "utils/log.h"
#include "utils/messages.h"
#include "utils/utils.h"
#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "netsurf/content.h"
#include "netsurf/browser_window.h"
#include "netsurf/plotters.h"
#include "netsurf/bitmap.h"
#include "netsurf/layout.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/textsearch.h"
#include "css/utils.h"
#include "desktop/selection.h"
#include "desktop/print.h"
#include "desktop/scrollbar.h"
#include "desktop/textarea.h"
#include "desktop/gui_internal.h"

#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_manipulate.h"
#include "html/font.h"
#include "html/table.h"
#include "html/form_internal.h"
#include "html/private.h"
#include "html/layout.h"
#include "html/object.h"
#include "html/geometry.h"
#include "html/transform.h"

#include "html/redraw_modules/redraw-box.h"
#include "html/redraw_modules/redraw-round.h"

/* the box whose opacity group is being plotted: the box is plotted a
 * second time, into its group, and that pass must not open one again */
static struct box *opacity_group_box = NULL;
/* the one that is painted now to be seen through its mask */
static struct box *masked_box = NULL;
/* the one that is painted flat now, to be put through its transform */
static struct box *transformed_box = NULL;

/* CSS 2.1 Appendix E: a positioned box paints after the in-flow content of
 * the box whose layer it is in (step 8), in tree order, those of a higher
 * z-index later (step 9). The root and every positioned box own a layer,
 * which keeps tree order without numbering the tree. Boxes of a negative
 * z-index still paint where they come. */
struct redraw_later {
	struct box *box;
	int x_parent, y_parent;
	struct rect clip;
	colour background;
	int32_t z;
	size_t order;	/* in the tree, once all are there */
	struct redraw_fixed_box *fixed;	/* NULL if it is not one */
};
struct redraw_layer {
	struct redraw_later *boxes;
	size_t count, size;
};
static struct redraw_layer *redraw_layer = NULL;
/* fixed boxes in the one being painted: they are in its layer; the others
 * the root paints, at the window, as the boxes around them may be scrolled
 * or clipped away (CSS 2.1 9.6.1) */
static unsigned int redraw_in_fixed = 0;
/* The fixed boxes of the page, which the root lists before it paints. Each is
 * painted once: in the layer it is in, or if that is not painted, by the root
 * where it would have been. */
struct redraw_fixed_box {
	struct box *box;
	const struct box *within;	/* whose layer it is in */
	int x_parent, y_parent;
	bool done;
};
struct redraw_fixed_boxes {
	struct redraw_fixed_box *boxes;
	size_t count, size, left;	/* left: to be painted */
	struct rect clip;
	colour background;
};
static struct redraw_fixed_boxes *redraw_fixed = NULL;

/* CSS 2.1 Appendix E steps 4, 5 and 7: in what a float container paints,
 * the backgrounds and borders of its in-flow blocks come first, then its
 * floats, then the inline content of those blocks. A block in flow is
 * painted twice, once in each phase; anything else (floats, inline-blocks,
 * tables, replaced and positioned boxes, boxes of an opacity of their own)
 * is painted whole, in the phase of blocks. */
enum redraw_phase {
	PHASE_ALL,	/* the box whole */
	PHASE_BLOCKS,	/* backgrounds and borders of blocks in flow */
	PHASE_INLINE	/* what is in lines, of the same blocks */
};
static enum redraw_phase redraw_phase = PHASE_ALL;

static bool redraw_inline_group(const html_content *html, struct box *box,
		css_fixed opacity, int x, int y,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx);

/** Whether the opacity in a box's style is its own: text, marker and anonymous
 * boxes borrow a style */
static bool owns_opacity(const struct box *box)
{
	return box->style != NULL && box->type != BOX_TEXT &&
			box->type != BOX_INLINE_END &&
			(box->node != NULL || (box->flags & GENERATED) != 0);
}

/** Whether a box is painted in both phases: a block in flow */
static bool redraw_split(const struct box *box)
{
	css_fixed opacity;

	if (box->type != BOX_BLOCK || box->style == NULL ||
			box->object != NULL || box->gadget != NULL ||
			(box->flags & (IFRAME | IS_REPLACED)) ||
			box_makes_layer(box))
		return false;
	css_computed_opacity(box->style, &opacity);
	return opacity >= INTTOFIX(1);
}

/** Keep a box for a layer, whose boxes are in tree order: they come so, but for
 * those in lines, which come after the blocks */
static bool redraw_keep(struct redraw_layer *layer, struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		colour background, int32_t z, struct redraw_fixed_box *fixed)
{
	struct redraw_later *later;
	size_t at = layer->count;

	if (layer->count == layer->size) {
		size_t size = layer->size ? layer->size * 2 : 8;
		later = realloc(layer->boxes, size * sizeof *later);
		if (later == NULL)
			return false;
		layer->boxes = later;
		layer->size = size;
	}
	if (at > 0 && box_is_before(box, layer->boxes[at - 1].box)) {
		size_t low = 0;

		while (low < at) {
			size_t middle = low + (at - low) / 2;

			if (box_is_before(layer->boxes[middle].box, box))
				low = middle + 1;
			else
				at = middle;
		}
	}
	later = &layer->boxes[at];
	memmove(later + 1, later, (layer->count - at) * sizeof *later);
	layer->count++;
	later->box = box;
	later->x_parent = x_parent;
	later->y_parent = y_parent;
	later->clip = *clip;
	later->background = background;
	later->z = z;
	later->fixed = fixed;
	return true;
}

/**
 * Whether a child is painted later instead of now: true if it was kept
 * for its layer, or is a fixed box the root paints.
 */
static bool redraw_later(struct box *box, int x_parent, int y_parent,
		const struct rect *clip, colour background)
{
	if (!box_makes_layer(box))
		return false;
	if (box_is_at_window(box) && redraw_in_fixed == 0)
		return true;
	if (redraw_layer == NULL || box_layer_z(box) < 0)
		return false;
	/* out of memory: painted now */
	return redraw_keep(redraw_layer, box, x_parent, y_parent, clip,
			background, box_layer_z(box), NULL);
}

/** Whether nothing in a box is seen */
static bool redraw_unseen(const struct box *box)
{
	css_fixed opacity;

	return owns_opacity(box) && css_computed_opacity(box->style,
			&opacity) == CSS_OPACITY_SET && opacity <= 0;
}

/**
 * List the fixed boxes in the tree under a box which are not in another.
 * (x, y) is where the page's origin is, at a scroll of 0.
 */
static bool redraw_list_fixed(struct redraw_fixed_boxes *list,
		struct box *box, int x, int y)
{
	struct box *c;

	if (redraw_unseen(box))
		return true;
	for (c = box->children; c != NULL; c = c->next) {
		struct redraw_fixed_box *f;
		struct box *p;

		if (!box_is_at_window(c)) {
			if (!redraw_list_fixed(list, c, x, y))
				return false;
			continue;
		}
		if (list->count == list->size) {
			size_t size = list->size ? list->size * 2 : 8;

			f = realloc(list->boxes, size * sizeof *f);
			if (f == NULL)
				return false;
			list->boxes = f;
			list->size = size;
		}
		f = &list->boxes[list->count++];
		f->box = c;
		f->within = box_fixed_layer(c);
		f->done = false;
		/* where its parent is: as box_coords(), but no box around it
		 * scrolls it */
		f->x_parent = x;
		f->y_parent = y;
		for (p = c->parent; p != NULL; p = (p->type == BOX_FLOAT_LEFT ||
				p->type == BOX_FLOAT_RIGHT) ?
				p->float_container : p->parent) {
			f->x_parent += p->x;
			f->y_parent += p->y;
		}
	}
	return true;
}

/** Paint the fixed boxes that are below the rest of what is in a layer */
static bool redraw_fixed_below(const html_content *html,
		const struct box *box, float scale,
		const struct redraw_context *ctx)
{
	enum redraw_phase outer = redraw_phase;
	int32_t z;
	size_t i;
	bool ok = true;

	/* the lowest first: there are few */
	do {
		z = 0;
		for (i = 0; i < redraw_fixed->count; i++) {
			struct redraw_fixed_box *f = &redraw_fixed->boxes[i];

			if (!f->done && f->within == box)
				z = min(z, box_layer_z(f->box));
		}
		for (i = 0; ok && z < 0 && i < redraw_fixed->count; i++) {
			struct redraw_fixed_box *f = &redraw_fixed->boxes[i];

			if (f->done || f->within != box ||
					box_layer_z(f->box) != z)
				continue;
			f->done = true;
			redraw_fixed->left--;
			redraw_phase = PHASE_ALL;
			ok = html_redraw_box(html, f->box, f->x_parent,
					f->y_parent, &redraw_fixed->clip,
					scale, redraw_fixed->background, ctx);
			redraw_phase = outer;
		}
	} while (ok && z < 0);
	return ok;
}

/** Keep the fixed boxes that are in the layer of a box, or for the root all
 * that are left */
static bool redraw_take_fixed(struct redraw_layer *layer,
		const struct box *box)
{
	size_t i;

	if (redraw_fixed == NULL || redraw_fixed->left == 0)
		return true;
	for (i = 0; i < redraw_fixed->count; i++) {
		struct redraw_fixed_box *f = &redraw_fixed->boxes[i];

		if (!f->done && (f->within == box || box->parent == NULL) &&
				!redraw_keep(layer, f->box, f->x_parent,
				f->y_parent, &redraw_fixed->clip,
				redraw_fixed->background,
				box_z_within(f->box, box), f))
			return false;
	}
	return true;
}

static int redraw_later_cmp(const void *a, const void *b)
{
	const struct redraw_later *la = a, *lb = b;

	if (la->z != lb->z)
		return la->z < lb->z ? -1 : 1;
	/* tree order */
	return la->order < lb->order ? -1 : la->order > lb->order;
}

/**
 * Draw the various children of a box.
 *
 * \param  html	     html content
 * \param  box	     box to draw children of
 * \param  x_parent  coordinate of parent box
 * \param  y_parent  coordinate of parent box
 * \param  clip      clip rectangle
 * \param  scale     scale for redraw
 * \param  current_background_color  background colour under this box
 * \param  ctx	     current redraw context
 * \return true if successful, false otherwise
 */

/* paint a child in a phase: false on error */
static bool redraw_child(const html_content *html, struct box *box,
		struct box *c, int x_parent, int y_parent,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx, enum redraw_phase phase)
{
	enum redraw_phase outer = redraw_phase;
	int x = x_parent + box->x - box_scrolled_x(box);
	int y = y_parent + box->y - box_scrolled_y(box);
	bool ok;

	if (box_makes_layer(c)) {
		/* painted once, in the phase of blocks or the whole */
		if (phase == PHASE_INLINE ||
				redraw_later(c, x, y, clip,
					current_background_color))
			return true;
		phase = PHASE_ALL;
	} else if (phase == PHASE_BLOCKS) {
		if (c->type == BOX_INLINE_CONTAINER)
			return true;
		if (!redraw_split(c))
			phase = PHASE_ALL;
	} else if (phase == PHASE_INLINE) {
		if (c->type == BOX_INLINE_CONTAINER)
			phase = PHASE_ALL;
		else if (!redraw_split(c))
			return true;
	}

	redraw_phase = phase;
	ok = html_redraw_box(html, c, x_parent + box->x - box_scrolled_x(box),
			y_parent + box->y - box_scrolled_y(box),
			clip, scale, current_background_color, ctx);
	redraw_phase = outer;
	return ok;
}

/** Paint the floats of a container that is at (x, y): those that no other box
 * paints, or, if painter is not NULL, those that this one does */
static bool redraw_floats(const html_content *html, const struct box *container,
		const struct box *painter, int x, int y,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	struct box *c;

	for (c = container->float_children; c; c = c->next_float) {
		enum redraw_phase outer = redraw_phase;
		bool ok;

		if (((c->flags & FLOAT_WITHIN) != 0) != (painter != NULL) ||
				(painter != NULL &&
				box_float_painter(c) != painter))
			continue;
		if (redraw_later(c, x, y, clip, current_background_color))
			continue;
		redraw_phase = PHASE_ALL;
		ok = html_redraw_box(html, c, x, y, clip, scale,
				current_background_color, ctx);
		redraw_phase = outer;
		if (!ok)
			return false;
	}
	return true;
}

/** Where an inline ends in the container it begins in, or NULL if a block in
 * it ended that
 * \todo what comes after such a block is painted without its opacity */
static struct box *line_end(const struct box *box)
{
	return box->inline_end->parent == box->parent ? box->inline_end : NULL;
}

/**
 * Paint what is on lines, in the order it comes, each box whole
 *
 * What an inline contains is not in its box but comes after it, up to its
 * inline_end: its opacity is that of all these.
 *
 * \param first  In the container
 * \param end    The last one, or NULL for all from there on
 * \param x, y   Where the container's contents begin
 */
static bool redraw_line(const html_content *html, struct box *first,
		const struct box *end, int x, int y,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	/* An object's fallback, between an inline replaced box and its
	 * inline_end, is not shown. */
	const struct box *replaced_inline_end = NULL;
	struct box *c;

	for (c = first; c != NULL; c = c == end ? NULL : c->next) {
		enum redraw_phase outer = redraw_phase;
		bool ok;

		if (replaced_inline_end != NULL) {
			if (c == replaced_inline_end)
				replaced_inline_end = NULL;
			else
				continue;
		}
		if (c->type == BOX_INLINE && c->inline_end != NULL &&
				c != opacity_group_box && owns_opacity(c)) {
			css_fixed opacity;

			css_computed_opacity(c->style, &opacity);
			if (opacity < INTTOFIX(1)) {
				ok = redraw_inline_group(html, c, opacity,
						x, y, clip, scale,
						current_background_color, ctx);
				if (!ok || line_end(c) == NULL)
					return ok;
				c = c->inline_end;
				continue;
			}
		}
		if (c->type == BOX_INLINE && (c->flags & IS_REPLACED) &&
				c->object != NULL && c->inline_end != NULL)
			replaced_inline_end = c->inline_end;
		if (c->type == BOX_FLOAT_LEFT || c->type == BOX_FLOAT_RIGHT)
			continue;  /* their container paints them */
		if (redraw_later(c, x, y, clip, current_background_color))
			continue;
		redraw_phase = PHASE_ALL;
		ok = html_redraw_box(html, c, x, y, clip, scale,
				current_background_color, ctx);
		redraw_phase = outer;
		if (!ok)
			return false;
	}
	return true;
}

/**
 * The part of the clip that an inline, up to its end, can paint in
 *
 * \return false if there is none
 */
static bool line_area(const html_content *html, const struct box *box,
		int x, int y,
		const struct rect *clip, float scale, struct rect *area)
{
	const struct box *c, *end = line_end(box);
	struct rect r = { INT_MAX, INT_MAX, INT_MIN, INT_MIN };

	for (c = box; c != NULL; c = c == end ? NULL : c->next) {
		int beyond = c->ink;

		if (c->type == BOX_TEXT && c->style != NULL) {
			plot_font_style_t fstyle;

			/* Glyphs and shadows reach out of their box: by less
			 * than two sizes, which are in points */
			font_plot_style_from_css(&html->unit_len_ctx, c->style,
					&fstyle);
			beyond += 2 * max(c->height, fstyle.size /
					PLOT_STYLE_SCALE) +
					max(abs(fstyle.shadow_x),
					abs(fstyle.shadow_y)) /
					PLOT_STYLE_SCALE;
		}
		r.x0 = min(r.x0, c->x + c->descendant_x0 - beyond);
		r.y0 = min(r.y0, c->y + c->descendant_y0 - beyond);
		r.x1 = max(r.x1, c->x + c->descendant_x1 + beyond);
		r.y1 = max(r.y1, c->y + c->descendant_y1 + beyond);
	}
	area->x0 = max(clip->x0, (int) floorf(x + r.x0 * scale));
	area->y0 = max(clip->y0, (int) floorf(y + r.y0 * scale));
	area->x1 = min(clip->x1, (int) ceilf(x + r.x1 * scale) + 1);
	area->y1 = min(clip->y1, (int) ceilf(y + r.y1 * scale) + 1);
	return area->x0 < area->x1 && area->y0 < area->y1;
}

/** Paint an inline, up to its end, as a whole with an opacity below 1 */
static bool redraw_inline_group(const html_content *html, struct box *box,
		css_fixed opacity, int x, int y,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	struct box *enclosing_group = opacity_group_box;
	struct rect area;
	bool ok, group;

	if (opacity <= 0 || line_area(html, box, x, y, clip,
			scale, &area) == false)
		return true;

	/* the box before this one left its own */
	if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
		return false;
	/* a plotter that cannot do it paints it opaque */
	group = ctx->plot->group_opacity_start != NULL &&
			ctx->plot->group_opacity_end != NULL &&
			ctx->plot->group_opacity_start(ctx, &area,
				FIXTOINT(opacity * 255 + INTTOFIX(1) / 2)) ==
				NSERROR_OK;
	opacity_group_box = box;
	ok = redraw_line(html, box, line_end(box), x, y, clip, scale,
			current_background_color, ctx);
	opacity_group_box = enclosing_group;
	if (group && ctx->plot->group_opacity_end(ctx) != NSERROR_OK)
		ok = false;
	return ok;
}

bool html_redraw_box_children(const html_content *html, struct box *box,
		int x_parent, int y_parent,
		const struct rect *clip, float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	struct box *c;

	if (redraw_fixed != NULL && redraw_fixed->left > 0 &&
			(box->parent == NULL || box_makes_layer(box)) &&
			!redraw_fixed_below(html, box, scale, ctx))
		return false;

	if (box->type == BOX_INLINE_CONTAINER || box->type == BOX_INLINE ||
			box->type == BOX_FLOAT_LEFT ||
			box->type == BOX_FLOAT_RIGHT) {
		/* inline content, or a float's box */
		return redraw_line(html, box->children, NULL,
				x_parent + box->x - box_scrolled_x(box),
				y_parent + box->y - box_scrolled_y(box),
				clip, scale, current_background_color, ctx);
	}

	/* a box painted whole paints the blocks in it, its floats, then the
	 * lines in those blocks; a block in flow paints its children in the
	 * phase it is painted in, but floats its own float container must
	 * still paint, before its lines */
	if (redraw_phase != PHASE_BLOCKS) {
		if (redraw_phase == PHASE_ALL)
			for (c = box->children; c; c = c->next)
				if (c->type != BOX_FLOAT_LEFT &&
						c->type != BOX_FLOAT_RIGHT &&
						!redraw_child(html, box, c,
						x_parent, y_parent, clip,
						scale,
						current_background_color,
						ctx, PHASE_BLOCKS))
					return false;

		if (!redraw_floats(html, box, NULL,
				x_parent + box->x - box_scrolled_x(box),
				y_parent + box->y - box_scrolled_y(box),
				clip, scale, current_background_color, ctx))
			return false;
		if (box->flags & PAINTS_FLOATS) {
			/* They are placed in a box that this one is in, with
			 * nothing between that scrolls */
			const struct box *b;
			int x = x_parent, y = y_parent;

			for (b = box->parent; b != NULL &&
					b->float_children == NULL;
					b = b->parent) {
				x -= b->x;
				y -= b->y;
			}
			if (b != NULL && !redraw_floats(html, b, box, x, y,
					clip, scale, current_background_color,
					ctx))
				return false;
		}
	}

	for (c = box->children; c; c = c->next)
		if (c->type != BOX_FLOAT_LEFT && c->type != BOX_FLOAT_RIGHT &&
				!redraw_child(html, box, c, x_parent, y_parent,
				clip, scale, current_background_color, ctx,
				redraw_phase == PHASE_BLOCKS ?
				PHASE_BLOCKS : PHASE_INLINE))
			return false;
	return true;
}

/**
 * Draw a box that is scaled, turned or skewed, if it is: flat, and then that
 *
 * \param x, y    Where the box is, in target coordinates
 * \param extent  What it and all in it covers when flat, in those
 * \param ok      Updated with what html_redraw_box() returns, if this does it
 * \return false if the box is to be drawn as it is
 */
static bool redraw_transformed(const html_content *html, struct box *box,
		int x, int y, const struct rect *extent,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, colour current_background_color,
		const struct redraw_context *ctx, bool *ok)
{
	struct box_transform there, back;
	struct rect to = *extent, edge, area;
	struct box *outer = transformed_box;
	css_fixed opacity = INTTOFIX(1);

	if (ctx->plot->group_transform_start == NULL ||
			box_transform_rest(&html->unit_len_ctx, box, x, y,
					scale, &there) == false)
		return false;
	*ok = true;
	css_computed_opacity(box->style, &opacity);
	if (opacity <= 0 || box_transform_invert(&there, &back) == false)
		return true;
	box_transform_rect(&there, &to);
	if (to.x0 < clip->x0) to.x0 = clip->x0;
	if (to.y0 < clip->y0) to.y0 = clip->y0;
	if (clip->x1 < to.x1) to.x1 = clip->x1;
	if (clip->y1 < to.y1) to.y1 = clip->y1;
	if (to.x0 >= to.x1 || to.y0 >= to.y1)
		return true;

	/* What of it that shows, and the pixels next to it, which mix in */
	area = to;
	box_transform_rect(&back, &area);
	area.x0 = max(area.x0 - 1, extent->x0);
	area.y0 = max(area.y0 - 1, extent->y0);
	area.x1 = min(area.x1 + 1, extent->x1);
	area.y1 = min(area.y1 + 1, extent->y1);
	if (area.x0 >= area.x1 || area.y0 >= area.y1)
		return true;

	/* the clip is still what the box before this one left */
	if (ctx->plot->clip(ctx, clip) != NSERROR_OK ||
			ctx->plot->group_transform_start(ctx, &area) !=
			NSERROR_OK)
		return false;
	transformed_box = box;
	*ok = html_redraw_box(html, box, x_parent, y_parent, &area, scale,
			current_background_color, ctx);
	if (ctx->plot->group_transform_again(ctx) != NSERROR_OK)
		*ok = false;
	if (html_redraw_box(html, box, x_parent, y_parent, &area, scale,
			current_background_color, ctx) == false)
		*ok = false;
	transformed_box = outer;
	edge.x0 = x - box->border[LEFT].width * scale;
	edge.y0 = y - box->border[TOP].width * scale;
	edge.x1 = x + (box->padding[LEFT] + box->width + box->padding[RIGHT] +
			box->border[RIGHT].width) * scale;
	edge.y1 = y + (box->padding[TOP] + box->height + box->padding[BOTTOM] +
			box->border[BOTTOM].width) * scale;
	if (ctx->plot->group_transform_end(ctx, &to,
			(const double (*)[3]) back.m, &edge) != NSERROR_OK)
		*ok = false;
	if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
		*ok = false;
	return true;
}

/** Leave of a rectangle what is in another too */
static void intersect(struct rect *r, const struct rect *with)
{
	r->x0 = max(r->x0, with->x0);
	r->y0 = max(r->y0, with->y0);
	r->x1 = max(min(r->x1, with->x1), r->x0);
	r->y1 = max(min(r->y1, with->y1), r->y0);
}

/** Whether a box is of a table whose borders are shared: none has round corners
 * (CSS Backgrounds 3, 4.4) */
static bool is_of_collapsed(const struct box *box)
{
	return (box->type == BOX_TABLE || box->type == BOX_TABLE_CELL ||
			box->type == BOX_TABLE_ROW ||
			box->type == BOX_TABLE_ROW_GROUP) &&
			css_computed_border_collapse(box->style) ==
			CSS_BORDER_COLLAPSE_COLLAPSE;
}

/** Whether an inline is an image or a control, and no run of what is in it */
static bool lh_is_replaced(const struct box *box)
{
	return box->object != NULL || box->gadget != NULL ||
			(box->flags & (IFRAME | REPLACE_DIM)) != 0;
}

/**
 * Paint the background and borders of an inline on one of its lines
 *
 * \param p     What shows of that, of the border box b
 * \param clip  Is set again
 */
static bool redraw_inline_part(const html_content *html, struct box *box,
		int x, int y, const struct rect *p, const struct rect *b,
		const struct rect *clip, bool first, bool last, float scale,
		colour *background_colour, const struct redraw_context *ctx)
{
	const int width[4] = {
		[TOP] = box->border[TOP].width * scale,
		[RIGHT] = last ? box->border[RIGHT].width * scale : 0,
		[BOTTOM] = box->border[BOTTOM].width * scale,
		[LEFT] = first ? box->border[LEFT].width * scale : 0
	};
	struct round_rect shape = { .edge = *b };
	struct round_rect inside, whole;
	struct rect seen;
	const bool round = html_round_box(box->style, &html->unit_len_ctx, b,
			scale, first, last, &shape);
	struct round_rect back;
	struct rect shown = *p;
	bool cut, ok;

	if (round) {
		html_round_background(&shape, box->border, width, &back);
		intersect(&shown, &back.edge);
	} else {
		memset(shape.radius, 0, sizeof(shape.radius));
	}
	/* it goes on where the inline does, in another line */
	whole = shape;
	seen = *clip;
	if (first == false) {
		whole.edge.x0 -= 2 * ceilf(box->ink * scale);
		seen.x0 = max(seen.x0, b->x0);
	}
	if (last == false) {
		whole.edge.x1 += 2 * ceilf(box->ink * scale);
		seen.x1 = min(seen.x1, b->x1);
	}
	if (html_redraw_shadows(box->style, &html->unit_len_ctx, &whole, false,
			&seen, scale, ctx) == false)
		return false;
	cut = html_round_start(round ? &back : NULL, clip, ctx);
	ok = html_redraw_inline_background(x, y, box, scale, &shown, *b,
			first, last, background_colour, &html->unit_len_ctx,
			html, ctx);

	html_round_end(cut, ctx);
	if (ok == false || ctx->plot->clip(ctx, clip) != NSERROR_OK)
		return false;
	html_round_inside(&shape, width, &inside);
	if (html_redraw_shadows(box->style, &html->unit_len_ctx, &inside, true,
			clip, scale, ctx) == false)
		return false;
	return round ? html_redraw_round_border(&shape, box->border, width,
				clip, ctx) :
			html_redraw_inline_borders(box, *b, clip, scale, first,
				last, ctx);
}


/**
 * Recursively draw a box.
 *
 * \param  html	     html content
 * \param  box	     box to draw
 * \param  x_parent  coordinate of parent box
 * \param  y_parent  coordinate of parent box
 * \param  clip      clip rectangle
 * \param  scale     scale for redraw
 * \param  current_background_color  background colour under this box
 * \param  ctx	     current redraw context
 * \return true if successful, false otherwise
 *
 * x, y, clip_[xy][01] are in target coordinates.
 */

static bool redraw_box(const html_content *html, struct box *box,
		int x_parent, int y_parent,
		const struct rect *clip, const float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	struct round_rect outside, inside;	/* of the border box and in it */
	const struct round_rect *round = NULL;
	struct rect inked;
	bool shaped = false, clipped;
	lwc_string *shadows = NULL;
	int border_width[4];
	const struct plotter_table *plot = ctx->plot;
	int x, y;
	int width, height;
	int padding_left, padding_top, padding_width, padding_height;
	int border_left, border_top, border_right, border_bottom;
	int cap_above = 0, cap_below = 0, cap_above_px, cap_below_px;
	struct rect r;
	struct rect rect;
	int x_scrolled, y_scrolled;
	struct box *bg_box = NULL;
	css_computed_clip_rect css_rect;
	enum css_overflow_e overflow_x = CSS_OVERFLOW_VISIBLE;
	enum css_overflow_e overflow_y = CSS_OVERFLOW_VISIBLE;
	bool plotted;
	dom_exception exc;
	dom_html_element_type tag_type;


	if (html_redraw_printing && (box->flags & PRINTED))
		return true;

	if (box->style != NULL) {
		overflow_x = box_overflow_x(box);
		overflow_y = box_overflow_y(box);
	}

	/* avoid trivial FP maths */
	if (scale == 1.0) {
		x = x_parent + box->x;
		y = y_parent + box->y;
		width = box->width;
		height = box->height;
		padding_left = box->padding[LEFT];
		padding_top = box->padding[TOP];
		padding_width = padding_left + box->width + box->padding[RIGHT];
		padding_height = padding_top + box->height +
				box->padding[BOTTOM];
		border_left = box->border[LEFT].width;
		border_top = box->border[TOP].width;
		border_right = box->border[RIGHT].width;
		border_bottom = box->border[BOTTOM].width;
	} else {
		x = (x_parent + box->x) * scale;
		y = (y_parent + box->y) * scale;
		width = box->width * scale;
		height = box->height * scale;
		/* left and top padding values are normally zero,
		 * so avoid trivial FP maths */
		padding_left = box->padding[LEFT] ? box->padding[LEFT] * scale
				: 0;
		padding_top = box->padding[TOP] ? box->padding[TOP] * scale
				: 0;
		padding_width = (box->padding[LEFT] + box->width +
				box->padding[RIGHT]) * scale;
		padding_height = (box->padding[TOP] + box->height +
				box->padding[BOTTOM]) * scale;
		border_left = box->border[LEFT].width * scale;
		border_top = box->border[TOP].width * scale;
		border_right = box->border[RIGHT].width * scale;
		border_bottom = box->border[BOTTOM].width * scale;
	}

	/* a table's captions are in its box, outside its border */
	if (box->type == BOX_TABLE)
		table_caption_extents(box, &cap_above, &cap_below);
	cap_above_px = scale == 1.0 ? cap_above : cap_above * scale;
	cap_below_px = scale == 1.0 ? cap_below : cap_below * scale;

	/* calculate rectangle covering this box and descendants */
	if (box->style && overflow_x != CSS_OVERFLOW_VISIBLE &&
			box->parent != NULL) {
		/* box contents clipped to box size */
		r.x0 = x - border_left;
		r.x1 = x + padding_width + border_right;
	} else {
		/* box contents can hang out of the box; use descendant box */
		if (scale == 1.0) {
			r.x0 = x + box->descendant_x0;
			r.x1 = x + box->descendant_x1 + 1;
		} else {
			r.x0 = x + box->descendant_x0 * scale;
			r.x1 = x + box->descendant_x1 * scale + 1;
		}
		if (!box->parent) {
			/* root element */
			int margin_left, margin_right;
			if (scale == 1.0) {
				margin_left = box->margin[LEFT];
				margin_right = box->margin[RIGHT];
			} else {
				margin_left = box->margin[LEFT] * scale;
				margin_right = box->margin[RIGHT] * scale;
			}
			r.x0 = x - border_left - margin_left < r.x0 ?
					x - border_left - margin_left : r.x0;
			r.x1 = x + padding_width + border_right +
					margin_right > r.x1 ?
					x + padding_width + border_right +
					margin_right : r.x1;
		}
	}

	/* calculate rectangle covering this box and descendants */
	if (box->style && overflow_y != CSS_OVERFLOW_VISIBLE &&
			box->parent != NULL) {
		/* box contents clipped to box size */
		r.y0 = y - border_top;
		r.y1 = y + padding_height + border_bottom;
	} else {
		/* box contents can hang out of the box; use descendant box */
		if (scale == 1.0) {
			r.y0 = y + box->descendant_y0;
			r.y1 = y + box->descendant_y1 + 1;
		} else {
			r.y0 = y + box->descendant_y0 * scale;
			r.y1 = y + box->descendant_y1 * scale + 1;
		}
		if (!box->parent) {
			/* root element */
			int margin_top, margin_bottom;
			if (scale == 1.0) {
				margin_top = box->margin[TOP];
				margin_bottom = box->margin[BOTTOM];
			} else {
				margin_top = box->margin[TOP] * scale;
				margin_bottom = box->margin[BOTTOM] * scale;
			}
			r.y0 = y - border_top - margin_top < r.y0 ?
					y - border_top - margin_top : r.y0;
			r.y1 = y + padding_height + border_bottom +
					margin_bottom > r.y1 ?
					y + padding_height + border_bottom +
					margin_bottom : r.y1;
		}
	}

	/* with shadows, which hang out of it too */
	inked.x0 = r.x0 - ceilf(box->ink * scale);
	inked.y0 = r.y0 - ceilf(box->ink * scale);
	inked.x1 = r.x1 + ceilf(box->ink * scale);
	inked.y1 = r.y1 + ceilf(box->ink * scale);

	if (box != transformed_box && box_is_transformed(box)) {
		if (box_transform_is_flat(&html->unit_len_ctx, box))
			return true;
		if (redraw_transformed(html, box, x, y, &inked, x_parent, y_parent,
				clip, scale, current_background_color, ctx,
				&plotted))
			return plotted;
	}

	/* return if the rectangle is completely outside the clip rectangle */
	if (clip->y1 < inked.y0 || inked.y1 < clip->y0 ||
			clip->x1 < inked.x0 || inked.x1 < clip->x0)
		return true;

	/*if the rectangle is under the page bottom but it can fit in a page,
	don't print it now*/
	if (html_redraw_printing) {
		if (r.y1 > html_redraw_printing_border) {
			if (r.y1 - r.y0 <= html_redraw_printing_border &&
					(box->type == BOX_TEXT ||
					box->type == BOX_TABLE_CELL
					|| box->object || box->gadget)) {
				/*remember the highest of all points from the
				not printed elements*/
				if (r.y0 < html_redraw_printing_top_cropped)
					html_redraw_printing_top_cropped = r.y0;
				return true;
			}
		}
		else box->flags |= PRINTED; /*it won't be printed anymore*/
	}

	/* CSS opacity: the box and everything in it is painted as a whole
	 * with the computed opacity. Opacity 0 paints nothing, not even
	 * borders. A plotter that cannot paint such a group (printing,
	 * export) paints the box opaque. An inline's is that of all up to
	 * its end: see redraw_line(). */
	if (owns_opacity(box) && box != opacity_group_box) {
		css_fixed opacity;
		struct rect area;
		struct box *enclosing_group;

		css_computed_opacity(box->style, &opacity);
		if (opacity <= 0) {
			return true;
		}
		if (opacity < INTTOFIX(1) &&
		    ctx->plot->group_opacity_start != NULL &&
		    ctx->plot->group_opacity_end != NULL) {
			/* The group covers what the box and its descendants
			 * can paint, within the clip. Only the types whose
			 * contents are clipped to their own rectangle below
			 * are bounded by it; the others (inlines, tables,
			 * floats) are bounded by the clip alone. */
			if (box->type == BOX_BLOCK ||
			    box->type == BOX_INLINE_BLOCK ||
			    box->type == BOX_TABLE_CELL || box->object) {
				area = inked;
				if (area.x0 < clip->x0) area.x0 = clip->x0;
				if (area.y0 < clip->y0) area.y0 = clip->y0;
				if (clip->x1 < area.x1) area.x1 = clip->x1;
				if (clip->y1 < area.y1) area.y1 = clip->y1;
			} else {
				area = *clip;
			}

			/* the box before this one left its own */
			if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
				return false;
			if (ctx->plot->group_opacity_start(ctx, &area,
					FIXTOINT(opacity * 255 +
						INTTOFIX(1) / 2)) ==
					NSERROR_OK) {
				enclosing_group = opacity_group_box;
				opacity_group_box = box;
				plotted = html_redraw_box(html, box, x_parent,
						y_parent, clip, scale,
						current_background_color, ctx);
				opacity_group_box = enclosing_group;

				if (ctx->plot->group_opacity_end(ctx) !=
						NSERROR_OK) {
					plotted = false;
				}
				return plotted;
			}
			/* not started: the box is painted opaque below */
		}
	}

	/** \todo masks of inlines that are no images */
	if (box != masked_box && owns_opacity(box) && box->parent != NULL &&
			(box->type != BOX_INLINE || lh_is_replaced(box)) &&
			ctx->plot->mask_start != NULL &&
			ctx->background_images && box_has_mask(box)) {
		const struct rect edge = { x - border_left, y - border_top,
				x + padding_width + border_right,
				y + padding_height + border_bottom };
		struct box *outer = masked_box;
		struct rect area = edge;	/* nothing beyond is seen */
		int step;

		area.x0 = max(area.x0, clip->x0);
		area.y0 = max(area.y0, clip->y0);
		area.x1 = min(area.x1, clip->x1);
		area.y1 = min(area.y1, clip->y1);
		if (area.x0 >= area.x1 || area.y0 >= area.y1 ||
				box->mask == NULL)
			return true;
		if (ctx->plot->clip(ctx, clip) == NSERROR_OK &&
				ctx->plot->mask_start(ctx, &area) ==
				NSERROR_OK) {
			masked_box = box;
			plotted = html_redraw_box(html, box, x_parent, y_parent,
					&area, scale, current_background_color,
					ctx);
			masked_box = outer;
			for (step = 0; step < 2; step++) {
				ctx->plot->mask_step(ctx);
				plotted &= html_redraw_mask(box, &edge, &area,
						scale, &html->unit_len_ctx,
						ctx);
			}
			ctx->plot->mask_end(ctx);
			return plotted && ctx->plot->clip(ctx, clip) ==
					NSERROR_OK;
		}
	}

	/* if visibility is hidden render children only */
	if (box->style && css_computed_visibility(box->style) ==
			CSS_VISIBILITY_HIDDEN) {
		if ((ctx->plot->group_start) &&
		    (ctx->plot->group_start(ctx, "hidden box") != NSERROR_OK))
			return false;
		if (!html_redraw_box_children(html, box, x_parent, y_parent,
				&r, scale, current_background_color, ctx))
			return false;
		return ((!ctx->plot->group_end) || (ctx->plot->group_end(ctx) == NSERROR_OK));
	}

	if ((ctx->plot->group_start) &&
	    (ctx->plot->group_start(ctx,"vis box") != NSERROR_OK)) {
		return false;
	}

	/* the shape of what is not an inline over several lines */
	border_width[TOP] = border_top;
	border_width[RIGHT] = border_right;
	border_width[BOTTOM] = border_bottom;
	border_width[LEFT] = border_left;
	if (box->style != NULL && box->parent != NULL &&
			box->type != BOX_TEXT && box->type != BOX_INLINE_END &&
			box->type != BOX_BR && (box->type != BOX_INLINE ||
			lh_is_replaced(box))) {
		const struct rect edge = { x - border_left,
				y - border_top + cap_above_px,
				x + padding_width + border_right,
				y + padding_height + border_bottom -
				cap_below_px };

		if (is_of_collapsed(box) == false && html_round_box(box->style,
				&html->unit_len_ctx, &edge, scale, true, true,
				&outside)) {
			round = &outside;
		} else {
			memset(&outside, 0, sizeof(outside));
			outside.edge = edge;
		}
		html_round_inside(&outside, border_width, &inside);
		shaped = redraw_phase != PHASE_INLINE && owns_opacity(box) &&
				(box->type == BOX_TABLE ||
				is_of_collapsed(box) == false);
	}
	/* a clip rect takes these too, and is found below */
	clipped = box->style != NULL && css_computed_position(box->style) ==
			CSS_POSITION_ABSOLUTE && css_computed_clip(box->style,
			&css_rect) == CSS_CLIP_RECT;
	if (shaped && !clipped &&
			(ctx->plot->clip(ctx, clip) != NSERROR_OK ||
			html_redraw_shadows(box->style, &html->unit_len_ctx,
				&outside, false, clip, scale, ctx) == false))
		return false;
	/* what is in it may have some that hang out of it */
	if (overflow_x == CSS_OVERFLOW_VISIBLE) {
		r.x0 = inked.x0;
		r.x1 = inked.x1;
	}
	if (overflow_y == CSS_OVERFLOW_VISIBLE) {
		r.y0 = inked.y0;
		r.y1 = inked.y1;
	}

	if (box->style != NULL &&
			css_computed_position(box->style) ==
					CSS_POSITION_ABSOLUTE &&
			css_computed_clip(box->style, &css_rect) ==
					CSS_CLIP_RECT) {
		/* We have an absolutly positioned box with a clip rect */
		if (css_rect.left_auto == false)
			r.x0 = x - border_left + FIXTOINT(css_unit_len2device_px(
					box->style, &html->unit_len_ctx,
					css_rect.left, css_rect.lunit));

		if (css_rect.top_auto == false)
			r.y0 = y - border_top + FIXTOINT(css_unit_len2device_px(
					box->style, &html->unit_len_ctx,
					css_rect.top, css_rect.tunit));

		if (css_rect.right_auto == false)
			r.x1 = x - border_left + FIXTOINT(css_unit_len2device_px(
					box->style, &html->unit_len_ctx,
					css_rect.right, css_rect.runit));

		if (css_rect.bottom_auto == false)
			r.y1 = y - border_top + FIXTOINT(css_unit_len2device_px(
					box->style, &html->unit_len_ctx,
					css_rect.bottom, css_rect.bunit));

		/* find intersection of clip rectangle and box */
		if (r.x0 < clip->x0) r.x0 = clip->x0;
		if (r.y0 < clip->y0) r.y0 = clip->y0;
		if (clip->x1 < r.x1) r.x1 = clip->x1;
		if (clip->y1 < r.y1) r.y1 = clip->y1;
		/* Nothing to do for invalid rectangles */
		if (r.x0 >= r.x1 || r.y0 >= r.y1)
			/* not an error */
			return ((!ctx->plot->group_end) ||
				(ctx->plot->group_end(ctx) == NSERROR_OK));
		/* clip to it */
		if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
			return false;
		if (shaped && html_redraw_shadows(box->style,
				&html->unit_len_ctx, &outside, false, &r, scale,
				ctx) == false)
			return false;

	} else if (box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
			box->type == BOX_TABLE_CELL || box->object) {
		/* find intersection of clip rectangle and box */
		if (r.x0 < clip->x0) r.x0 = clip->x0;
		if (r.y0 < clip->y0) r.y0 = clip->y0;
		if (clip->x1 < r.x1) r.x1 = clip->x1;
		if (clip->y1 < r.y1) r.y1 = clip->y1;
		/* no point trying to draw 0-width/height boxes */
		if (r.x0 >= r.x1 || r.y0 >= r.y1)
			/* not an error */
			return ((!ctx->plot->group_end) ||
				(ctx->plot->group_end(ctx) == NSERROR_OK));
		/* clip to it */
		if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
			return false;
	} else {
		/* clip box is fine, clip to it */
		r = *clip;
		if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
			return false;
	}

	/* background colour and image for block level content and replaced
	 * inlines */

	bg_box = html_redraw_find_bg_box(box);
	if (redraw_phase == PHASE_INLINE) {
		/* painted in the phase of blocks: only the colour under
		 * the text is wanted */
		if (bg_box != NULL && bg_box->style != NULL) {
			css_color bgcol;

			css_computed_background_color(bg_box->style, &bgcol);
			if (nscss_color_is_transparent(bgcol) == false)
				current_background_color =
						nscss_color_to_ns(bgcol);
		}
		bg_box = NULL;
	}

	/* bg_box == NULL implies that this box should not have
	* its background rendered. Otherwise filter out linebreaks,
	* optimize away non-differing inlines, only plot background
	* for BOX_TEXT it's in an inline */
	if (bg_box && bg_box->type != BOX_BR &&
			bg_box->type != BOX_TEXT &&
			bg_box->type != BOX_INLINE_END &&
			(bg_box->type != BOX_INLINE || bg_box->object ||
			bg_box->flags & IFRAME || box->flags & REPLACE_DIM ||
			(bg_box->gadget != NULL &&
			(bg_box->gadget->type == GADGET_TEXTAREA ||
			bg_box->gadget->type == GADGET_TEXTBOX ||
			bg_box->gadget->type == GADGET_PASSWORD)))) {
		/* find intersection of clip box and border edge */
		struct rect p;
		p.x0 = x - border_left < r.x0 ? r.x0 : x - border_left;
		p.y0 = y - border_top + cap_above_px < r.y0 ? r.y0 :
				y - border_top + cap_above_px;
		p.x1 = x + padding_width + border_right < r.x1 ?
				x + padding_width + border_right : r.x1;
		p.y1 = y + padding_height + border_bottom - cap_below_px <
				r.y1 ? y + padding_height + border_bottom -
				cap_below_px : r.y1;
		if (!box->parent) {
			/* That of the root is the canvas's, also beside and
			 * below its box (CSS 2.1 14.2) */
			p = r;
		}
		/* valid clipping rectangles only */
		if ((p.x0 < p.x1) && (p.y0 < p.y1)) {
			/* plot background */
			struct round_rect back;
			bool cut;
			bool ok;

			if (round != NULL) {
				html_round_background(round, box->border,
						border_width, &back);
				intersect(&p, &back.edge);
			}
			cut = html_round_start(round != NULL ? &back : NULL, &p,
					ctx);
			ok = html_redraw_background(x, y + cap_above_px,
					box, scale, &p,
					&current_background_color, bg_box,
					&html->unit_len_ctx, ctx, html);

			html_round_end(cut, ctx);
			if (ok == false)
				return false;
			/* restore previous graphics window */
			if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
				return false;
		}
	}

	if (shaped && html_redraw_shadows(box->style, &html->unit_len_ctx,
			&inside, true, &r, scale, ctx) == false)
		return false;

	/* borders for block level content and replaced inlines */
	if (redraw_phase != PHASE_INLINE && box->style &&
	    box->type != BOX_TEXT &&
	    box->type != BOX_INLINE_END &&
	    (box->type != BOX_INLINE || box->object ||
	     box->flags & IFRAME || box->flags & REPLACE_DIM ||
	     (box->gadget != NULL &&
	      (box->gadget->type == GADGET_TEXTAREA ||
	       box->gadget->type == GADGET_TEXTBOX ||
	       box->gadget->type == GADGET_PASSWORD))) &&
	    (border_top || border_right || border_bottom || border_left)) {
		if (round != NULL) {
			if (!html_redraw_round_border(round, box->border,
					border_width, &r, ctx))
				return false;
		} else if (!html_redraw_borders(box, x_parent,
				y_parent + cap_above,
				padding_width, padding_height - cap_above_px -
				cap_below_px, &r, scale, ctx))
			return false;
	}

	/* backgrounds and borders for non-replaced inlines */
	if (box->style && box->type == BOX_INLINE && box->inline_end &&
			(html_redraw_box_has_background(box) ||
			css_computed_box_shadow(box->style, &shadows) ||
			border_top || border_right ||
			border_bottom || border_left)) {
		/* inline backgrounds and borders span other boxes and may
		 * wrap onto separate lines */
		struct box *ib;
		struct rect b; /* border edge rectangle */
		struct rect p; /* clipped rect */
		bool first = true;
		int ib_x;
		int ib_y = y;
		int ib_p_width;
		int ib_b_left, ib_b_right;

		b.x0 = x - border_left;
		b.x1 = x + padding_width + border_right;
		b.y0 = y - border_top;
		b.y1 = y + padding_height + border_bottom;

		p.x0 = b.x0 < r.x0 ? r.x0 : b.x0;
		p.x1 = b.x1 < r.x1 ? b.x1 : r.x1;
		p.y0 = b.y0 < r.y0 ? r.y0 : b.y0;
		p.y1 = b.y1 < r.y1 ? b.y1 : r.y1;
		for (ib = box; ib; ib = ib->next) {
			/* to get extents of rectangle(s) associated with
			 * inline, cycle though all boxes in inline, skipping
			 * over floats */
			if (ib->type == BOX_FLOAT_LEFT ||
					ib->type == BOX_FLOAT_RIGHT)
				continue;
			if (scale == 1.0) {
				ib_x = x_parent + ib->x;
				ib_y = y_parent + ib->y;
				ib_p_width = ib->padding[LEFT] + ib->width +
						ib->padding[RIGHT];
				ib_b_left = ib->border[LEFT].width;
				ib_b_right = ib->border[RIGHT].width;
			} else {
				ib_x = (x_parent + ib->x) * scale;
				ib_y = (y_parent + ib->y) * scale;
				ib_p_width = (ib->padding[LEFT] + ib->width +
						ib->padding[RIGHT]) * scale;
				ib_b_left = ib->border[LEFT].width * scale;
				ib_b_right = ib->border[RIGHT].width * scale;
			}

			if ((ib->flags & NEW_LINE) && ib != box) {
				/* inline element has wrapped, plot background
				 * and borders */
				if (!redraw_inline_part(html, box, x, y, &p, &b,
						&r, first, false, scale,
						&current_background_color, ctx))
					return false;
				/* reset coords */
				b.x0 = ib_x - ib_b_left;
				b.y0 = ib_y - border_top - padding_top;
				b.y1 = ib_y + padding_height - padding_top +
						border_bottom;

				p.x0 = b.x0 < r.x0 ? r.x0 : b.x0;
				p.y0 = b.y0 < r.y0 ? r.y0 : b.y0;
				p.y1 = b.y1 < r.y1 ? b.y1 : r.y1;

				first = false;
			}

			/* increase width for current box */
			b.x1 = ib_x + ib_p_width + ib_b_right;
			p.x1 = b.x1 < r.x1 ? b.x1 : r.x1;

			if (ib == box->inline_end)
				/* reached end of BOX_INLINE span */
				break;
		}
		/* plot background and borders for last rectangle of
		 * the inline */
		if (!redraw_inline_part(html, box, x, ib_y, &p, &b, &r, first,
				true, scale, &current_background_color, ctx))
			return false;

	}

	/* Debug outlines */
	if (html_redraw_debug) {
		int margin_left, margin_right;
		int margin_top, margin_bottom;
		if (scale == 1.0) {
			/* avoid trivial fp maths */
			margin_left = box->margin[LEFT];
			margin_top = box->margin[TOP];
			margin_right = box->margin[RIGHT];
			margin_bottom = box->margin[BOTTOM];
		} else {
			margin_left = box->margin[LEFT] * scale;
			margin_top = box->margin[TOP] * scale;
			margin_right = box->margin[RIGHT] * scale;
			margin_bottom = box->margin[BOTTOM] * scale;
		}
		/* Content edge -- blue */
		rect.x0 = x + padding_left;
		rect.y0 = y + padding_top;
		rect.x1 = x + padding_left + width;
		rect.y1 = y + padding_top + height;
		if (ctx->plot->rectangle(ctx, plot_style_content_edge, &rect) != NSERROR_OK)
			return false;

		/* Padding edge -- red */
		rect.x0 = x;
		rect.y0 = y;
		rect.x1 = x + padding_width;
		rect.y1 = y + padding_height;
		if (ctx->plot->rectangle(ctx, plot_style_padding_edge, &rect) != NSERROR_OK)
			return false;

		/* Margin edge -- yellow */
		rect.x0 = x - border_left - margin_left;
		rect.y0 = y - border_top - margin_top;
		rect.x1 = x + padding_width + border_right + margin_right;
		rect.y1 = y + padding_height + border_bottom + margin_bottom;
		if (ctx->plot->rectangle(ctx, plot_style_margin_edge, &rect) != NSERROR_OK)
			return false;
	}

	/* clip to the padding edge for objects, or boxes with overflow hidden
	 * or scroll, unless it's the root element */
	if (box->parent != NULL) {
		bool need_clip = false;
		if (box->object || box->flags & IFRAME ||
				(overflow_x != CSS_OVERFLOW_VISIBLE &&
				 overflow_y != CSS_OVERFLOW_VISIBLE)) {
			r.x0 = x;
			r.y0 = y;
			r.x1 = x + padding_width;
			r.y1 = y + padding_height;
			if (r.x0 < clip->x0) r.x0 = clip->x0;
			if (r.y0 < clip->y0) r.y0 = clip->y0;
			if (clip->x1 < r.x1) r.x1 = clip->x1;
			if (clip->y1 < r.y1) r.y1 = clip->y1;
			if (r.x1 <= r.x0 || r.y1 <= r.y0) {
				return (!ctx->plot->group_end ||
					(ctx->plot->group_end(ctx) == NSERROR_OK));
			}
			need_clip = true;

		} else if (overflow_x != CSS_OVERFLOW_VISIBLE) {
			r.x0 = x;
			r.y0 = clip->y0;
			r.x1 = x + padding_width;
			r.y1 = clip->y1;
			if (r.x0 < clip->x0) r.x0 = clip->x0;
			if (clip->x1 < r.x1) r.x1 = clip->x1;
			if (r.x1 <= r.x0) {
				return (!ctx->plot->group_end ||
					(ctx->plot->group_end(ctx) == NSERROR_OK));
			}
			need_clip = true;

		} else if (overflow_y != CSS_OVERFLOW_VISIBLE) {
			r.x0 = clip->x0;
			r.y0 = y;
			r.x1 = clip->x1;
			r.y1 = y + padding_height;
			if (r.y0 < clip->y0) r.y0 = clip->y0;
			if (clip->y1 < r.y1) r.y1 = clip->y1;
			if (r.y1 <= r.y0) {
				return (!ctx->plot->group_end ||
					(ctx->plot->group_end(ctx) == NSERROR_OK));
			}
			need_clip = true;
		}

		if (need_clip &&
		    (box->type == BOX_BLOCK ||
		     box->type == BOX_INLINE_BLOCK ||
		     box->type == BOX_TABLE_CELL || box->object)) {
			if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
				return false;
		}
	}

	/* text decoration */
	if (redraw_phase != PHASE_BLOCKS && (box->type != BOX_TEXT) &&
	    box->style &&
	    css_computed_text_decoration(box->style) !=	CSS_TEXT_DECORATION_NONE) {
		if (!html_redraw_text_decoration(box, x_parent, y_parent,
				scale, current_background_color, ctx))
			return false;
	}

	if (box->node != NULL) {
		exc = dom_html_element_get_tag_type(box->node, &tag_type);
		if (exc != DOM_NO_ERR) {
			tag_type = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
		}
	} else {
		tag_type = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	}

	if (box->object && width != 0 && height != 0) {
		struct content_redraw_data obj_data;

		x_scrolled = x - box_scrolled_x(box) * scale;
		y_scrolled = y - box_scrolled_y(box) * scale;

		obj_data.x = x_scrolled + padding_left;
		obj_data.y = y_scrolled + padding_top;
		obj_data.width = width;
		obj_data.height = height;
		obj_data.background_colour = current_background_color;
		obj_data.scale = scale;
		obj_data.repeat_x = false;
		obj_data.repeat_y = false;

		/* Apply object-fit to replaced elements */
		if (box->style) {
			uint8_t object_fit = css_computed_object_fit(
					box->style);
			if (object_fit != CSS_OBJECT_FIT_FILL) {
				int iw = html_box_object_width(
						&html->unit_len_ctx, box);
				int ih = html_box_object_height(
						&html->unit_len_ctx, box);
				if (iw > 0 && ih > 0) {
					int cw = width;
					int ch = height;
					int fw, fh;
					switch (object_fit) {
					case CSS_OBJECT_FIT_CONTAIN:
						if (iw * ch > ih * cw) {
							fw = cw;
							fh = (cw * ih) / iw;
						} else {
							fh = ch;
							fw = (ch * iw) / ih;
						}
						obj_data.x += (cw - fw) / 2;
						obj_data.y += (ch - fh) / 2;
						obj_data.width = fw;
						obj_data.height = fh;
						break;
					case CSS_OBJECT_FIT_COVER:
						if (iw * ch < ih * cw) {
							fw = cw;
							fh = (cw * ih) / iw;
						} else {
							fh = ch;
							fw = (ch * iw) / ih;
						}
						obj_data.x += (cw - fw) / 2;
						obj_data.y += (ch - fh) / 2;
						obj_data.width = fw;
						obj_data.height = fh;
						break;
					case CSS_OBJECT_FIT_NONE:
						obj_data.x += (cw - iw) / 2;
						obj_data.y += (ch - ih) / 2;
						obj_data.width = iw;
						obj_data.height = ih;
						break;
					case CSS_OBJECT_FIT_SCALE_DOWN:
						if (iw <= cw && ih <= ch) {
							obj_data.x += (cw-iw)/2;
							obj_data.y += (ch-ih)/2;
							obj_data.width = iw;
							obj_data.height = ih;
						} else {
							if (iw * ch > ih * cw) {
								fw = cw;
								fh = (cw*ih)/iw;
							} else {
								fh = ch;
								fw = (ch*iw)/ih;
							}
							obj_data.x += (cw-fw)/2;
							obj_data.y += (ch-fh)/2;
							obj_data.width = fw;
							obj_data.height = fh;
						}
						break;
					}
				}
			}
		}

		if (content_get_type(box->object) == CONTENT_HTML) {
			obj_data.x /= scale;
			obj_data.y /= scale;
		}

		/* Tighten clip for non-fill object-fit */
		struct rect obj_r = r;
		bool obj_clip_set = false, cut = false, shown;
		if (box->style && css_computed_object_fit(box->style) !=
				CSS_OBJECT_FIT_FILL) {
			int cx0 = x + padding_left;
			int cy0 = y + padding_top;
			int cx1 = cx0 + width;
			int cy1 = cy0 + height;
			if (cx0 > obj_r.x0) obj_r.x0 = cx0;
			if (cy0 > obj_r.y0) obj_r.y0 = cy0;
			if (cx1 < obj_r.x1) obj_r.x1 = cx1;
			if (cy1 < obj_r.y1) obj_r.y1 = cy1;
			if (obj_r.x0 < obj_r.x1 && obj_r.y0 < obj_r.y1) {
				ctx->plot->clip(ctx, &obj_r);
				obj_clip_set = true;
			}
		}

		if (round != NULL) {
			/* an image goes as far as the padding, whose curve is
			 * as much smaller */
			const int gap[4] = { padding_top,
				padding_width - padding_left - width,
				padding_height - padding_top - height,
				padding_left };
			struct round_rect image;

			html_round_inside(&inside, gap, &image);
			cut = html_round_start(&image, &obj_r, ctx);
		}
		shown = content_redraw(box->object, &obj_data, &obj_r, ctx);
		html_round_end(cut, ctx);
		if (!shown) {
			/* Show image fail */
			/* Unicode (U+FFFC) 'OBJECT REPLACEMENT CHARACTER' */
			const char *obj = "\xef\xbf\xbc";
			int obj_width;
			int obj_x = x + padding_left;
			nserror res;

			rect.x0 = x + padding_left;
			rect.y0 = y + padding_top;
			rect.x1 = x + padding_left + width - 1;
			rect.y1 = y + padding_top + height - 1;
			res = ctx->plot->rectangle(ctx, plot_style_broken_object, &rect);
			if (res != NSERROR_OK) {
				return false;
			}

			res = guit->layout->width(plot_fstyle_broken_object,
						  obj,
						  sizeof(obj) - 1,
						  &obj_width);
			if (res != NSERROR_OK) {
				obj_x += 1;
			} else {
				obj_x += width / 2 - obj_width / 2;
			}

			if (ctx->plot->text(ctx,
					    plot_fstyle_broken_object,
					    obj_x, y + padding_top + (int)(height * 0.75),
					    obj, sizeof(obj) - 1) != NSERROR_OK)
				return false;
		}
		if (obj_clip_set) {
			ctx->plot->clip(ctx, &r);
		}
	} else if (tag_type == DOM_HTML_ELEMENT_TYPE_CANVAS &&
		   box->node != NULL &&
		   box->flags & REPLACE_DIM) {
		/* Canvas to draw */
		struct bitmap *bitmap = NULL;
		exc = dom_node_get_user_data(box->node,
					     corestring_dom___ns_key_canvas_node_data,
					     &bitmap);
		if (exc != DOM_NO_ERR) {
			bitmap = NULL;
		}
		if (bitmap != NULL) {
			bool cut = html_round_start(round != NULL ? &inside :
					NULL, &r, ctx);
			nserror res = ctx->plot->bitmap(ctx, bitmap,
					x + padding_left, y + padding_top,
					width, height, current_background_color,
					BITMAPF_NONE);

			html_round_end(cut, ctx);
			if (res != NSERROR_OK)
				return false;
		}
	} else if (box->iframe) {
		/* Offset is passed to browser window redraw unscaled */
		bool cut = html_round_start(round != NULL ? &inside : NULL,
				&r, ctx);

		browser_window_redraw(box->iframe,
				x + padding_left,
				y + padding_top, &r, ctx);
		html_round_end(cut, ctx);

	} else if (box->gadget && box->gadget->type == GADGET_CHECKBOX) {
		if (!html_redraw_checkbox(x + padding_left, y + padding_top,
				width, height, box->gadget->selected, ctx))
			return false;

	} else if (box->gadget && box->gadget->type == GADGET_RADIO) {
		if (!html_redraw_radio(x + padding_left, y + padding_top,
				width, height, box->gadget->selected, ctx))
			return false;

	} else if (box->gadget && box->gadget->type == GADGET_FILE) {
		if (!html_redraw_file(x + padding_left, y + padding_top,
				width, height, box, scale,
				current_background_color, &html->unit_len_ctx, ctx))
			return false;

	} else if (box->gadget &&
			(box->gadget->type == GADGET_TEXTAREA ||
			box->gadget->type == GADGET_PASSWORD ||
			box->gadget->type == GADGET_TEXTBOX)) {
		bool cut = html_round_start(round != NULL ? &inside : NULL,
				&r, ctx);

		textarea_redraw(box->gadget->data.text.ta, x, y,
				current_background_color, scale, &r, ctx);
		html_round_end(cut, ctx);

	} else if (box->text) {
		if (!html_redraw_text_box(html, box, x, y, &r, scale,
				current_background_color, ctx))
			return false;

	} else {
		bool cut = html_round_start(round != NULL &&
				(overflow_x != CSS_OVERFLOW_VISIBLE ||
				overflow_y != CSS_OVERFLOW_VISIBLE) ?
				&inside : NULL, &r, ctx);
		bool ok = html_redraw_box_children(html, box, x_parent,
				y_parent, &r, scale, current_background_color,
				ctx);

		html_round_end(cut, ctx);
		if (ok == false)
			return false;
	}

	if (box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
			box->type == BOX_TABLE_CELL || box->type == BOX_INLINE)
		if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
			return false;

	/* list marker */
	if (redraw_phase != PHASE_BLOCKS && box->list_marker) {
		if (!html_redraw_box(html, box->list_marker,
				x_parent + box->x -
				box_scrolled_x(box),
				y_parent + box->y -
				box_scrolled_y(box),
				clip, scale, current_background_color, ctx))
			return false;
	}

	/* scrollbars */
	if (redraw_phase != PHASE_BLOCKS &&
	    ((box->style && box->type != BOX_BR &&
	      box->type != BOX_TABLE && box->type != BOX_INLINE &&
	      (box->gadget == NULL || box->gadget->type != GADGET_TEXTAREA) &&
	      (overflow_x == CSS_OVERFLOW_SCROLL ||
	       overflow_x == CSS_OVERFLOW_AUTO ||
	       overflow_y == CSS_OVERFLOW_SCROLL ||
	       overflow_y == CSS_OVERFLOW_AUTO)) ||
	     (box->object && content_get_type(box->object) ==
	      CONTENT_HTML)) && box->parent != NULL) {
		nserror res;
		bool has_x_scroll = (overflow_x == CSS_OVERFLOW_SCROLL);
		bool has_y_scroll = (overflow_y == CSS_OVERFLOW_SCROLL);
		bool cut;

		has_x_scroll |= (overflow_x == CSS_OVERFLOW_AUTO) &&
				box_bar_room(box, BOTTOM) != 0;
		has_y_scroll |= (overflow_y == CSS_OVERFLOW_AUTO) &&
				box_bar_room(box, RIGHT) != 0;

		res = box_handle_scrollbars((struct content *)html,
					    box, has_x_scroll, has_y_scroll);
		if (res != NSERROR_OK) {
			NSLOG(netsurf, INFO, "%s", messages_get_errorcode(res));
			return false;
		}

		cut = html_round_start(round != NULL ? &inside : NULL, clip,
				ctx);
		if (box->scroll_x != NULL)
			scrollbar_redraw(box->scroll_x,
					x_parent + box->x,
					y_parent + box->y + box->padding[TOP] +
					box->height + box->padding[BOTTOM] -
					SCROLLBAR_WIDTH, clip, scale, ctx);
		if (box->scroll_y != NULL)
			scrollbar_redraw(box->scroll_y,
					x_parent + box->x + box->padding[LEFT] +
					box->width + box->padding[RIGHT] -
					SCROLLBAR_WIDTH,
					y_parent + box->y, clip, scale, ctx);
		html_round_end(cut, ctx);
	}

	if (box->type == BOX_BLOCK || box->type == BOX_INLINE_BLOCK ||
	    box->type == BOX_TABLE_CELL || box->type == BOX_INLINE) {
		if (ctx->plot->clip(ctx, clip) != NSERROR_OK)
			return false;
	}

	return ((!plot->group_end) || (ctx->plot->group_end(ctx) == NSERROR_OK));
}



/** Begin what is seen only within the padding edge of a box, if its corners
 * are round */
static bool start_within(const html_content *html, const struct box *box,
		int x_parent, int y_parent, const struct rect *clip,
		float scale, const struct redraw_context *ctx)
{
	const int x = x_parent + box->x, y = y_parent + box->y;
	const struct rect edge = {
		(x - box->border[LEFT].width) * scale,
		(y - box->border[TOP].width) * scale,
		(x + box->padding[LEFT] + box->width + box->padding[RIGHT] +
				box->border[RIGHT].width) * scale,
		(y + box->padding[TOP] + box->height + box->padding[BOTTOM] +
				box->border[BOTTOM].width) * scale
	};
	const int width[4] = {
		[TOP] = box->border[TOP].width * scale,
		[RIGHT] = box->border[RIGHT].width * scale,
		[BOTTOM] = box->border[BOTTOM].width * scale,
		[LEFT] = box->border[LEFT].width * scale
	};
	struct round_rect outside, inside;

	if (html_round_box(box->style, &html->unit_len_ctx, &edge, scale, true,
			true, &outside) == false)
		return false;
	html_round_inside(&outside, width, &inside);
	return html_round_start(&inside, clip, ctx);
}

/**
 * Recursively draw a box, the positioned ones in it after the rest.
 *
 * x, y, clip_[xy][01] are in target coordinates.
 */
bool html_redraw_box(const html_content *html, struct box *box,
		int x_parent, int y_parent,
		const struct rect *clip, const float scale,
		colour current_background_color,
		const struct redraw_context *ctx)
{
	struct redraw_layer layer = { NULL, 0, 0 };
	struct redraw_layer *outer = redraw_layer;
	struct redraw_fixed_boxes list = { NULL, 0, 0, 0, *clip,
			current_background_color };
	struct redraw_fixed_boxes *outer_fixed = redraw_fixed;
	unsigned int outer_in_fixed = redraw_in_fixed;
	bool fixed = box_is_at_window(box);
	bool ok, cut;
	size_t i;

	if (box->parent != NULL && !box_makes_layer(box))
		return redraw_box(html, box, x_parent, y_parent, clip, scale,
				current_background_color, ctx);

	/* the root faded as a whole is painted within itself: the list is there */
	if (box->parent == NULL && (opacity_group_box != box ||
			redraw_fixed == NULL)) {
		redraw_in_fixed = 0;
		redraw_fixed = NULL;
		if (html->layout_has_fixed) {
			/* at the window, wherever the page is scrolled to */
			int sx, sy;

			html_window_scrolled((html_content *) html, &sx, &sy);
			if (!redraw_list_fixed(&list, box, x_parent + sx,
					y_parent + sy)) {
				free(list.boxes);
				redraw_in_fixed = outer_in_fixed;
				redraw_fixed = outer_fixed;
				return false;
			}
			list.left = list.count;
			redraw_fixed = &list;
		}
	}
	redraw_layer = &layer;
	if (fixed)
		redraw_in_fixed++;
	ok = redraw_box(html, box, x_parent, y_parent, clip, scale,
			current_background_color, ctx) &&
			redraw_take_fixed(&layer, box);

	for (i = 0; i < layer.count; i++)
		layer.boxes[i].order = i;
	if (layer.count > 1)
		qsort(layer.boxes, layer.count, sizeof *layer.boxes,
				redraw_later_cmp);
	cut = layer.count > 0 && box->parent != NULL && box->style != NULL &&
			(box_overflow_x(box) != CSS_OVERFLOW_VISIBLE ||
			box_overflow_y(box) != CSS_OVERFLOW_VISIBLE) &&
			start_within(html, box, x_parent, y_parent, clip,
				scale, ctx);
	for (i = 0; ok && i < layer.count; i++) {
		struct redraw_later *later = &layer.boxes[i];

		if (later->fixed != NULL) {
			if (later->fixed->done)
				continue;	/* in the layer it is in */
			later->fixed->done = true;
			redraw_fixed->left--;
		}
		ok = html_redraw_box(html, later->box,
				later->x_parent, later->y_parent,
				&later->clip, scale, later->background, ctx);
	}
	html_round_end(cut, ctx);
	free(layer.boxes);
	free(list.boxes);
	redraw_layer = outer;
	redraw_fixed = outer_fixed;
	redraw_in_fixed = outer_in_fixed;
	return ok;
}
