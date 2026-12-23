/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

/**
 * \file
 * CSS Transforms: what they do to a box, see transform.h
 */

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/mouse.h"
#include "html/box_inspect.h"
#include "html/transform.h"

#define PI 3.14159265358979323846

/** As matrix3d() names them, column by column: m[column][row] */
struct matrix {
	double m[4][4];
};

static const struct matrix identity = { {
	{ 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } } };

/** to = to * by: what is transformed goes through by first */
static void multiply(struct matrix *to, const struct matrix *by)
{
	struct matrix r;
	int column, row, i;

	for (column = 0; column < 4; column++) {
		for (row = 0; row < 4; row++) {
			r.m[column][row] = 0;
			for (i = 0; i < 4; i++)
				r.m[column][row] += to->m[i][row] *
						by->m[column][i];
			/* Safety limit; source: a float, far beyond any page,
			 * whose square a double still holds; fails if larger:
			 * infinite minus infinite is no number, if smaller:
			 * a matrix is not what the page asked for */
			r.m[column][row] = fmax(-FLT_MAX, fmin(FLT_MAX,
					r.m[column][row]));
		}
	}
	*to = r;
}

static void translate(struct matrix *m, double x, double y, double z)
{
	struct matrix by = identity;

	by.m[3][0] = x;
	by.m[3][1] = y;
	by.m[3][2] = z;
	multiply(m, &by);
}

static void scale(struct matrix *m, double x, double y, double z)
{
	struct matrix by = identity;

	by.m[0][0] = x;
	by.m[1][1] = y;
	by.m[2][2] = z;
	multiply(m, &by);
}

/** Turn about an axis (CSS Transforms 2, 13.1) */
static void rotate(struct matrix *m, double x, double y, double z,
		double degrees)
{
	struct matrix by = identity;
	double length = sqrt(x * x + y * y + z * z);
	double half = degrees * PI / 360, sc = sin(half) * cos(half);
	double sq = sin(half) * sin(half);

	if (length == 0)
		return;
	x /= length;
	y /= length;
	z /= length;
	by.m[0][0] = 1 - 2 * (y * y + z * z) * sq;
	by.m[0][1] = 2 * (x * y * sq + z * sc);
	by.m[0][2] = 2 * (x * z * sq - y * sc);
	by.m[1][0] = 2 * (x * y * sq - z * sc);
	by.m[1][1] = 1 - 2 * (x * x + z * z) * sq;
	by.m[1][2] = 2 * (y * z * sq + x * sc);
	by.m[2][0] = 2 * (x * z * sq + y * sc);
	by.m[2][1] = 2 * (y * z * sq - x * sc);
	by.m[2][2] = 1 - 2 * (x * x + y * y) * sq;
	multiply(m, &by);
}

static void skew(struct matrix *m, double x, double y)
{
	struct matrix by = identity;

	by.m[1][0] = tan(x * PI / 180);
	by.m[0][1] = tan(y * PI / 180);
	multiply(m, &by);
}

/** The size of the border box, which percentages are of */
static void border_box_size(const struct box *box, int *width, int *height)
{
	*width = *height = 0;
	if (box == NULL)
		return;
	*width = box->border[LEFT].width + box->padding[LEFT] + box->width +
			box->padding[RIGHT] + box->border[RIGHT].width;
	*height = box->border[TOP].width + box->padding[TOP] + box->height +
			box->padding[BOTTOM] + box->border[BOTTOM].width;
}

/** Whether percentages of an argument are of the height */
static bool is_vertical(const css_transform_entry *f, unsigned int i)
{
	return f->type == CSS_TRANSFORM_TRANSLATE_Y ||
			((f->type == CSS_TRANSFORM_TRANSLATE ||
			f->type == CSS_TRANSFORM_TRANSLATE_3D) && i == 1);
}

static void apply(struct matrix *m, const css_transform_entry *f,
		const double *v)
{
	struct matrix by = identity;
	unsigned int i;

	switch (f->type) {
	case CSS_TRANSFORM_MATRIX:
		by.m[0][0] = v[0];
		by.m[0][1] = v[1];
		by.m[1][0] = v[2];
		by.m[1][1] = v[3];
		by.m[3][0] = v[4];
		by.m[3][1] = v[5];
		multiply(m, &by);
		break;
	case CSS_TRANSFORM_MATRIX3D:
		for (i = 0; i < 16; i++)
			by.m[i / 4][i % 4] = v[i];
		multiply(m, &by);
		break;
	case CSS_TRANSFORM_TRANSLATE:
		translate(m, v[0], f->n > 1 ? v[1] : 0, 0);
		break;
	case CSS_TRANSFORM_TRANSLATE_X:
		translate(m, v[0], 0, 0);
		break;
	case CSS_TRANSFORM_TRANSLATE_Y:
		translate(m, 0, v[0], 0);
		break;
	case CSS_TRANSFORM_TRANSLATE_Z:
		translate(m, 0, 0, v[0]);
		break;
	case CSS_TRANSFORM_TRANSLATE_3D:
		translate(m, v[0], v[1], v[2]);
		break;
	case CSS_TRANSFORM_SCALE:
		scale(m, v[0], f->n > 1 ? v[1] : v[0], 1);
		break;
	case CSS_TRANSFORM_SCALE_X:
		scale(m, v[0], 1, 1);
		break;
	case CSS_TRANSFORM_SCALE_Y:
		scale(m, 1, v[0], 1);
		break;
	case CSS_TRANSFORM_SCALE_Z:
		scale(m, 1, 1, v[0]);
		break;
	case CSS_TRANSFORM_SCALE_3D:
		scale(m, v[0], v[1], v[2]);
		break;
	case CSS_TRANSFORM_ROTATE:
	case CSS_TRANSFORM_ROTATE_Z:
		rotate(m, 0, 0, 1, v[0]);
		break;
	case CSS_TRANSFORM_ROTATE_X:
		rotate(m, 1, 0, 0, v[0]);
		break;
	case CSS_TRANSFORM_ROTATE_Y:
		rotate(m, 0, 1, 0, v[0]);
		break;
	case CSS_TRANSFORM_ROTATE_3D:
		rotate(m, v[0], v[1], v[2], v[3]);
		break;
	case CSS_TRANSFORM_SKEW:
		skew(m, v[0], f->n > 1 ? v[1] : 0);
		break;
	case CSS_TRANSFORM_SKEW_X:
		skew(m, v[0], 0);
		break;
	case CSS_TRANSFORM_SKEW_Y:
		skew(m, 0, v[0]);
		break;
	case CSS_TRANSFORM_PERSPECTIVE:
		/* Less than a pixel is one (Transforms 2, 13.1) */
		if (v[0] >= 0)
			by.m[2][3] = -1 / (v[0] < 1 ? 1 : v[0]);
		multiply(m, &by);
		break;
	case CSS_TRANSFORM_FUNCTIONS:
		break;
	}
}

/** The functions of a style as one matrix, without the origin */
static bool style_matrix(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box,
		struct matrix *m)
{
	lwc_string *functions = NULL;
	css_transform_entry f;
	int width, height;
	size_t pos = 0;
	unsigned int i;

	*m = identity;
	if (css_computed_transform(style, &functions) != CSS_TRANSFORM_SET)
		return false;
	border_box_size(box, &width, &height);
	while (css_transform_next(functions, &pos, &f)) {
		double v[16];

		for (i = 0; i < f.n; i++) {
			css_fixed n = 0;

			if (css_transform_value(style, unit_len_ctx,
					is_vertical(&f, i) ? height : width,
					&f, i, &n) != CSS_OK)
				n = INTTOFIX(-1);	/* perspective(none) */
			v[i] = (double) n / (1 << CSS_RADIX_POINT);
		}
		apply(m, &f, v);
	}
	return true;
}

/** Where the origin is in the border box */
static void style_origin(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box,
		double at[3])
{
	lwc_string *origin = NULL;
	css_grid_size size[3];
	int width, height, i;

	border_box_size(box, &width, &height);
	at[0] = width / 2.0;
	at[1] = height / 2.0;
	at[2] = 0;
	if (css_computed_transform_origin(style, &origin) !=
			CSS_TRANSFORM_ORIGIN_SET)
		return;
	css_transform_origin(origin, size);
	for (i = 0; i < 3; i++) {
		css_fixed n;

		if (css_grid_size_px(style, unit_len_ctx,
				i == 0 ? width : height, &size[i], &n) ==
				CSS_OK)
			at[i] = (double) n / (1 << CSS_RADIX_POINT);
	}
}

/** To a whole pixel, within what layout can add up */
static int to_pixels(double n)
{
	/* safety limit: as far as a css_fixed length reaches; fails if larger:
	 * coordinates overflow, if smaller: a box is not where it should be */
	const double most = 1 << (31 - CSS_RADIX_POINT);

	if (!(n > -most))	/* or not a number */
		return -most;
	return n < most ? floor(n + 0.5) : most;
}

/* exported function documented in html/transform.h */
void box_transform_shift(const css_unit_ctx *unit_len_ctx,
		const struct box *box, int *x, int *y)
{
	struct matrix m;
	double o[3], from[2], w;
	int width, height, i;

	*x = *y = 0;
	if (box->parent == NULL)
		return;		/* layout leaves the root where it is */
	if (style_matrix(unit_len_ctx, box->style, box, &m) == false)
		return;
	style_origin(unit_len_ctx, box->style, box, o);
	border_box_size(box, &width, &height);
	from[0] = width / 2.0 - o[0];
	from[1] = height / 2.0 - o[1];
	w = m.m[0][3] * from[0] + m.m[1][3] * from[1] - m.m[2][3] * o[2] +
			m.m[3][3];
	if (w <= 0)
		return;		/* behind who looks at it */
	for (i = 0; i < 2; i++) {
		double to = (m.m[0][i] * from[0] + m.m[1][i] * from[1] -
				m.m[2][i] * o[2] + m.m[3][i]) / w;

		*(i == 0 ? x : y) = to_pixels(to - from[i]);
	}
}

/* exported function documented in html/transform.h */
bool box_transform_is_flat(const css_unit_ctx *unit_len_ctx,
		const struct box *box)
{
	struct matrix m;

	/* confidence: sines and cosines of css_fixed angles are this exact;
	 * fails if larger: small boxes are gone, if smaller: a box seen from
	 * its side is painted */
	return style_matrix(unit_len_ctx, box->style, box, &m) &&
			fabs(m.m[0][0] * m.m[1][1] - m.m[0][1] * m.m[1][0]) <
			1e-9;
}

struct text {
	char s[512];
	size_t len;
};

/** Add a number, with at most six digits, as script expects it */
static void add_number(struct text *t, const char *before, double n)
{
	if (fabs(n) < 1e-6)
		n = 0;		/* not -0, nor what is left of cos(90deg) */
	if (t->len < sizeof(t->s))
		t->len += snprintf(t->s + t->len, sizeof(t->s) - t->len,
				"%s%.6g", before, n);
}

/* exported function documented in html/transform.h */
char *box_transform_text(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box)
{
	static const int flat[6][2] = { { 0, 0 }, { 0, 1 }, { 1, 0 },
			{ 1, 1 }, { 3, 0 }, { 3, 1 } };
	struct text t = { "", 0 };
	struct matrix m;
	bool is_flat = true;
	int column, row, i;

	if (style_matrix(unit_len_ctx, style, box, &m) == false)
		return strdup("none");
	for (column = 0; column < 4; column++) {
		/* The device's pixels are not those of CSS */
		if (unit_len_ctx->device_dpi != 0) {
			double px = 96.0 / FIXTOFLT(unit_len_ctx->device_dpi);

			if (column < 3)
				m.m[column][3] /= px;
			else
				for (row = 0; row < 3; row++)
					m.m[column][row] *= px;
		}
		for (row = 0; row < 4; row++) {
			if ((column == 2 || row >= 2) &&
					fabs(m.m[column][row] -
					(column == row)) > 1e-6)
				is_flat = false;
		}
	}
	if (is_flat) {
		for (i = 0; i < 6; i++)
			add_number(&t, i == 0 ? "matrix(" : ", ",
					m.m[flat[i][0]][flat[i][1]]);
	} else {
		for (i = 0; i < 16; i++)
			add_number(&t, i == 0 ? "matrix3d(" : ", ",
					m.m[i / 4][i % 4]);
	}
	if (t.len + 2 > sizeof(t.s))
		return NULL;
	strcpy(t.s + t.len, ")");
	return strdup(t.s);
}

/* exported function documented in html/transform.h */
char *box_transform_origin_text(const css_unit_ctx *unit_len_ctx,
		const css_computed_style *style, const struct box *box)
{
	struct text t = { "", 0 };
	double at[3];
	int i;

	style_origin(unit_len_ctx, style, box, at);
	for (i = 0; i < (at[2] != 0 ? 3 : 2); i++) {
		if (unit_len_ctx->device_dpi != 0)
			at[i] *= 96.0 / FIXTOFLT(unit_len_ctx->device_dpi);
		add_number(&t, i == 0 ? "" : "px ", at[i]);
	}
	if (t.len + 3 > sizeof(t.s))
		return NULL;
	strcpy(t.s + t.len, "px");
	return strdup(t.s);
}

/* exported function documented in html/transform.h */
bool box_transform_rest(const css_unit_ctx *unit_len_ctx,
		const struct box *box, double x, double y, double scale,
		struct box_transform *t)
{
	struct matrix m;
	double o[3], c[2], at[2];
	int width, height, sx, sy, row, column;
	bool any = false;

	if (box_is_transformed(box) == false || style_matrix(unit_len_ctx,
			box->style, box, &m) == false)
		return false;
	style_origin(unit_len_ctx, box->style, box, o);
	border_box_size(box, &width, &height);
	box_transform_shift(unit_len_ctx, box, &sx, &sy);

	/* From the origin to the origin, of what is flat */
	for (row = 0; row < 3; row++) {
		static const int of[3] = { 0, 1, 3 };

		t->m[0][row] = m.m[0][of[row]];
		t->m[1][row] = m.m[1][of[row]];
		t->m[2][row] = m.m[3][of[row]] - m.m[2][of[row]] * o[2];
	}
	/* confidence: sines and cosines of css_fixed angles are this exact;
	 * fails if larger: a box is a pixel off in a thousand, if smaller: one
	 * that is only moved is painted twice, for nothing */
	for (row = 0; row < 3; row++)
		for (column = 0; column < 2; column++)
			any |= fabs(t->m[column][row] - (column == row) *
					t->m[2][2]) > 1e-4;
	if (box->parent == NULL)
		any |= fabs(t->m[2][0]) >= 0.5 || fabs(t->m[2][1]) >= 0.5;
	if (any == false)
		return false;	/* of no whole pixels, at most: that is lost */

	/* about the middle, which layout has moved by sx, sy */
	c[0] = width / 2.0;
	c[1] = height / 2.0;
	at[0] = x - box->border[LEFT].width * scale + c[0] * scale;
	at[1] = y - box->border[TOP].width * scale + c[1] * scale;
	for (row = 0; row < 3; row++) {
		/* first the page's to the box's own, from the origin */
		t->m[2][row] += t->m[0][row] * (c[0] - o[0] - at[0] / scale) +
				t->m[1][row] * (c[1] - o[1] - at[1] / scale);
		t->m[0][row] /= scale;
		t->m[1][row] /= scale;
	}
	for (column = 0; column < 3; column++) {
		/* and then back */
		t->m[column][0] = t->m[column][0] * scale + t->m[column][2] *
				(at[0] - (c[0] - o[0] + sx) * scale);
		t->m[column][1] = t->m[column][1] * scale + t->m[column][2] *
				(at[1] - (c[1] - o[1] + sy) * scale);
	}
	return true;
}

/* exported function documented in html/transform.h */
bool box_transform_point(const struct box_transform *t, double x, double y,
		double *to_x, double *to_y)
{
	double w = t->m[0][2] * x + t->m[1][2] * y + t->m[2][2];

	/* confidence: next to where all goes to infinity; fails if larger: a
	 * corner that is near is cut off, if smaller: it is beyond any page */
	if (!(w > 1e-6))
		return false;
	*to_x = (t->m[0][0] * x + t->m[1][0] * y + t->m[2][0]) / w;
	*to_y = (t->m[0][1] * x + t->m[1][1] * y + t->m[2][1]) / w;
	return true;
}

/** The whole pixel below or above a coordinate, which noise is not to move */
static int outwards(double n, bool up)
{
	return to_pixels(up ? ceil(n - 1e-3) : floor(n + 1e-3));
}

/** What is around where a rectangle goes, but for what of it is behind who looks
 * at it; false if all is */
static bool around(const struct box_transform *t, const struct rect *r,
		double to[4])
{
	/* confidence: next to where all goes to infinity, as in
	 * box_transform_point() */
	const double least = 1e-6;
	double at[4][3];
	bool any = false;
	int i, k;

	for (i = 0; i < 4; i++) {
		double x = i == 1 || i == 2 ? r->x1 : r->x0;
		double y = i >= 2 ? r->y1 : r->y0;

		for (k = 0; k < 3; k++)
			at[i][k] = t->m[0][k] * x + t->m[1][k] * y + t->m[2][k];
	}
	to[0] = to[1] = INFINITY;
	to[2] = to[3] = -INFINITY;
	for (i = 0; i < 4; i++) {
		const double *a = at[i], *b = at[(i + 1) % 4];
		double p[2][3];
		int n = 0;

		if (a[2] > least)
			memcpy(p[n++], a, sizeof(p[0]));
		if ((a[2] > least) != (b[2] > least)) {
			/* where the side goes behind */
			double part = (least - a[2]) / (b[2] - a[2]);

			for (k = 0; k < 3; k++)
				p[n][k] = a[k] + (b[k] - a[k]) * part;
			p[n++][2] = least;
		}
		while (n-- > 0) {
			any = true;
			for (k = 0; k < 2; k++) {
				to[k] = fmin(to[k], p[n][k] / p[n][2]);
				to[k + 2] = fmax(to[k + 2], p[n][k] / p[n][2]);
			}
		}
	}
	return any;
}

/* exported function documented in html/transform.h */
void box_transform_rect(const struct box_transform *t, struct rect *r)
{
	double to[4];

	if (around(t, r, to) == false) {
		r->x1 = r->x0;
		r->y1 = r->y0;
		return;
	}
	r->x0 = outwards(to[0], false);
	r->y0 = outwards(to[1], false);
	r->x1 = outwards(to[2], true);
	r->y1 = outwards(to[3], true);
}

/* exported function documented in html/transform.h */
bool box_transform_invert(const struct box_transform *t,
		struct box_transform *back)
{
	const double (*m)[3] = t->m;
	double det;
	int i, j;

	for (i = 0; i < 3; i++) {
		for (j = 0; j < 3; j++) {
			int a = (j + 1) % 3, b = (j + 2) % 3;
			int c = (i + 1) % 3, d = (i + 2) % 3;

			back->m[i][j] = m[a][c] * m[b][d] - m[a][d] * m[b][c];
		}
	}
	det = m[0][0] * back->m[0][0] + m[1][0] * back->m[0][1] +
			m[2][0] * back->m[0][2];
	if (!(fabs(det) > 1e-9))
		return false;
	for (i = 0; i < 3; i++)
		for (j = 0; j < 3; j++)
			back->m[i][j] /= det;
	return true;
}

/* exported function documented in html/transform.h */
void box_transform_to_page(const css_unit_ctx *unit_len_ctx, struct box *box,
		const struct box *within, int more, struct rect *r)
{
	/* A float too goes through those that it is in, and not only through
	 * those of its container: they paint it (box_float_painter()) */
	for (; box != within; box = box->parent) {
		struct box_transform t;
		int x, y;

		if (box_is_transformed(box) == false)
			continue;
		box_coords(box, &x, &y);
		if (box_transform_rest(unit_len_ctx, box, x, y, 1, &t)) {
			r->x0 -= more;
			r->y0 -= more;
			r->x1 += more;
			r->y1 += more;
			box_transform_rect(&t, r);
		}
	}
}

/** Take a point through the transform of one box; false if nothing shows there */
static bool from_around(const css_unit_ctx *unit_len_ctx, struct box *box,
		double *x, double *y)
{
	struct box_transform t, back;
	int box_x, box_y;

	if (box_is_transformed(box) == false)
		return true;
	box_coords(box, &box_x, &box_y);
	if (box_transform_rest(unit_len_ctx, box, box_x, box_y, 1, &t) == false)
		return true;
	return box_transform_invert(&t, &back) &&
			box_transform_point(&back, *x, *y, x, y);
}

/** As box_transform_from_page(), without rounding on the way */
static bool from_page(const css_unit_ctx *unit_len_ctx, struct box *box,
		double *x, double *y)
{
	/* the outermost first */
	return box == NULL || (from_page(unit_len_ctx, box->parent, x, y) &&
			from_around(unit_len_ctx, box, x, y));
}

/* exported function documented in html/transform.h */
bool box_transform_from_page(const css_unit_ctx *unit_len_ctx,
		struct box *box, int *x, int *y)
{
	struct box *b;
	double at_x = *x + 0.5, at_y = *y + 0.5;	/* of the pixel */

	for (b = box; b != NULL && box_is_transformed(b) == false;
			b = b->parent)
		;
	if (b == NULL)
		return true;	/* as nearly always */
	if (from_page(unit_len_ctx, b, &at_x, &at_y) == false)
		return false;
	*x = to_pixels(floor(at_x));
	*y = to_pixels(floor(at_y));
	return true;
}

/* exported function documented in html/transform.h */
void box_transform_from_around(const css_unit_ctx *unit_len_ctx,
		struct box *box, int *x, int *y)
{
	double at_x = *x + 0.5, at_y = *y + 0.5;

	if (box_is_transformed(box) &&
			from_around(unit_len_ctx, box, &at_x, &at_y)) {
		*x = to_pixels(floor(at_x));
		*y = to_pixels(floor(at_y));
	}
}

/* exported function documented in html/transform.h */
void box_transform_into(const css_unit_ctx *unit_len_ctx, struct box *box,
		int *x, int *y)
{
	int box_x, box_y;

	box_transform_from_page(unit_len_ctx, box, x, y);
	box_coords(box, &box_x, &box_y);
	*x -= box_x;
	*y -= box_y;
}
