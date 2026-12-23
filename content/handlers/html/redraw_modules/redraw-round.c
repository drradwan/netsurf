/*
 * redraw-round.c — Boxes with rounded corners (CSS Backgrounds 3, 4)
 *
 * What fills a box is plotted square, and the plotter takes its corners out
 * (round_start() in netsurf/plotters.h). A border is plotted here, as it has a
 * curve on both sides.
 */

#include "utils/config.h"
#include "utils/utils.h"
#include "html/redraw_modules/redraw-round.h"

/* exported interface documented in redraw-round.h */
bool html_round_box(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, const struct rect *edge,
		float scale, bool left, bool right, struct round_rect *shape)
{
	const float w = edge->x1 - edge->x0, h = edge->y1 - edge->y0;
	float f = 1;
	int i;

	if (style == NULL || w <= 0 || h <= 0 || css_computed_border_radius(
			style, unit_len_ctx, w / scale, h / scale,
			shape->radius) == false)
		return false;
	shape->edge = *edge;
	for (i = 0; i < 4; i++) {
		const bool kept = i == 0 || i == 3 ? left : right;

		shape->radius[i][0] *= kept ? scale : 0;
		shape->radius[i][1] *= kept ? scale : 0;
	}
	/* 4.5: all smaller, if two are more than the side between them */
	for (i = 0; i < 4; i++) {
		const int axis = i & 1;
		const float sum = shape->radius[i][axis] +
				shape->radius[(i + 1) & 3][axis];
		const float side = axis == 0 ? w : h;

		if (sum > side)
			f = fminf(f, side / sum);
	}
	for (i = 0; i < 4; i++) {
		shape->radius[i][0] *= f;
		shape->radius[i][1] *= f;
	}
	return left || right;
}

/* exported interface documented in redraw-round.h */
void html_round_inside(const struct round_rect *shape, const int width[4],
		struct round_rect *inside)
{
	int i;

	inside->edge.x0 = shape->edge.x0 + width[LEFT];
	inside->edge.y0 = shape->edge.y0 + width[TOP];
	inside->edge.x1 = max(shape->edge.x1 - width[RIGHT], inside->edge.x0);
	inside->edge.y1 = max(shape->edge.y1 - width[BOTTOM], inside->edge.y0);
	for (i = 0; i < 4; i++) {
		const int across = width[i == 0 || i == 3 ? LEFT : RIGHT];
		const int down = width[i < 2 ? TOP : BOTTOM];
		const float rx = shape->radius[i][0] - across;
		const float ry = shape->radius[i][1] - down;

		inside->radius[i][0] = rx > 0 && ry > 0 ? rx : 0;
		inside->radius[i][1] = rx > 0 && ry > 0 ? ry : 0;
	}
}

static bool plot(const struct redraw_context *ctx, const struct rect *clip,
		colour c, int x0, int y0, int x1, int y1)
{
	const plot_style_t style = {
		.fill_type = PLOT_OP_TYPE_SOLID,
		.fill_colour = c,
	};
	const struct rect r = { max(x0, clip->x0), max(y0, clip->y0),
			min(x1, clip->x1), min(y1, clip->y1) };

	return r.x0 >= r.x1 || r.y0 >= r.y1 || c == NS_TRANSPARENT ||
			ctx->plot->rectangle(ctx, &style, &r) == NSERROR_OK;
}

static colour faded(colour c, int part)
{
	const unsigned int opacity = c == NS_TRANSPARENT ? 0 :
			colour_opacity(c) * part / 256;

	return opacity == 0 ? NS_TRANSPARENT : (c & 0xffffff) | ((colour) (255 - opacity) << 24);
}

/** Whether a pixel is in one of the corners before this one too */
static bool in_earlier(const struct rect *corner, int i, int x, int y)
{
	while (i-- > 0)
		if (x >= corner[i].x0 && x < corner[i].x1 &&
				y >= corner[i].y0 && y < corner[i].y1)
			return true;
	return false;
}

/** The side of a border that a place is of: they meet on the lines between the
 * corners of both of its shapes */
static int side_of(const struct rect *e, const int width[4], float x, float y)
{
	const float from[4] = { [TOP] = y - e->y0, [RIGHT] = e->x1 - x,
			[BOTTOM] = e->y1 - y, [LEFT] = x - e->x0 };
	int side, best = TOP;

	for (side = 1; side < 4; side++)
		if (from[side] * width[best] < from[best] * width[side] ||
				(width[best] == 0 && width[side] > 0))
			best = side;
	return best;
}

/* exported interface documented in redraw-round.h */
bool html_redraw_round_border(const struct round_rect *shape,
		const struct box_border border[4], const int width[4],
		const struct rect *clip, const struct redraw_context *ctx)
{
	const struct rect *e = &shape->edge;
	struct round_rect inside;
	struct rect corner[4];
	colour c[4];
	int i, x, y;

	html_round_inside(shape, width, &inside);
	for (i = 0; i < 4; i++) {
		c[i] = nscss_color_is_transparent(border[i].c) ?
				NS_TRANSPARENT : nscss_color_to_ns(border[i].c);
		/* the curve, and all that is of both sides */
		corner[i] = round_rect_corner(shape, i);
		if (i == 0 || i == 3)
			corner[i].x1 = max(corner[i].x1, inside.edge.x0);
		else
			corner[i].x0 = min(corner[i].x0, inside.edge.x1);
		if (i < 2)
			corner[i].y1 = max(corner[i].y1, inside.edge.y0);
		else
			corner[i].y0 = min(corner[i].y0, inside.edge.y1);
	}

	/** \todo dashed, dotted, double and the like are as solid ones */
	if (!plot(ctx, clip, c[TOP], corner[0].x1, e->y0, corner[1].x0,
				inside.edge.y0) ||
			!plot(ctx, clip, c[BOTTOM], corner[3].x1, inside.edge.y1,
				corner[2].x0, e->y1) ||
			!plot(ctx, clip, c[LEFT], e->x0, corner[0].y1,
				inside.edge.x0, corner[3].y0) ||
			!plot(ctx, clip, c[RIGHT], inside.edge.x1, corner[1].y1,
				e->x1, corner[2].y0))
		return false;

	for (i = 0; i < 4; i++) {
		const int x1 = min(corner[i].x1, clip->x1);
		const int y1 = min(corner[i].y1, clip->y1);

		for (y = max(corner[i].y0, clip->y0); y < y1; y++) {
			int from = max(corner[i].x0, clip->x0);
			colour had = NS_TRANSPARENT;

			for (x = from; x <= x1; x++) {
				colour now = NS_TRANSPARENT;

				if (x < x1) {
					const int part = in_earlier(corner, i,
							x, y) ? 0 :
						round_rect_coverage(shape,
							x, y) -
						round_rect_coverage(&inside,
							x, y);

					if (part > 0)
						now = faded(c[side_of(e, width,
							x + 0.5f, y + 0.5f)],
							part);
				}
				if (x == x1 || now != had) {
					if (!plot(ctx, clip, had, from, y, x,
							y + 1))
						return false;
					from = x;
					had = now;
				}
			}
		}
	}
	return true;
}

/* exported interface documented in redraw-round.h */
void html_round_background(const struct round_rect *shape,
		const struct box_border border[4], const int width[4],
		struct round_rect *background)
{
	int less[4], side;

	for (side = 0; side < 4; side++)
		less[side] = width[side] >= 2 && (border[side].c >> 24) == 0xff;
	html_round_inside(shape, less, background);
}

/* exported interface documented in redraw-round.h */
bool html_round_start(const struct round_rect *shape, const struct rect *clip,
		const struct redraw_context *ctx)
{
	return shape != NULL && ctx->plot->round_start != NULL &&
			ctx->plot->round_start(ctx, shape, clip) ==
			NSERROR_OK;
}

/* exported interface documented in redraw-round.h */
void html_round_end(bool started, const struct redraw_context *ctx)
{
	if (started)
		ctx->plot->round_end(ctx);
}
