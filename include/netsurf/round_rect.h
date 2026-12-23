/*
 * round_rect.h — Rectangles with rounded corners
 */

#ifndef NETSURF_ROUND_RECT_H
#define NETSURF_ROUND_RECT_H

#include <math.h>
#include <stdbool.h>

#include "netsurf/types.h"

/** A rectangle whose corners are quarters of ellipses */
struct round_rect {
	struct rect edge;
	/** Radii, across and down; those of a side are together no longer than
	 * it. Top left, top right, bottom right, bottom left. */
	float radius[4][2];
};

/** The pixels in which a corner's curve is */
static inline struct rect round_rect_corner(const struct round_rect *shape,
		int corner)
{
	const int w = ceilf(shape->radius[corner][0]);
	const int h = ceilf(shape->radius[corner][1]);
	struct rect r = shape->edge;

	if (corner == 0 || corner == 3)
		r.x1 = r.x0 + w;
	else
		r.x0 = r.x1 - w;
	if (corner < 2)
		r.y1 = r.y0 + h;
	else
		r.y0 = r.y1 - h;
	return r;
}

/** How much of a pixel is in the shape, 0 to 256 */
static inline int round_rect_coverage(const struct round_rect *shape, int x,
		int y)
{
	/* confidence; samples in a row and rows in a pixel at the edge; larger:
	 * corners take long, smaller: their steps are seen */
	enum { SAMPLES = 4 };
	/* from the middle of the ellipses that end in the pixel, outwards; in
	 * a leaf two opposite corners can */
	float dx[4], dy[4], rx[4], ry[4];
	int corner, i, k, curves = 0, n = 0;

	if (x < shape->edge.x0 || x >= shape->edge.x1 || y < shape->edge.y0 ||
			y >= shape->edge.y1)
		return 0;
	for (corner = 0; corner < 4; corner++) {
		const float w = shape->radius[corner][0];
		const float h = shape->radius[corner][1];
		const float right = corner == 0 || corner == 3 ?
				shape->edge.x0 + w - (x + 0.5f) :
				x + 0.5f - (shape->edge.x1 - w);
		const float down = corner < 2 ?
				shape->edge.y0 + h - (y + 0.5f) :
				y + 0.5f - (shape->edge.y1 - h);
		float d;

		if (w <= 0 || h <= 0 || right <= -0.5f || down <= -0.5f)
			continue;
		d = (sqrtf(right * right / (w * w) + down * down / (h * h)) -
				1) * fminf(w, h);
		if (d >= 1 && right > 0 && down > 0)
			return 0;
		if (d <= -1)
			continue;
		dx[curves] = right;
		dy[curves] = down;
		rx[curves] = corner == 0 || corner == 3 ? -w : w;
		ry[curves++] = corner < 2 ? -h : h;
	}
	if (curves == 0)
		return 256;
	for (i = 0; i < SAMPLES * SAMPLES; i++) {
		/* of the pixel, right and down */
		const float sx = (i % SAMPLES + 0.5f) / SAMPLES - 0.5f;
		const float sy = (i / SAMPLES + 0.5f) / SAMPLES - 0.5f;

		for (k = 0; k < curves; k++) {
			const float a = fmaxf(dx[k] + (rx[k] < 0 ? -sx : sx),
					0) / rx[k];
			const float b = fmaxf(dy[k] + (ry[k] < 0 ? -sy : sy),
					0) / ry[k];

			if (a * a + b * b > 1)
				break;
		}
		n += k == curves;
	}
	return n * 256 / (SAMPLES * SAMPLES);
}

#endif
