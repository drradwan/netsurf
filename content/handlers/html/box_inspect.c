/*
 * Copyright 2008 Michael Drake <tlsa@netsurf-browser.org>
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
 * implementation of box tree inspection.
 */

#include <stdio.h>
#include <dom/dom.h>

#include "utils/utils.h"
#include "utils/nsurl.h"
#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/content.h"
#include "netsurf/mouse.h"
#include "css/utils.h"
#include "css/dump.h"
#include "desktop/scrollbar.h"

#include "html/private.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/object.h"
#include "html/geometry.h"
#include "html/transform.h"

/**
 * Direction to move in a box-tree walk
 */
enum box_walk_dir {
		   BOX_WALK_CHILDREN,
		   BOX_WALK_PARENT,
		   BOX_WALK_NEXT_SIBLING,
		   BOX_WALK_FLOAT_CHILDREN,
		   BOX_WALK_NEXT_FLOAT_SIBLING,
		   BOX_WALK_FLOAT_CONTAINER
};

#define box_is_float(box) (box->type == BOX_FLOAT_LEFT ||	\
			   box->type == BOX_FLOAT_RIGHT)

/**
 * Determine if a point lies within a box.
 *
 * \param[in]  unit_len_ctx     CSS length conversion context to use.
 * \param[in]  box         Box to consider
 * \param[in]  x           Coordinate relative to box
 * \param[in]  y           Coordinate relative to box
 * \param[out] physically  If function returning true, physically is set true
 *                         iff point is within the box's physical dimensions and
 *                         false if the point is not within the box's physical
 *                         dimensions but is in the area defined by the box's
 *                         descendants.  If function returns false, physically
 *                         is undefined.
 * \return  true if the point is within the box or a descendant box
 *
 * This is a helper function for box_at_point().
 */
static bool
box_contains_point(const css_unit_ctx *unit_len_ctx,
		   const struct box *box,
		   int x,
		   int y,
		   bool *physically)
{
	css_computed_clip_rect css_rect;

	if (box_is_transformed(box) && box_transform_is_flat(unit_len_ctx,
			box))
		return false;
	if (box->style != NULL &&
	    css_computed_position(box->style) == CSS_POSITION_ABSOLUTE &&
	    css_computed_clip(box->style, &css_rect) == CSS_CLIP_RECT) {
		/* We have an absolutly positioned box with a clip rect */
		struct rect r = {
				 .x0 = box->border[LEFT].width,
				 .y0 = box->border[TOP].width,
				 .x1 = box->padding[LEFT] + box->width +
				 box->border[RIGHT].width +
				 box->padding[RIGHT],
				 .y1 = box->padding[TOP] + box->height +
				 box->border[BOTTOM].width +
				 box->padding[BOTTOM]
		};
		if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) {
			*physically = true;
		} else {
			*physically = false;
		}

		/* Adjust rect to css clip region */
		if (css_rect.left_auto == false) {
			r.x0 += FIXTOINT(css_unit_len2device_px(
						box->style,
						unit_len_ctx,
						css_rect.left,
						css_rect.lunit));
		}
		if (css_rect.top_auto == false) {
			r.y0 += FIXTOINT(css_unit_len2device_px(
						box->style,
						unit_len_ctx,
						css_rect.top,
						css_rect.tunit));
		}
		if (css_rect.right_auto == false) {
			r.x1 = box->border[LEFT].width +
				FIXTOINT(css_unit_len2device_px(
						box->style,
						unit_len_ctx,
						css_rect.right,
						css_rect.runit));
		}
		if (css_rect.bottom_auto == false) {
			r.y1 = box->border[TOP].width +
				FIXTOINT(css_unit_len2device_px(
						box->style,
						unit_len_ctx,
						css_rect.bottom,
						css_rect.bunit));
		}

		/* Test if point is in clipped box */
		if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) {
			/* inside clip area */
			return true;
		}

		/* Not inside clip area */
		return false;
	}
	if (x >= -box->border[LEFT].width &&
	    x < box->padding[LEFT] + box->width +
	    box->padding[RIGHT] + box->border[RIGHT].width &&
	    y >= -box->border[TOP].width &&
	    y < box->padding[TOP] + box->height +
	    box->padding[BOTTOM] + box->border[BOTTOM].width) {
		*physically = true;
		return true;
	}
	if (box->list_marker && box->list_marker->x - box->x <= x +
	    box->list_marker->border[LEFT].width &&
	    x < box->list_marker->x - box->x +
	    box->list_marker->padding[LEFT] +
	    box->list_marker->width +
	    box->list_marker->border[RIGHT].width +
	    box->list_marker->padding[RIGHT] &&
	    box->list_marker->y - box->y <= y +
	    box->list_marker->border[TOP].width &&
	    y < box->list_marker->y - box->y +
	    box->list_marker->padding[TOP] +
	    box->list_marker->height +
	    box->list_marker->border[BOTTOM].width +
	    box->list_marker->padding[BOTTOM]) {
		*physically = true;
		return true;
	}
	if ((box->style && box_overflow_x(box) ==
	     CSS_OVERFLOW_VISIBLE) || !box->style) {
		if (box->descendant_x0 <= x &&
		    x < box->descendant_x1) {
			*physically = false;
			return true;
		}
	}
	if ((box->style && box_overflow_y(box) ==
	     CSS_OVERFLOW_VISIBLE) || !box->style) {
		if (box->descendant_y0 <= y &&
		    y < box->descendant_y1) {
			*physically = false;
			return true;
		}
	}
	return false;
}


/** Whether the window scrolls in the place of a box */
static bool scrolls_as_window(const struct box *box)
{
	const struct box *root = box->parent;

	if (root == NULL)
		return true;
	return (box->flags & IS_BODY) != 0 && root->parent == NULL &&
			root->style != NULL &&
			css_computed_overflow_x(root->style) ==
					CSS_OVERFLOW_VISIBLE &&
			css_computed_overflow_y(root->style) ==
					CSS_OVERFLOW_VISIBLE;
}

static enum css_overflow_e used_overflow(const struct box *box,
		enum css_overflow_e computed)
{
	return (computed == CSS_OVERFLOW_SCROLL ||
			computed == CSS_OVERFLOW_AUTO) &&
			scrolls_as_window(box) ? CSS_OVERFLOW_VISIBLE :
			computed;
}

/* Exported function documented in html/box_inspect.h */
enum css_overflow_e box_overflow_x(const struct box *box)
{
	return box->style == NULL ? CSS_OVERFLOW_VISIBLE : used_overflow(box,
			css_computed_overflow_x(box->style));
}

/* Exported function documented in html/box_inspect.h */
enum css_overflow_e box_overflow_y(const struct box *box)
{
	return box->style == NULL ? CSS_OVERFLOW_VISIBLE : used_overflow(box,
			css_computed_overflow_y(box->style));
}


/**
 * Move from box to next box in given direction, adjusting for box coord change
 *
 * \param b box to move from from
 * \param dir direction to move in
 * \param x box's global x-coord, updated to position of next box
 * \param y box's global y-coord, updated to position of next box
 *
 * If no box can be found in given direction, NULL is returned.
 */
static inline struct box *
box_move_xy(struct box *b, enum box_walk_dir dir, int *x, int *y)
{
	struct box *rb = NULL;

	switch (dir) {
	case BOX_WALK_CHILDREN:
		b = b->children;
		if (b == NULL)
			break;
		*x += b->x;
		*y += b->y;
		if (!box_is_float(b)) {
			rb = b;
			break;
		}
		fallthrough;

	case BOX_WALK_NEXT_SIBLING:
		do {
			*x -= b->x;
			*y -= b->y;
			b = b->next;
			if (b == NULL)
				break;
			*x += b->x;
			*y += b->y;
		} while (box_is_float(b));
		rb = b;
		break;

	case BOX_WALK_PARENT:
		*x -= b->x;
		*y -= b->y;
		rb = b->parent;
		break;

	case BOX_WALK_FLOAT_CHILDREN:
		b = b->float_children;
		if (b == NULL)
			break;
		*x += b->x;
		*y += b->y;
		rb = b;
		break;

	case BOX_WALK_NEXT_FLOAT_SIBLING:
		*x -= b->x;
		*y -= b->y;
		b = b->next_float;
		if (b == NULL)
			break;
		*x += b->x;
		*y += b->y;
		rb = b;
		break;

	case BOX_WALK_FLOAT_CONTAINER:
		*x -= b->x;
		*y -= b->y;
		rb = b->float_container;
		break;

	default:
		assert(0 && "Bad box walk type.");
	}

	return rb;
}


/**
 * Where a box is for box_move_xy(), after what is in it: there it was moved by
 * its scroll, and a box at the window is not where the boxes around it are
 */
static void box_leave_xy(struct box *b, int *x, int *y, bool scrolled)
{
	if (scrolled) {
		*x += box_scrolled_x(b);
		*y += box_scrolled_y(b);
	}
	if (box_is_at_window(b) && b->parent != NULL) {
		box_coords(b->parent, x, y);
		*x += b->x - box_scrolled_x(b->parent);
		*y += b->y - box_scrolled_y(b->parent);
	}
}


/**
 * Itterator for walking to next box in interaction order
 *
 * \param b	box to find next box from
 * \param x	box's global x-coord, updated to position of next box
 * \param y	box's global y-coord, updated to position of next box
 * \param skip_children	whether to skip box's children
 *
 * This walks to a boxes float children before its children.  When walking
 * children, floating boxes are skipped.
 */
static inline struct box *
box_next_xy(struct box *b, int *x, int *y, bool skip_children)
{
	struct box *n;
	int tx, ty;

	assert(b != NULL);

	if (skip_children) {
		/* Caller is not interested in any kind of children */
		box_leave_xy(b, x, y, false);
		goto skip_children;
	}

	tx = *x; ty = *y;
	n = box_move_xy(b, BOX_WALK_FLOAT_CHILDREN, &tx, &ty);
	if (n) {
		/* Next node is float child */
		*x = tx;
		*y = ty;
		return n;
	}
 done_float_children:

	tx = *x; ty = *y;
	n = box_move_xy(b, BOX_WALK_CHILDREN, &tx, &ty);
	if (n) {
		/* Next node is child */
		*x = tx;
		*y = ty;
		return n;
	}
	box_leave_xy(b, x, y, true);

 skip_children:
	tx = *x; ty = *y;
	n = box_move_xy(b, BOX_WALK_NEXT_FLOAT_SIBLING, &tx, &ty);
	if (n) {
		/* Go to next float sibling */
		*x = tx;
		*y = ty;
		return n;
	}

	if (box_is_float(b)) {
		/* Done floats, but the float container may have children,
		 * or siblings, or ansestors with siblings.  Change to
		 * float container and move past handling its float children.
		 */
		b = box_move_xy(b, BOX_WALK_FLOAT_CONTAINER, x, y);
		goto done_float_children;
	}

	/* Go to next sibling, or nearest ancestor with next sibling. */
	while (b) {
		while (!b->next && b->parent) {
			b = box_move_xy(b, BOX_WALK_PARENT, x, y);
			box_leave_xy(b, x, y, true);
			if (box_is_float(b)) {
				/* Go on to next float, if there is one */
				goto skip_children;
			}
		}
		if (!b->next) {
			/* No more boxes */
			return NULL;
		}

		tx = *x; ty = *y;
		n = box_move_xy(b, BOX_WALK_NEXT_SIBLING, &tx, &ty);
		if (n) {
			/* Go to non-float (ancestor) sibling */
			*x = tx;
			*y = ty;
			return n;

		} else if (b->parent) {
			b = box_move_xy(b, BOX_WALK_PARENT, x, y);
			box_leave_xy(b, x, y, true);
			if (box_is_float(b)) {
				/* Go on to next float, if there is one */
				goto skip_children;
			}

		} else {
			/* No more boxes */
			return NULL;
		}
	}

	assert(b != NULL);
	return NULL;
}


/**
 * Check whether box is nearer mouse coordinates than current nearest box
 *
 * \param  box      box to test
 * \param  bx	    position of box, in global document coordinates
 * \param  by	    position of box, in global document coordinates
 * \param  x	    mouse point, in global document coordinates
 * \param  y	    mouse point, in global document coordinates
 * \param  dir      direction in which to search (-1 = above-left,
 *						  +1 = below-right)
 * \param  nearest  nearest text box found, or NULL if none
 *		    updated if box is nearer than existing nearest
 * \param  tx	    position of text_box, in global document coordinates
 *		    updated if box is nearer than existing nearest
 * \param  ty	    position of text_box, in global document coordinates
 *		    updated if box is nearer than existing nearest
 * \param  nr_xd    distance to nearest text box found
 *		    updated if box is nearer than existing nearest
 * \param  nr_yd    distance to nearest text box found
 *		    updated if box is nearer than existing nearest
 * \return true if mouse point is inside box
 */
static bool
box_nearer_text_box(struct box *box,
		    int bx, int by,
		    int x, int y,
		    int dir,
		    struct box **nearest,
		    int *tx, int *ty,
		    int *nr_xd, int *nr_yd)
{
	int w = box->padding[LEFT] + box->width + box->padding[RIGHT];
	int h = box->padding[TOP] + box->height + box->padding[BOTTOM];
	int y1 = by + h;
	int x1 = bx + w;
	int yd = INT_MAX;
	int xd = INT_MAX;

	if (x >= bx && x1 > x && y >= by && y1 > y) {
		*nearest = box;
		*tx = bx;
		*ty = by;
		return true;
	}

	if (box->parent->list_marker != box) {
		if (dir < 0) {
			/* consider only those children (partly) above-left */
			if (by <= y && bx < x) {
				yd = y <= y1 ? 0 : y - y1;
				xd = x <= x1 ? 0 : x - x1;
			}
		} else {
			/* consider only those children (partly) below-right */
			if (y1 > y && x1 > x) {
				yd = y > by ? 0 : by - y;
				xd = x > bx ? 0 : bx - x;
			}
		}

		/* give y displacement precedence over x */
		if (yd < *nr_yd || (yd == *nr_yd && xd <= *nr_xd)) {
			*nr_yd = yd;
			*nr_xd = xd;
			*nearest = box;
			*tx = bx;
			*ty = by;
		}
	}
	return false;
}


/**
 * Pick the text box child of 'box' that is closest to and above-left
 * (dir -ve) or below-right (dir +ve) of the point 'x,y'
 *
 * \param  box      parent box
 * \param  bx	    position of box, in global document coordinates
 * \param  by	    position of box, in global document coordinates
 * \param  fx	    position of float parent, in global document coordinates
 * \param  fy	    position of float parent, in global document coordinates
 * \param  x	    mouse point, in global document coordinates
 * \param  y	    mouse point, in global document coordinates
 * \param  dir      direction in which to search (-1 = above-left,
 *						  +1 = below-right)
 * \param  nearest  nearest text box found, or NULL if none
 *		    updated if a descendant of box is nearer than old nearest
 * \param  tx	    position of nearest, in global document coordinates
 *		    updated if a descendant of box is nearer than old nearest
 * \param  ty	    position of nearest, in global document coordinates
 *		    updated if a descendant of box is nearer than old nearest
 * \param  nr_xd    distance to nearest text box found
 *		    updated if a descendant of box is nearer than old nearest
 * \param  nr_yd    distance to nearest text box found
 *		    updated if a descendant of box is nearer than old nearest
 * \return true if mouse point is inside text_box
 */
static bool
box_nearest_text_box(const css_unit_ctx *unit_len_ctx,
		     struct box *box,
		     int bx, int by,
		     int fx, int fy,
		     int x, int y,
		     int dir,
		     struct box **nearest,
		     int *tx, int *ty,
		     int *nr_xd, int *nr_yd)
{
	struct box *child = box->children;
	int c_bx, c_by;
	int c_fx, c_fy;
	bool in_box = false;

	/* Places in a transformed box are those it was laid out with */
	box_transform_from_around(unit_len_ctx, box, &x, &y);

	if (*nearest == NULL) {
		*nr_xd = INT_MAX / 2; /* displacement of 'nearest so far' */
		*nr_yd = INT_MAX / 2;
	}
	if (box->type == BOX_INLINE_CONTAINER) {
		int bw = box->padding[LEFT] + box->width + box->padding[RIGHT];
		int bh = box->padding[TOP] + box->height + box->padding[BOTTOM];
		int b_y1 = by + bh;
		int b_x1 = bx + bw;
		if (x >= bx && b_x1 > x && y >= by && b_y1 > y) {
			in_box = true;
		}
	}

	while (child) {
		if (child->type == BOX_FLOAT_LEFT ||
		    child->type == BOX_FLOAT_RIGHT) {
			c_bx = fx + child->x -
				box_scrolled_x(child);
			c_by = fy + child->y -
				box_scrolled_y(child);
		} else {
			c_bx = bx + child->x -
				box_scrolled_x(child);
			c_by = by + child->y -
				box_scrolled_y(child);
		}
		if (child->float_children) {
			c_fx = c_bx;
			c_fy = c_by;
		} else {
			c_fx = fx;
			c_fy = fy;
		}
		if (in_box && child->text && !child->object) {
			if (box_nearer_text_box(child,
						c_bx, c_by, x, y, dir, nearest,
						tx, ty, nr_xd, nr_yd))
				return true;
		} else {
			if (child->list_marker) {
				if (box_nearer_text_box(
						child->list_marker,
						c_bx + child->list_marker->x,
						c_by + child->list_marker->y,
						x, y, dir, nearest,
						tx, ty, nr_xd, nr_yd))
					return true;
			}
			if (box_nearest_text_box(unit_len_ctx, child, c_bx, c_by,
						 c_fx, c_fy,
						 x, y, dir, nearest, tx, ty,
						 nr_xd, nr_yd))
				return true;
		}
		child = child->next;
	}

	return false;
}


/* Exported function documented in html/box.h */
void box_coords(struct box *box, int *x, int *y)
{
	/* what is around a box at the window does not scroll it */
	bool fixed = false;

	*x = box->x;
	*y = box->y;
	while (box->parent) {
		if (box_is_at_window(box))
			fixed = true;
		if (box_is_float(box)) {
			assert(box->float_container);
			box = box->float_container;
		} else {
			box = box->parent;
		}
		*x += box->x;
		*y += box->y;
		if (!fixed) {
			*x -= box_scrolled_x(box);
			*y -= box_scrolled_y(box);
		}
	}
}


/* Exported function documented in html/box_inspect.h */
bool box_in_fixed(const struct box *box)
{
	for (; box != NULL; box = box_is_float(box) ?
			box->float_container : box->parent) {
		if (box_is_at_window(box))
			return true;
	}
	return false;
}


/* Exported function documented in html/box.h */
void box_bounds(struct box *box, struct rect *r)
{
	int width, height;

	box_coords(box, &r->x0, &r->y0);

	width = box->padding[LEFT] + box->width + box->padding[RIGHT];
	height = box->padding[TOP] + box->height + box->padding[BOTTOM];

	r->x1 = r->x0 + width;
	r->y1 = r->y0 + height;
}


/* exported interface documented in html/box_inspect.h */
bool box_has_mask(const struct box *box)
{
	lwc_string *image = NULL;

	/** \todo gradients as masks */
	return box->style != NULL && css_computed_mask_image(box->style,
			&image) == CSS_BACKGROUND_IMAGE_IMAGE &&
			image != NULL && css_is_gradient(image) == false;
}

/** Whether a box is painted as a whole, with all in it: one that is faded or
 * masked. A text or an anonymous box may have the style of such a one. */
static bool is_group(const struct box *box)
{
	css_fixed opacity = INTTOFIX(1);

	if (box->node == NULL && (box->flags & GENERATED) == 0)
		return false;
	css_computed_opacity(box->style, &opacity);
	return opacity < INTTOFIX(1) || box_has_mask(box);
}

/* exported interface documented in html/box_inspect.h */
bool box_makes_layer(const struct box *box)
{
	return box->style != NULL &&
			(css_computed_position(box->style) !=
					CSS_POSITION_STATIC ||
			 box_is_transformed(box) || is_group(box)) &&
			(box->type == BOX_BLOCK ||
			 box->type == BOX_INLINE_BLOCK ||
			 box->type == BOX_TABLE ||
			 box->type == BOX_FLEX ||
			 box->type == BOX_INLINE_FLEX);
}

/* exported interface documented in html/box_inspect.h */
bool box_is_at_window(const struct box *box)
{
	return box_makes_layer(box) && css_computed_position(box->style) ==
			CSS_POSITION_FIXED && (box->flags & FIXED_WITHIN) == 0;
}

/* exported interface documented in html/box_inspect.h */
int32_t box_layer_z(const struct box *box)
{
	int32_t z = 0;

	/* A transform alone makes a layer, but z-index is not for it */
	if (css_computed_position(box->style) == CSS_POSITION_STATIC ||
			css_computed_z_index(box->style, &z) !=
					CSS_Z_INDEX_SET)
		return 0;
	return z;
}

/** Whether a box has a position and a z-index */
static bool has_z(const struct box *box)
{
	int32_t z;

	return box_makes_layer(box) && css_computed_position(box->style) !=
					CSS_POSITION_STATIC &&
			css_computed_z_index(box->style, &z) ==
					CSS_Z_INDEX_SET;
}

/* exported interface documented in html/box_inspect.h */
int32_t box_z_within(const struct box *box, const struct box *layer)
{
	const struct box *b, *outermost = NULL;
	int32_t z = box_layer_z(box);
	bool counts = z != 0;	/* its own, among the layer's */

	if (!box_is_at_window(box) ||
			(z < 0 && box_fixed_layer(box) == layer))
		return z;
	for (b = box->parent; b != NULL && b != layer && b->parent != NULL;
			b = b->parent) {
		if (box_is_at_window(b))
			return z;	/* it is in that one's layer */
		if (box_makes_layer(b))
			outermost = b;
		if (has_z(b))
			counts = false;
	}
	return counts || outermost == NULL ? z : box_layer_z(outermost);
}

/* exported interface documented in html/box_inspect.h */
bool box_is_before(const struct box *a, const struct box *b)
{
	const struct box *up, *next;
	unsigned int da = 0, db = 0;

	for (up = a; up->parent != NULL; up = up->parent)
		da++;
	for (up = b; up->parent != NULL; up = up->parent)
		db++;
	if (a == b)
		return false;
	for (; da > db; da--) {
		a = a->parent;
		if (a == b)
			return false;	/* in b */
	}
	for (; db > da; db--) {
		b = b->parent;
		if (a == b)
			return true;	/* b is in a */
	}
	while (a->parent != b->parent) {
		a = a->parent;
		b = b->parent;
	}
	/* from both at once: the nearer end is found first */
	for (up = a->next, next = b->next; ; up = up->next, next = next->next) {
		if (up == b || next == NULL)
			return true;
		if (next == a || up == NULL)
			return false;
	}
}

/* exported interface documented in html/box_inspect.h */
const struct box *box_fixed_layer(const struct box *box)
{
	const struct box *b, *layer = NULL;
	int32_t z = box_layer_z(box);

	for (b = box->parent; b->parent != NULL; b = b->parent) {
		if (box_is_at_window(b))
			return layer != NULL ? layer : b;
		if (b->style == NULL)
			continue;
		if (layer == NULL && box_makes_layer(b) &&
				(z == 0 || has_z(b)))
			layer = b;
		/* What is below the rest of a layer is painted before that,
		 * and only round corners would cut it */
		if (is_group(b) || (z >= 0 &&
				(box_overflow_x(b) != CSS_OVERFLOW_VISIBLE ||
				box_overflow_y(b) != CSS_OVERFLOW_VISIBLE)))
			layer = NULL;
	}
	return layer != NULL ? layer : b;
}

/** The box whose layer a box is painted in, as html_redraw_box() has it */
static const struct box *layer_around(const struct box *box)
{
	const struct box *b;

	if (box_is_at_window(box))
		return box_fixed_layer(box);
	for (b = box->parent; b != NULL && b->parent != NULL; b = b->parent)
		if (box_makes_layer(b))
			return b;
	return b;
}

/** The layer that a box is painted in, or that it makes */
static const struct box *layer_of(const struct box *box)
{
	if (box->parent == NULL || box_makes_layer(box))
		return box;
	return layer_around(box);
}

static unsigned int layer_depth(const struct box *layer)
{
	unsigned int depth = 0;

	for (; layer->parent != NULL; layer = layer_around(layer))
		depth++;
	return depth;
}

static bool is_around(const struct box *box, const struct box *b)
{
	for (; b != NULL; b = b->parent)
		if (b == box)
			return true;
	return false;
}

/**
 * Whether a layer is over another that comes before it in the tree
 *
 * One with a negative z-index is below what is in the layer it is in, but over
 * the background of the boxes around it (CSS 2.1 Appendix E, 3).
 *
 * \param last  What was hit in the other one
 */
static bool is_over(const struct box *layer, const struct box *before,
		const struct box *last)
{
	unsigned int a = layer_depth(layer), b = layer_depth(before);
	unsigned int common = min(a, b);
	const struct box *upper = layer, *lower = before;
	int32_t za, zb;

	for (; a > common; a--) {
		upper = layer;
		layer = layer_around(layer);
	}
	for (; b > common; b--) {
		lower = before;
		before = layer_around(before);
	}
	if (layer == before) {	/* one in the other */
		if (upper != layer)
			return box_layer_z(upper) >= 0 ||
					is_around(last, upper);
		return lower == before || box_layer_z(lower) < 0;
	}
	while (layer != before) {
		upper = layer;
		lower = before;
		layer = layer_around(layer);
		before = layer_around(before);
	}
	za = box_z_within(upper, layer);
	zb = box_z_within(lower, layer);
	if (za != zb)
		return za > zb;
	/* what is fixed is looked at after the rest, wherever in the tree */
	return box_is_before(lower, upper);
}

/* exported interface documented in html/box_inspect.h */
bool box_can_be_hit(const struct box *box)
{
	return box->style == NULL || (css_computed_visibility(box->style) ==
			CSS_VISIBILITY_VISIBLE &&
			css_computed_pointer_events(box->style) !=
			CSS_POINTER_EVENTS_NONE);
}

/* exported interface documented in html/box_inspect.h */
const struct box *box_layer_at_point(const css_unit_ctx *unit_len_ctx,
		struct box *root, int sx, int sy, int *x, int *y)
{
	const struct box *top = root, *last = root;
	int pass;

	/* what is fixed is laid out where it is when the page is not scrolled */
	for (pass = 0; pass < 2; pass++) {
		const struct box *had = NULL;
		struct box *box = root;
		int box_x = 0, box_y = 0;
		int at_x = *x, at_y = *y;

		if (pass == 1) {
			at_x -= sx;
			at_y -= sy;
		}
		while ((box = box_at_point(unit_len_ctx, box, NULL, at_x, at_y,
				&box_x, &box_y)) != NULL) {
			const struct box *layer;

			/* what has no style is in one that has been here */
			if (box->style == NULL ||
					box_can_be_hit(box) == false ||
					box_in_fixed(box) != (pass == 1))
				continue;
			layer = layer_of(box);
			if (layer != had && layer != top &&
					is_over(layer, top, last))
				top = layer;
			if (layer == top)
				last = box;
			had = layer;
		}
	}
	if (box_in_fixed(top)) {
		*x -= sx;
		*y -= sy;
	}
	return top;
}

/** Whether a box is in a layer, or contains it */
static bool is_of_layer(const struct box *box, const struct box *layer)
{
	const struct box *b;

	if (layer_of(box) == layer)
		return true;
	for (b = layer; b != NULL; b = b->parent)
		if (b == box)
			return true;
	return false;
}

/** Whether a box around one that holds a fixed box cuts it away at a point:
 * box_at_point() has gone into it only for the fixed one */
static bool is_cut_away(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int x, int y)
{
	struct box *b;
	bool physically;

	/* those that hold none have the point, or it had not gone into them */
	while (!box_is_at_window(box) && box->parent != NULL) {
		int at_x = x, at_y = y, bx, by;

		b = box_is_float(box) ? box->float_container : box->parent;
		box = b;
		if ((b->flags & HOLDS_FIXED) == 0)
			continue;
		box_coords(b, &bx, &by);
		if (!box_transform_from_page(unit_len_ctx, b, &at_x, &at_y) ||
				!box_contains_point(unit_len_ctx, b,
					at_x - bx, at_y - by, &physically))
			return true;
	}
	return false;
}

/* Exported function documented in html/box.h */
struct box *
box_at_point(const css_unit_ctx *unit_len_ctx,
	     struct box *box, const struct box *layer,
	     const int x, const int y,
	     int *box_x, int *box_y)
{
	bool skip_children;
	bool physically;

	assert(box);

	skip_children = false;
	while ((box = box_next_xy(box, box_x, box_y, skip_children))) {
		int at_x = x, at_y = y;

		if (box_is_at_window(box))
			box_coords(box, box_x, box_y);
		if (box_transform_from_page(unit_len_ctx, box, &at_x, &at_y) &&
				box_contains_point(unit_len_ctx, box,
						at_x - *box_x, at_y - *box_y,
						&physically)) {
			*box_x -= box_scrolled_x(box);
			*box_y -= box_scrolled_y(box);

			if (physically && (layer == NULL ||
					is_of_layer(box, layer)) &&
					!is_cut_away(unit_len_ctx, box, x, y))
				return box;

			skip_children = false;
		} else if (box->flags & HOLDS_FIXED) {
			*box_x -= box_scrolled_x(box);
			*box_y -= box_scrolled_y(box);
			skip_children = false;
		} else {
			skip_children = true;
		}
	}

	return NULL;
}


/* Exported function documented in html/box.h */
struct box *box_find_by_id(struct box *box, lwc_string *id)
{
	struct box *a, *b;
	bool m;

	if (box->id != NULL &&
	    lwc_string_isequal(id, box->id, &m) == lwc_error_ok &&
	    m == true) {
		return box;
	}

	for (a = box->children; a; a = a->next) {
		if ((b = box_find_by_id(a, id)) != NULL) {
			return b;
		}
	}

	return NULL;
}


/* Exported function documented in html/box.h */
bool box_visible(struct box *box)
{
	/* visibility: hidden */
	if (box->style &&
	    css_computed_visibility(box->style) == CSS_VISIBILITY_HIDDEN) {
		return false;
	}

	return true;
}


/* Exported function documented in html/box.h */
void box_dump(FILE *stream, struct box *box, unsigned int depth, bool style)
{
	unsigned int i;
	struct box *c, *prev;

	for (i = 0; i != depth; i++) {
		fprintf(stream, "  ");
	}

	fprintf(stream, "%p ", box);
	fprintf(stream, "x%i y%i w%i h%i ",
		box->x, box->y, box->width, box->height);
	if (box->max_width != UNKNOWN_MAX_WIDTH) {
		fprintf(stream, "min%i max%i ", box->min_width, box->max_width);
	}
	fprintf(stream, "desc(%i %i %i %i) ",
		box->descendant_x0, box->descendant_y0,
		box->descendant_x1, box->descendant_y1);

	fprintf(stream, "m(%i %i %i %i) ",
		box->margin[TOP], box->margin[LEFT],
		box->margin[BOTTOM], box->margin[RIGHT]);

	switch (box->type) {
	case BOX_BLOCK:
		fprintf(stream, "BLOCK ");
		break;

	case BOX_INLINE_CONTAINER:
		fprintf(stream, "INLINE_CONTAINER ");
		break;

	case BOX_INLINE:
		fprintf(stream, "INLINE ");
		break;

	case BOX_INLINE_END:
		fprintf(stream, "INLINE_END ");
		break;

	case BOX_INLINE_BLOCK:
		fprintf(stream, "INLINE_BLOCK ");
		break;

	case BOX_TABLE:
		fprintf(stream, "TABLE [columns %i] ", box->columns);
		break;

	case BOX_TABLE_ROW:
		fprintf(stream, "TABLE_ROW ");
		break;

	case BOX_TABLE_CELL:
		fprintf(stream, "TABLE_CELL [columns %i, start %i, rows %i] ",
			box->columns,
			box->start_column,
			box->rows);
		break;

	case BOX_TABLE_ROW_GROUP:
		fprintf(stream, "TABLE_ROW_GROUP ");
		break;

	case BOX_FLOAT_LEFT:
		fprintf(stream, "FLOAT_LEFT ");
		break;

	case BOX_FLOAT_RIGHT:
		fprintf(stream, "FLOAT_RIGHT ");
		break;

	case BOX_BR:
		fprintf(stream, "BR ");
		break;

	case BOX_TEXT:
		fprintf(stream, "TEXT ");
		break;

	case BOX_FLEX:
		fprintf(stream, "FLEX ");
		break;

	case BOX_INLINE_FLEX:
		fprintf(stream, "INLINE_FLEX ");
		break;

	default:
		fprintf(stream, "Unknown box type ");
	}

	if (box->text)
		fprintf(stream, "%li '%.*s' ", (unsigned long) box->byte_offset,
			(int) box->length, box->text);
	if (box->space)
		fprintf(stream, "space ");
	if (box->object) {
		fprintf(stream, "(object '%s') ",
			nsurl_access(hlcache_handle_get_url(box->object)));
	}
	if (box->iframe) {
		fprintf(stream, "(iframe) ");
	}
	if (box->gadget)
		fprintf(stream, "(gadget) ");
	if (style && box->style)
		nscss_dump_computed_style(stream, box->style);
	if (box->href)
		fprintf(stream, " -> '%s'", nsurl_access(box->href));
	if (box->target)
		fprintf(stream, " |%s|", box->target);
	if (box->title)
		fprintf(stream, " [%s]", box->title);
	if (box->id)
		fprintf(stream, " ID:%s", lwc_string_data(box->id));
	if (box->type == BOX_INLINE || box->type == BOX_INLINE_END)
		fprintf(stream, " inline_end %p", box->inline_end);
	if (box->float_children)
		fprintf(stream, " float_children %p", box->float_children);
	if (box->next_float)
		fprintf(stream, " next_float %p", box->next_float);
	if (box->float_container)
		fprintf(stream, " float_container %p", box->float_container);
	if (box->col) {
		fprintf(stream, " (columns");
		for (i = 0; i != box->columns; i++) {
			fprintf(stream, " (%s %s %i %i %i)",
				((const char *[]) {
					"UNKNOWN",
					"FIXED",
					"AUTO",
					"PERCENT",
					"RELATIVE"
						})
				[box->col[i].type],
				((const char *[]) {
					"normal",
					"positioned"})
				[box->col[i].positioned],
				box->col[i].width,
				box->col[i].min, box->col[i].max);
		}
		fprintf(stream, ")");
	}
	if (box->node != NULL) {
		dom_string *name;
		if (dom_node_get_node_name(box->node, &name) == DOM_NO_ERR) {
			fprintf(stream, " <%s>", dom_string_data(name));
			dom_string_unref(name);
		}
	}
	fprintf(stream, "\n");

	if (box->list_marker) {
		for (i = 0; i != depth; i++)
			fprintf(stream, "  ");
		fprintf(stream, "list_marker:\n");
		box_dump(stream, box->list_marker, depth + 1, style);
	}

	for (c = box->children; c && c->next; c = c->next)
		;
	if (box->last != c)
		fprintf(stream, "warning: box->last %p (should be %p) "
			"(box %p)\n", box->last, c, box);
	for (prev = 0, c = box->children; c; prev = c, c = c->next) {
		if (c->parent != box)
			fprintf(stream, "warning: box->parent %p (should be "
				"%p) (box on next line)\n",
				c->parent, box);
		if (c->prev != prev)
			fprintf(stream, "warning: box->prev %p (should be "
				"%p) (box on next line)\n",
				c->prev, prev);
		box_dump(stream, c, depth + 1, style);
	}
}


/* exported interface documented in html/box.h */
bool box_vscrollbar_present(const struct box * const box)
{
	return box->padding[TOP] +
		box->height +
		box->padding[BOTTOM] +
		box->border[BOTTOM].width < box->descendant_y1;
}


/* exported interface documented in html/box.h */
bool box_hscrollbar_present(const struct box * const box)
{
	return box->padding[LEFT] +
		box->width +
		box->padding[RIGHT] +
		box->border[RIGHT].width < box->descendant_x1;
}


/** Whether a box can have scrollbars that html_redraw_box() makes */
static bool can_have_bars(const struct box *box)
{
	switch (box->type) {
	case BOX_BLOCK:
	case BOX_INLINE_BLOCK:
	case BOX_TABLE_CELL:
	case BOX_FLEX:
	case BOX_INLINE_FLEX:
		return box->style != NULL && box->parent != NULL &&
				box->gadget == NULL &&
				(box->flags & IFRAME) == 0 &&
				((box->flags & IS_REPLACED) == 0 ||
				(box->object != NULL &&
				html_object_is_document(box->object)));
	default:
		return false;
	}
}


/* exported interface documented in html/box_inspect.h */
int box_bar_room(const struct box *box, enum box_side side)
{
	enum css_overflow_e overflow;

	if (can_have_bars(box) == false)
		return 0;
	overflow = side == RIGHT ? box_overflow_y(box) : box_overflow_x(box);
	if (overflow == CSS_OVERFLOW_SCROLL || (overflow == CSS_OVERFLOW_AUTO &&
			(box->flags & (side == RIGHT ? BAR_RIGHT :
			BAR_BOTTOM)) != 0))
		return SCROLLBAR_WIDTH;
	return 0;
}


/* exported interface documented in html/box_inspect.h */
bool box_note_bars(const css_unit_ctx *unit_len_ctx, struct box *box,
		bool only_more)
{
	unsigned int bars = 0, had = box->flags & (BAR_RIGHT | BAR_BOTTOM);

	if (can_have_bars(box)) {
		bool right, bottom;

		if (box->object != NULL) {
			right = box_vscrollbar_present(box);
			bottom = box_hscrollbar_present(box);
		} else {
			/* beside the scrollbars there is room for now */
			int x1 = 0, y1 = 0;

			html_contents_end(unit_len_ctx, box, &x1, &y1);
			right = y1 > box->padding[TOP] + box->height +
					box->padding[BOTTOM] -
					box_bar_room(box, BOTTOM);
			bottom = x1 > box->padding[LEFT] + box->width +
					box->padding[RIGHT] -
					box_bar_room(box, RIGHT);
		}
		if (right && box_overflow_y(box) == CSS_OVERFLOW_AUTO)
			bars |= BAR_RIGHT;
		if (bottom && box_overflow_x(box) == CSS_OVERFLOW_AUTO)
			bars |= BAR_BOTTOM;
	}
	if (only_more)
		bars |= had;
	if (bars == had)
		return false;
	box->flags = (box->flags & ~(BAR_RIGHT | BAR_BOTTOM)) | bars;

	/* The widths of what it is in have that of the scrollbar */
	for (; box != NULL; box = box->parent)
		box->max_width = UNKNOWN_MAX_WIDTH;
	return true;
}


/* Exported function documented in html/box.h */
struct box *
box_pick_text_box(struct html_content *html,
		  int x, int y,
		  int dir,
		  int *dx, int *dy)
{
	struct box *text_box = NULL;
	struct box *box;
	int nr_xd, nr_yd;
	int bx, by;
	int fx, fy;
	int tx, ty;

	if (html == NULL)
		return NULL;

	box = html->layout;
	bx = box->margin[LEFT];
	by = box->margin[TOP];
	fx = bx;
	fy = by;

	if (!box_nearest_text_box(&html->unit_len_ctx, box, bx, by, fx, fy, x, y,
				  dir, &text_box, &tx, &ty, &nr_xd, &nr_yd)) {
		if (text_box && text_box->text && !text_box->object) {
			box_transform_from_page(&html->unit_len_ctx, text_box,
					&x, &y);
			int w = (text_box->padding[LEFT] +
				 text_box->width +
				 text_box->padding[RIGHT]);
			int h = (text_box->padding[TOP] +
				 text_box->height +
				 text_box->padding[BOTTOM]);
			int x1, y1;

			y1 = ty + h;
			x1 = tx + w;

			/* ensure point lies within the text box */
			if (x < tx) x = tx;
			if (y < ty) y = ty;
			if (y > y1) y = y1;
			if (x > x1) x = x1;
		}
	} else {
		box_transform_from_page(&html->unit_len_ctx, text_box, &x, &y);
	}

	/* return coordinates relative to box */
	*dx = x - tx;
	*dy = y - ty;

	return text_box;
}

/* exported interface documented in html/box_inspect.h */
bool box_can_be_contained(const struct box *box)
{
	switch (box->type) {
	case BOX_TABLE:
	case BOX_TABLE_ROW_GROUP:
	case BOX_TABLE_ROW:
	case BOX_TABLE_CELL:
		return false;
	default:
		return true;
	}
}


/* Exported function documented in html/box_inspect.h */
struct box *box_float_painter(const struct box *flt)
{
	struct box *box;

	for (box = flt->parent; box != NULL && box != flt->float_container;
			box = box->parent) {
		css_fixed opacity = 0;

		if (box->type != BOX_BLOCK || box->style == NULL)
			continue;
		css_computed_opacity(box->style, &opacity);
		if (css_computed_position(box->style) != CSS_POSITION_STATIC ||
				box_is_transformed(box) ||
				opacity < INTTOFIX(1) || box_has_mask(box))
			return box;
	}
	return NULL;
}
