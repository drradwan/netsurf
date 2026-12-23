/*
 * redraw-gradient.c — Gradients as backgrounds (CSS Images 3, 3)
 *
 * libcss has them as text in one form, see css_is_gradient(). A gradient is
 * made into the colours at each pixel of its line; what is alike beside or below
 * each other is then plotted as one rectangle, which any plotter can do, so one
 * that goes straight down costs a rectangle for each step of its colour.
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "utils/config.h"
#include "utils/utils.h"
#include "css/utils.h"
#include "html/redraw_modules/redraw-gradient.h"

/* Safety limits: a hostile page's text is as long as it likes, and so is a
 * gradient; fails if smaller: stops beyond are left out, and the colours of a
 * line that is longer have less steps than it has pixels */
#define MAX_STOPS 64
#define MAX_STEPS 4096

struct stop {
	float at;		/**< from the start, in px; NAN if not said */
	float c[4];		/**< red, green, blue times alpha, and that */
	bool is_hint;
};

struct gradient {
	bool radial, repeating;
	float cx, cy;		/**< where the line starts, from the tile */
	float dx, dy;		/**< its direction; or what a pixel right and
				 * down is on a radial's line */
	float length;
	float first, last;	/**< the stops at its ends */
	unsigned int steps;
	colour *step;		/**< between them */
	colour before, after;
};

struct reader {
	const char *s, *end;
	const css_computed_style *style;
	const css_unit_ctx *unit_len_ctx;
	float scale;
	bool above;	/**< wanted: those above an address, else below it */
	bool past;	/**< the address was before this */
};

/* exported interface documented in redraw-gradient.h */
lwc_string *html_background_gradients(const css_computed_style *style)
{
	lwc_string *image = NULL;

	if (style == NULL || css_computed_background_image(style, &image) !=
			CSS_BACKGROUND_IMAGE_IMAGE ||
			css_is_gradient(image) == false)
		return NULL;
	return image;
}

/** The end of the item of a list that begins here, at its comma or the end */
static const char *item_end(const char *s, const char *end)
{
	int depth = 0;
	bool quoted = false;

	for (; s < end; s++) {
		if (*s == '"')
			quoted = !quoted;
		else if (quoted)
			continue;
		else if (*s == '(')
			depth++;
		else if (*s == ')')
			depth--;
		else if (*s == ',' && depth == 0)
			break;
	}
	return s;
}

/* exported interface documented in redraw-gradient.h */
char *html_address_among_gradients(const lwc_string *gradients)
{
	const char *s = lwc_string_data(gradients);
	const char *end = s + lwc_string_length(gradients);

	while (s < end) {
		const char *stop;

		stop = item_end(s, end);
		if (strncmp(s, "url(\"", 5) == 0 && stop - s > 7) {
			size_t len = stop - s - 7;
			char *url = malloc(len + 1);

			if (url != NULL) {
				memcpy(url, s + 5, len);
				url[len] = '\0';
			}
			return url;
		}
		s = stop < end ? stop + 2 : end;
	}
	return NULL;
}

/** Take a word if it is next, and the space behind it */
static bool take(struct reader *r, const char *word)
{
	size_t len = strlen(word);

	if ((size_t) (r->end - r->s) < len || memcmp(r->s, word, len) != 0)
		return false;
	r->s += len;
	while (r->s < r->end && *r->s == ' ')
		r->s++;
	return true;
}

/** Take a length in px, or a percentage of a size */
static bool take_length(struct reader *r, float size, float *px)
{
	static const struct {
		const char *name;
		css_unit unit;
	} units[] = { { "px", CSS_UNIT_PX }, { "%", CSS_UNIT_PCT },
			{ "rem", CSS_UNIT_REM }, { "em", CSS_UNIT_EM },
			{ "vw", CSS_UNIT_VW }, { "vh", CSS_UNIT_VH },
			{ "pt", CSS_UNIT_PT }, { "deg", CSS_UNIT_DEG } };
	char *behind;
	float n;
	size_t i;

	if (r->s == r->end || (*r->s != '-' && (*r->s < '0' || *r->s > '9')))
		return false;
	n = strtof(r->s, &behind);
	r->s = behind;
	for (i = 0; i < NOF_ELEMENTS(units); i++)
		if (take(r, units[i].name))
			break;
	if (i == NOF_ELEMENTS(units))
		return false;
	if (units[i].unit == CSS_UNIT_PCT)
		*px = n * size / 100;
	else if (units[i].unit == CSS_UNIT_DEG)
		*px = n;
	else
		*px = FIXTOFLT(css_unit_len2device_px(r->style,
				r->unit_len_ctx, FLTTOFIX(n), units[i].unit)) *
				r->scale;
	return true;
}

/** Where a linear one's line is */
static void take_direction(struct reader *r, struct gradient *g, float w,
		float h)
{
	float x = 0, y = 1, angle, norm;	/* down */

	if (take(r, "to")) {
		int across = 0, down = 0;

		for (;;) {
			if (take(r, "top"))
				down = -1;
			else if (take(r, "bottom"))
				down = 1;
			else if (take(r, "left"))
				across = -1;
			else if (take(r, "right"))
				across = 1;
			else
				break;
		}
		/* to a corner, so that the others have one colour */
		x = across != 0 && down != 0 ? across * h : across;
		y = across != 0 && down != 0 ? down * w : down;
		take(r, ",");
	} else if (take_length(r, 0, &angle)) {
		angle = angle * (float) M_PI / 180;
		x = sinf(angle);
		y = -cosf(angle);
		take(r, ",");
	}
	norm = sqrtf(x * x + y * y);
	if (norm > 0) {
		x /= norm;
		y /= norm;
	}
	/* that of a side is one, not nearly */
	if (fabsf(x) < 1e-5f)
		x = 0;
	if (fabsf(y) < 1e-5f)
		y = 0;
	g->length = fabsf(w * x) + fabsf(h * y);
	g->dx = x;
	g->dy = y;
	g->cx = w / 2 - x * g->length / 2;
	g->cy = h / 2 - y * g->length / 2;
}

/** The place of a radial one: across first, unless a word says otherwise */
static void take_places(struct reader *r, struct gradient *g, float w, float h)
{
	unsigned int i;

	for (i = 0; i < 2; i++) {
		if (take(r, "top"))
			g->cy = 0;
		else if (take(r, "bottom"))
			g->cy = h;
		else if (take(r, "left"))
			g->cx = 0;
		else if (take(r, "right"))
			g->cx = w;
		else if (take(r, "center") == false && take_length(r,
				i == 0 ? w : h, i == 0 ? &g->cx : &g->cy) ==
				false)
			break;
	}
}

/** Where a radial one is, and how large (CSS Images 3, 3.2) */
static void take_shape(struct reader *r, struct gradient *g, float w, float h)
{
	enum { CLOSEST_SIDE, FARTHEST_SIDE, CLOSEST_CORNER, FARTHEST_CORNER }
			extent = FARTHEST_CORNER;
	bool circle = false, ellipse = false, any = false;
	float size[2], rx, ry, left, right, top, bottom;
	unsigned int sizes = 0;

	for (;; any = true) {
		if (take(r, "circle"))
			circle = true;
		else if (take(r, "ellipse"))
			ellipse = true;
		else if (take(r, "closest-side"))
			extent = CLOSEST_SIDE;
		else if (take(r, "farthest-side"))
			extent = FARTHEST_SIDE;
		else if (take(r, "closest-corner"))
			extent = CLOSEST_CORNER;
		else if (take(r, "farthest-corner"))
			extent = FARTHEST_CORNER;
		else if (sizes < 2 && take_length(r, sizes == 0 ? w : h,
				&size[sizes]))
			sizes++;
		else
			break;
	}
	g->cx = w / 2;
	g->cy = h / 2;
	if (take(r, "at")) {
		any = true;
		take_places(r, g, w, h);
	}
	if (any)
		take(r, ",");

	left = fabsf(g->cx);
	right = fabsf(w - g->cx);
	top = fabsf(g->cy);
	bottom = fabsf(h - g->cy);
	if (extent == CLOSEST_SIDE || extent == CLOSEST_CORNER) {
		rx = fminf(left, right);
		ry = fminf(top, bottom);
	} else {
		rx = fmaxf(left, right);
		ry = fmaxf(top, bottom);
	}
	if (sizes > 0) {
		rx = size[0];
		ry = sizes == 2 ? size[1] : size[0];
	} else if (circle && ellipse == false) {
		if (extent == CLOSEST_SIDE)
			rx = fminf(rx, ry);
		else if (extent == FARTHEST_SIDE)
			rx = fmaxf(rx, ry);
		else
			rx = sqrtf(rx * rx + ry * ry);
		ry = rx;
	} else if (extent == CLOSEST_CORNER || extent == FARTHEST_CORNER) {
		rx *= (float) M_SQRT2;
		ry *= (float) M_SQRT2;
	}
	/* one without a size is all of its last colour */
	rx = fmaxf(rx, 1e-3f);
	ry = fmaxf(ry, 1e-3f);
	g->length = rx;
	g->dx = 1;
	g->dy = rx / ry;
}

static void set_colour(struct stop *stop, css_color c)
{
	float alpha = (c >> 24) / 255.0f;

	stop->c[0] = ((c >> 16) & 0xff) * alpha;
	stop->c[1] = ((c >> 8) & 0xff) * alpha;
	stop->c[2] = (c & 0xff) * alpha;
	stop->c[3] = alpha;
}

static bool take_colour(struct reader *r, struct stop *stop)
{
	float n[4] = { 0, 0, 0, 1 };
	unsigned int i;

	if (take(r, "currentcolor")) {
		css_color c = 0;

		css_computed_color(r->style, &c);
		set_colour(stop, c);
		return true;
	}
	if (take(r, "rgba(") == false && take(r, "rgb(") == false)
		return false;
	for (i = 0; i < 4; i++) {
		char *behind;

		n[i] = strtof(r->s, &behind);
		r->s = behind;
		if (take(r, ",") == false)
			break;
	}
	take(r, ")");
	for (i = 0; i < 3; i++)
		stop->c[i] = n[i] * n[3];
	stop->c[3] = n[3];
	return true;
}

/** Read the stops and give each a place (CSS Images 3, 3.4.3) */
static unsigned int take_stops(struct reader *r, float length,
		struct stop *stop)
{
	unsigned int n = 0, i, k;
	float most;

	while (r->s < r->end && *r->s != ')' && n + 1 < MAX_STOPS) {
		stop[n].is_hint = take_colour(r, &stop[n]) == false;
		stop[n].at = NAN;
		if (take_length(r, length, &stop[n].at) == false &&
				stop[n].is_hint)
			return 0;
		n++;
		if (stop[n - 1].is_hint == false) {
			stop[n] = stop[n - 1];
			if (take_length(r, length, &stop[n].at))
				n++;
		}
		if (take(r, ",") == false)
			break;
	}
	if (n == 0 || stop[0].is_hint || stop[n - 1].is_hint)
		return 0;
	if (n == 1) {
		stop[1] = stop[0];
		n = 2;
	}
	if (isnan(stop[0].at))
		stop[0].at = 0;
	if (isnan(stop[n - 1].at))
		stop[n - 1].at = length;
	most = stop[0].at;
	for (i = 1; i < n; i++) {
		if (isnan(stop[i].at))
			continue;
		if (stop[i].at < most)
			stop[i].at = most;
		most = stop[i].at;
	}
	for (i = 1; i < n; i = k) {
		for (k = i; isnan(stop[k].at); k++)
			;
		for (; i < k; i++)
			stop[i].at = stop[i - 1].at + (stop[k].at -
					stop[i - 1].at) / (k - i + 1);
		k++;
	}
	/** \todo a hint bends the colours, here they go straight to it */
	for (i = 1; i + 1 < n; i++)
		if (stop[i].is_hint)
			for (k = 0; k < 4; k++)
				stop[i].c[k] = (stop[i - 1].c[k] +
						stop[i + 1].c[k]) / 2;
	return n;
}

static colour to_colour(const float c[4])
{
	unsigned int alpha = lroundf(c[3] * 255);
	css_color result = (css_color) alpha << 24;
	unsigned int i;

	if (alpha == 0)
		return NS_TRANSPARENT;
	for (i = 0; i < 3; i++) {
		long v = lroundf(c[i] / c[3]);

		result |= (css_color) (v < 0 ? 0 : v > 255 ? 255 : v) <<
				(16 - 8 * i);
	}
	return nscss_color_to_ns(result);
}

/** Make the colours between the first stop and the last */
static bool make_steps(struct gradient *g, const struct stop *stop,
		unsigned int n)
{
	float range, width;
	unsigned int i, k = 0;

	g->first = stop[0].at;
	g->last = stop[n - 1].at;
	g->before = to_colour(stop[0].c);
	g->after = to_colour(stop[n - 1].c);
	range = g->last - g->first;
	g->steps = range < 1 ? 1 : range > MAX_STEPS ? MAX_STEPS :
			(unsigned int) ceilf(range);
	g->step = malloc(g->steps * sizeof(*g->step));
	if (g->step == NULL)
		return false;
	width = range / g->steps;
	for (i = 0; i < g->steps; i++) {
		float at = g->first + (i + 0.5f) * width, part, c[4];
		unsigned int j;

		while (k + 2 < n && at >= stop[k + 1].at)
			k++;
		part = stop[k + 1].at > stop[k].at ? (at - stop[k].at) /
				(stop[k + 1].at - stop[k].at) : 1;
		for (j = 0; j < 4; j++)
			c[j] = stop[k].c[j] + part *
					(stop[k + 1].c[j] - stop[k].c[j]);
		g->step[i] = to_colour(c);
	}
	return true;
}

/** The colour at a pixel of the tile */
static colour colour_at(const struct gradient *g, int px, int py)
{
	float x = (px + 0.5f - g->cx) * g->dx, y = (py + 0.5f - g->cy) * g->dy;
	float at = g->radial ? sqrtf(x * x + y * y) : x + y;
	float range = g->last - g->first;
	int i;

	at -= g->first;
	if (g->repeating && range > 0) {
		at = fmodf(at, range);
		if (at < 0)
			at += range;
	} else if (at < 0) {
		return g->before;
	} else if (at >= range) {
		return g->after;
	}
	i = at * g->steps / range;
	return g->step[i < 0 ? 0 : (unsigned int) i >= g->steps ?
			g->steps - 1 : (unsigned int) i];
}

/** The colours of n pixels of a row of tiles w wide, from one of its pixels on */
static void colours_of_row(const struct gradient *g, int px, int py, int w,
		colour *row, int n)
{
	const float range = g->last - g->first;
	const float by_range = range > 0 ? g->steps / range : 0;
	const bool wraps = g->repeating && range > 0;
	const float down = (py + 0.5f - g->cy) * g->dy;
	int i;

	for (i = 0; i < n; ) {
		float across = (px + 0.5f - g->cx) * g->dx;
		float at = across + down - g->first;
		int left = min(n - i, w - px);

		px = 0;
		if (wraps && g->radial == false)
			at -= floorf(at / range) * range;
		for (; left-- > 0; i++, across += g->dx, at += g->dx) {
			int step;

			if (g->radial) {
				at = sqrtf(across * across + down * down) -
						g->first;
				if (wraps)
					at -= floorf(at / range) * range;
			} else if (wraps) {
				if (at >= range)
					at -= range;
				else if (at < 0)
					at += range;
				/* steps as long as all of it */
				if (at >= range || at < 0)
					at -= floorf(at / range) * range;
			}
			if (at < 0) {
				row[i] = g->before;
			} else if (at >= range) {
				row[i] = g->after;
			} else {
				step = at * by_range;
				row[i] = g->step[(unsigned int) step >=
						g->steps ? g->steps - 1 :
						(unsigned int) step];
			}
		}
	}
}

static bool plot(const struct redraw_context *ctx, colour c, int x0, int y0,
		int x1, int y1)
{
	const plot_style_t style = {
		.fill_type = PLOT_OP_TYPE_SOLID,
		.fill_colour = c,
	};
	const struct rect r = { x0, y0, x1, y1 };

	return c == NS_TRANSPARENT ||
			ctx->plot->rectangle(ctx, &style, &r) == NSERROR_OK;
}

static int in_tile(int at, int size)
{
	at %= size;
	return at < 0 ? at + size : at;
}

/** Plot one in tiles of w by h from (x, y) on, all over r */
static bool plot_gradient(const struct gradient *g, int x, int y, int w, int h,
		const struct rect *r, const struct redraw_context *ctx)
{
	const bool rows = g->radial == false && g->dx == 0;
	const bool columns = g->radial == false && g->dy == 0;
	int px, py, from;
	colour *row;
	bool ok = true;

	if (rows || columns) {
		const int start = rows ? r->y0 : r->x0;
		const int stop = rows ? r->y1 : r->x1;
		colour had = 0;

		for (px = from = start; px <= stop; px++) {
			colour c = px == stop ? 0 : rows ?
					colour_at(g, 0, in_tile(px - y, h)) :
					colour_at(g, in_tile(px - x, w), 0);

			if (px > start && (px == stop || c != had)) {
				if (plot(ctx, had, rows ? r->x0 : from,
						rows ? from : r->y0,
						rows ? r->x1 : px,
						rows ? px : r->y1) == false)
					return false;
				from = px;
			}
			had = c;
		}
		return true;
	}
	row = malloc((r->x1 - r->x0) * sizeof(*row));
	if (row == NULL)
		return true;
	for (py = r->y0; ok && py < r->y1; py++) {
		colours_of_row(g, in_tile(r->x0 - x, w), in_tile(py - y, h), w,
				row, r->x1 - r->x0);
		if (ctx->plot->pixels != NULL && ctx->plot->pixels(ctx, r->x0,
				py, row, r->x1 - r->x0) == NSERROR_OK)
			continue;
		for (px = from = r->x0; ok && px < r->x1; ) {
			const colour had = row[px - r->x0];

			if (++px < r->x1 && row[px - r->x0] == had)
				continue;
			ok = plot(ctx, had, from, py, px, py + 1);
			from = px;
		}
	}
	free(row);
	return ok;
}

/** One side of a background-size, or all of the area */
static int tile_side(const struct reader *r, css_fixed size, css_unit unit,
		int area)
{
	float px;

	if (size < 0)
		return area;
	px = unit == CSS_UNIT_PCT ? area * FIXTOFLT(size) / 100 :
			FIXTOFLT(css_unit_len2device_px(r->style,
			r->unit_len_ctx, size, unit)) * r->scale;
	return lroundf(px);
}

static int tile_place(const struct reader *r, css_fixed place, css_unit unit,
		int room)
{
	return lroundf(unit == CSS_UNIT_PCT ? room * FIXTOFLT(place) / 100 :
			FIXTOFLT(css_unit_len2device_px(r->style,
			r->unit_len_ctx, place, unit)) * r->scale);
}

/** Plot the wanted ones of a list from its last to its first */
static bool plot_list(struct reader r, int x, int y, int w, int h,
		const struct rect *clip, const struct redraw_context *ctx)
{
	const char *end = item_end(r.s, r.end);
	const bool is_address = strncmp(r.s, "url(\"", 5) == 0;
	struct gradient g = { .step = NULL };
	struct stop stop[MAX_STOPS + 1];
	unsigned int n;
	bool ok = true;

	if (is_address && r.above)
		return true;
	if (end < r.end) {
		struct reader rest = r;

		rest.s = end + 2;
		rest.past = r.past || is_address;
		if (plot_list(rest, x, y, w, h, clip, ctx) == false)
			return false;
	}
	if (is_address || (r.above == false && r.past == false))
		return true;
	r.end = end;
	g.repeating = take(&r, "repeating-");
	if (take(&r, "linear-gradient("))
		take_direction(&r, &g, w, h);
	else if ((g.radial = take(&r, "radial-gradient(")))
		take_shape(&r, &g, w, h);
	else
		return true;	/* an address, which is an object's */
	n = take_stops(&r, g.length, stop);
	if (n > 0 && make_steps(&g, stop, n))
		ok = plot_gradient(&g, x, y, w, h, clip, ctx);
	free(g.step);
	return ok;
}

/* exported interface documented in redraw-gradient.h */
bool html_redraw_gradients(const lwc_string *gradients,
		const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, const struct rect *area,
		const struct rect *clip, float scale, bool above,
		const struct redraw_context *ctx)
{
	struct reader r = { lwc_string_data(gradients),
			lwc_string_data(gradients) +
			lwc_string_length(gradients), style, unit_len_ctx,
			scale, above, false };
	css_fixed a = 0, b = 0;
	css_unit au = CSS_UNIT_PX, bu = CSS_UNIT_PX;
	uint8_t repeat = css_computed_background_repeat(style);
	int x, y, w = area->x1 - area->x0, h = area->y1 - area->y0;
	const int aw = w, ah = h;
	struct rect to = *clip;

	if (css_computed_background_size(style, &a, &au, &b, &bu) ==
			CSS_BACKGROUND_SIZE_SET) {
		w = tile_side(&r, a, au, aw);
		h = tile_side(&r, b, bu, ah);
	}
	if (w <= 0 || h <= 0)
		return true;
	a = b = 0;
	css_computed_background_position(style, &a, &au, &b, &bu);
	x = area->x0 + tile_place(&r, a, au, aw - w);
	y = area->y0 + tile_place(&r, b, bu, ah - h);

	if (repeat != CSS_BACKGROUND_REPEAT_REPEAT &&
			repeat != CSS_BACKGROUND_REPEAT_REPEAT_X) {
		to.x0 = max(to.x0, x);
		to.x1 = min(to.x1, x + w);
	}
	if (repeat != CSS_BACKGROUND_REPEAT_REPEAT &&
			repeat != CSS_BACKGROUND_REPEAT_REPEAT_Y) {
		to.y0 = max(to.y0, y);
		to.y1 = min(to.y1, y + h);
	}
	if (to.x0 >= to.x1 || to.y0 >= to.y1)
		return true;
	return plot_list(r, x, y, w, h, &to, ctx);
}
