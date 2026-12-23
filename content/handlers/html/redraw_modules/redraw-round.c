/*
 * redraw-round.c — Boxes with rounded corners (CSS Backgrounds 3, 4)
 *
 * What fills a box is plotted square, and the plotter takes its corners out
 * (round_start() in netsurf/plotters.h). A border is plotted here, as it has a
 * curve on both sides, and so are shadows: a blurred one is the shape seen
 * through a Gaussian filter (CSS Backgrounds 3, 6.1.1), whose deviation is half
 * the blur.
 */

#include <stdlib.h>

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

/* ── Shadows ───────────────────────────────────────────────────────────── */

/* Confidence, in deviations; beyond, 0.15 percent of a shadow is left out;
 * larger: more is worked out for nothing, smaller: its end is seen */
#define DEVIATIONS 3.0f

/** How much of a Gaussian filter is before a place, in deviations */
static float before(float at)
{
	enum { STEPS = 512 };
	static float table[STEPS + 1];
	int i;

	if (table[STEPS] == 0) {
		for (i = 0; i <= STEPS; i++)
			table[i] = 0.5f + 0.5f * erff((i * 2.0f / STEPS - 1) *
					DEVIATIONS / (float) M_SQRT2);
		table[0] = 0;
		table[STEPS] = 1;
	}
	if (at <= -DEVIATIONS)
		return 0;
	if (at >= DEVIATIONS)
		return 1;
	return table[(int) ((at / DEVIATIONS + 1) * STEPS / 2 + 0.5f)];
}

/* Confidence; how many rows stand for the curves at one end of a shape; larger:
 * corners take long, smaller: they have steps */
#define CURVE_ROWS 4
#define FILTER_ROWS (2 * CURVE_ROWS + 1)

/** What the filter shows at a row: some rows of the shape, and how much of each */
struct filter {
	float deviation;
	int n;
	float weight[FILTER_ROWS], left[FILTER_ROWS], right[FILTER_ROWS];
};

/** How far in the shape is at the height y, for one of its sides */
static float side_at(const struct round_rect *s, float y, bool left)
{
	const float *top = s->radius[left ? 0 : 1];
	const float *bottom = s->radius[left ? 3 : 2];
	const float *radius = top;
	float down = s->edge.y0 + top[1] - y;	/* above the curve's end */

	if (down <= 0) {
		radius = bottom;
		down = y - (s->edge.y1 - bottom[1]);
	}
	if (down <= 0 || radius[1] <= 0)
		return 0;
	down = fminf(down / radius[1], 1);
	return radius[0] * (1 - sqrtf(1 - down * down));
}

/** Add n rows that stand for what is between two heights of the shape */
static void add_rows(struct filter *f, const struct round_rect *s, float y,
		float from, float to, int n)
{
	int i;

	if (from >= to)
		return;
	for (i = 0; i < n; i++) {
		const float a = from + (to - from) * i / n;
		const float b = from + (to - from) * (i + 1) / n;
		const float weight = before((b - y) / f->deviation) -
				before((a - y) / f->deviation);

		if (weight <= 0)
			continue;
		f->weight[f->n] = weight;
		f->left[f->n] = s->edge.x0 + side_at(s, (a + b) / 2, true);
		f->right[f->n++] = s->edge.x1 -
				side_at(s, (a + b) / 2, false);
	}
}

static void set_filter(struct filter *f, const struct round_rect *s, float y)
{
	const float reach = DEVIATIONS * f->deviation;
	const float from = fmaxf(s->edge.y0, y - reach);
	const float to = fminf(s->edge.y1, y + reach);
	/* between the curves all rows are alike: one is enough */
	const float top = s->edge.y0 + fmaxf(s->radius[0][1], s->radius[1][1]);
	const float bottom = fmaxf(top, s->edge.y1 - fmaxf(s->radius[2][1],
			s->radius[3][1]));

	f->n = 0;
	add_rows(f, s, y, from, fminf(to, top), CURVE_ROWS);
	add_rows(f, s, y, fmaxf(from, top), fminf(to, bottom), 1);
	add_rows(f, s, y, fmaxf(from, bottom), to, CURVE_ROWS);
}

static float filtered(const struct filter *f, float x)
{
	float sum = 0;
	int i;

	for (i = 0; i < f->n; i++)
		sum += f->weight[i] * (before((x - f->left[i]) / f->deviation) -
				before((x - f->right[i]) / f->deviation));
	return sum;
}

/** Plot a row of colours, as one or as rectangles */
static bool plot_row(const struct redraw_context *ctx, const struct rect *clip,
		const colour *row, int x0, int x1, int y)
{
	int from = x0, x = x0;

	if (ctx->plot->pixels != NULL && ctx->plot->pixels(ctx, x0, y, row,
			x1 - x0) == NSERROR_OK)
		return true;
	while (x < x1) {
		const colour had = row[x - x0];

		if (++x < x1 && row[x - x0] == had)
			continue;
		if (!plot(ctx, clip, had, from, y, x, y + 1))
			return false;
		from = x;
	}
	return true;
}

/**
 * Plot one shadow
 *
 * \param box     What it is outside of, or in if it is an inner one
 * \param shadow  Its shape before it is blurred: of an inner one, its hole
 */
static bool plot_shadow(const struct round_rect *box,
		const struct round_rect *shadow, bool inset, float blur,
		colour c, const struct rect *clip,
		const struct redraw_context *ctx)
{
	const int reach = ceilf(blur / 2 * DEVIATIONS);
	const struct rect *s = &shadow->edge, *b = &box->edge;
	struct rect to = inset ? *b : (struct rect) { s->x0 - reach,
			s->y0 - reach, s->x1 + reach, s->y1 + reach };
	struct filter f = { .deviation = blur / 2 };
	/* the rows, and columns, of the box that no corner is in */
	struct rect full = *b;
	bool box_round = false, ok = true;
	/* Between these a row, or a pixel in it, is as the one before */
	int same_y0 = s->y0, same_y1 = s->y1, same_x0 = s->x0, same_x1 = s->x1;
	int i, x, y, width;
	uint16_t *part;		/* of the shadow, 0 to 256 */
	colour *row;

	to.x0 = max(to.x0, clip->x0);
	to.y0 = max(to.y0, clip->y0);
	to.x1 = min(to.x1, clip->x1);
	to.y1 = min(to.y1, clip->y1);
	width = to.x1 - to.x0;
	if (width <= 0 || to.y0 >= to.y1 || c == NS_TRANSPARENT)
		return true;
	for (i = 0; i < 4; i++) {
		const struct rect k = round_rect_corner(shadow, i);

		if (shadow->radius[i][0] > 0) {
			if (i == 0 || i == 3)
				same_x0 = max(same_x0, k.x1);
			else
				same_x1 = min(same_x1, k.x0);
			if (i < 2)
				same_y0 = max(same_y0, k.y1);
			else
				same_y1 = min(same_y1, k.y0);
		}
		if (box->radius[i][0] > 0) {
			const struct rect own = round_rect_corner(box, i);

			box_round = true;
			if (i == 0 || i == 3)
				full.x0 = max(full.x0, own.x1);
			else
				full.x1 = min(full.x1, own.x0);
			if (i < 2)
				full.y0 = max(full.y0, own.y1);
			else
				full.y1 = min(full.y1, own.y0);
		}
	}
	same_x0 += reach;
	same_y0 += reach;
	same_x1 -= reach;
	same_y1 -= reach;

	part = malloc(width * sizeof(*part));
	row = malloc(width * sizeof(*row));
	for (y = to.y0; part != NULL && row != NULL && ok && y < to.y1; y++) {
		if (y == to.y0 || y <= same_y0 || y >= same_y1) {
			if (reach > 0)
				set_filter(&f, shadow, y + 0.5f);
			for (x = to.x0; x < to.x1; x++) {
				int in;

				if (x > to.x0 && x > same_x0 && x < same_x1) {
					part[x - to.x0] = part[x - to.x0 - 1];
					continue;
				}
				in = reach > 0 ? (int) (filtered(&f, x + 0.5f) *
						256 + 0.5f) :
						round_rect_coverage(shadow, x,
							y);
				part[x - to.x0] = inset ? 256 - in : in;
			}
		}
		for (x = to.x0; x < to.x1; x++) {
			const bool within = x >= b->x0 && x < b->x1 &&
					y >= b->y0 && y < b->y1;
			int shown = part[x - to.x0];

			if (within && inset == false && ((y >= full.y0 &&
					y < full.y1) || (x >= full.x0 &&
					x < full.x1))) {
				/* nothing till the box ends, or its corner
				 * begins */
				const int end = y >= full.y0 && y < full.y1 ?
						b->x1 : full.x1;

				for (; x < to.x1 && x < end; x++)
					row[x - to.x0] = NS_TRANSPARENT;
				x--;
				continue;
			} else if (within && box_round && (y < full.y0 ||
					y >= full.y1) && (x < full.x0 ||
					x >= full.x1)) {
				const int in = round_rect_coverage(box, x, y);

				shown = shown * (inset ? in : 256 - in) / 256;
			}
			row[x - to.x0] = x > to.x0 && shown == 0 ?
					NS_TRANSPARENT : faded(c, shown);
		}
		ok = plot_row(ctx, clip, row, to.x0, to.x1, y);
	}
	free(part);
	free(row);
	return ok;
}

/* exported interface documented in redraw-round.h */
int html_shadow_reach(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx)
{
	lwc_string *shadows = NULL;
	css_box_shadow s;
	size_t pos = 0;
	float reach = 0;

	if (style == NULL || css_computed_box_shadow(style, &shadows) == false)
		return 0;
	while (css_box_shadow_next(style, unit_len_ctx, shadows, &pos, &s))
		if (s.inset == false)
			reach = fmaxf(reach, fmaxf(fabsf(s.x), fabsf(s.y)) +
					s.spread + s.blur / 2 * DEVIATIONS);
	return ceilf(reach);
}

/** The radius of a corner whose box grows (6.1.1): one that is nearly none
 * stays so */
static float spread_radius(float radius, float spread)
{
	const float less = spread > 0 && radius < spread ?
			radius / spread - 1 : 0;

	return radius + spread * (1 + less * less * less);
}

/* Safety limit; source: what design systems stack is below 10; larger: a page
 * with a thousand large ones stops the window for seconds, smaller: some of a
 * drawing made of them are missing */
#define MAX_SHADOWS 64

/** Plot those from pos on, from the last to the one there */
static bool plot_shadows(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, lwc_string *shadows,
		size_t pos, int n, const struct round_rect *shape, bool inside,
		const struct rect *clip, float scale,
		const struct redraw_context *ctx)
{
	struct round_rect to = *shape;
	css_box_shadow s;
	int i, x, y, spread;

	if (n == MAX_SHADOWS || css_box_shadow_next(style, unit_len_ctx,
			shadows, &pos, &s) == false)
		return true;
	if (plot_shadows(style, unit_len_ctx, shadows, pos, n + 1, shape, inside, clip,
			scale, ctx) == false)
		return false;
	if (s.inset != inside || nscss_color_is_transparent(s.color))
		return true;

	x = lroundf(s.x * scale);
	y = lroundf(s.y * scale);
	spread = lroundf(s.spread * scale) * (inside ? -1 : 1);
	to.edge.x0 += x - spread;
	to.edge.y0 += y - spread;
	to.edge.x1 += x + spread;
	to.edge.y1 += y + spread;
	if (to.edge.x0 >= to.edge.x1 || to.edge.y0 >= to.edge.y1) {
		if (inside == false)
			return true;
		/* no hole is left */
		to.edge.x1 = to.edge.x0;
		to.edge.y1 = to.edge.y0;
	}
	for (i = 0; i < 4; i++) {
		const bool any = shape->radius[i][0] > 0 &&
				to.edge.x1 > to.edge.x0;
		const float rx = spread_radius(shape->radius[i][0], spread);
		const float ry = spread_radius(shape->radius[i][1], spread);

		to.radius[i][0] = any && rx > 0 && ry > 0 ? rx : 0;
		to.radius[i][1] = any && rx > 0 && ry > 0 ? ry : 0;
	}
	return plot_shadow(shape, &to, inside, s.blur * scale,
			nscss_color_to_ns(s.color), clip, ctx);
}

/* exported interface documented in redraw-round.h */
bool html_redraw_shadows(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx,
		const struct round_rect *shape, bool inside,
		const struct rect *clip, float scale,
		const struct redraw_context *ctx)
{
	lwc_string *shadows = NULL;

	return css_computed_box_shadow(style, &shadows) == false ||
			plot_shadows(style, unit_len_ctx, shadows, 0, 0, shape,
				inside, clip, scale, ctx);
}
