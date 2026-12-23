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
	int corner, i, j, n = 0;

	if (x < shape->edge.x0 || x >= shape->edge.x1 || y < shape->edge.y0 ||
			y >= shape->edge.y1)
		return 0;
	for (corner = 0; corner < 4; corner++) {
		const float rx = shape->radius[corner][0];
		const float ry = shape->radius[corner][1];
		/* from the middle of the ellipse, outwards */
		const float dx = corner == 0 || corner == 3 ?
				shape->edge.x0 + rx - (x + 0.5f) :
				x + 0.5f - (shape->edge.x1 - rx);
		const float dy = corner < 2 ?
				shape->edge.y0 + ry - (y + 0.5f) :
				y + 0.5f - (shape->edge.y1 - ry);
		float d;

		if (rx <= 0 || ry <= 0 || dx <= -0.5f || dy <= -0.5f)
			continue;
		d = (sqrtf(dx * dx / (rx * rx) + dy * dy / (ry * ry)) - 1) *
				fminf(rx, ry);
		if (d >= 1 && dx > 0 && dy > 0)
			return 0;
		if (d <= -1)
			return 256;
		for (i = 0; i < SAMPLES; i++) {
			const float sy = fmaxf(dy + (i + 0.5f) / SAMPLES -
					0.5f, 0) / ry;

			for (j = 0; j < SAMPLES; j++) {
				const float sx = fmaxf(dx + (j + 0.5f) /
						SAMPLES - 0.5f, 0) / rx;

				n += sx * sx + sy * sy <= 1;
			}
		}
		return n * 256 / (SAMPLES * SAMPLES);
	}
	return 256;
}

#endif
