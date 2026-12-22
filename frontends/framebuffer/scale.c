/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "framebuffer/scale.h"

/* Weights add up to this. Two channels of a pixel are summed at once, 16 bits
 * for each: 255 times it and the half added for rounding must fit them. */
#define ONE 256
#define HALF 0x00800080u
#define TWO_CHANNELS 0x00ff00ffu

/** Which pixels make each of the new ones, along one side */
struct axis {
	int *first;		/**< the first of them */
	uint16_t *weights;	/**< most for each */
	int most;		/**< how many they are at most */
};

static void axis_free(struct axis *a)
{
	free(a->first);
	free(a->weights);
}

/**
 * Work out one side
 *
 * \param size   what it has
 * \param want   what it is to have
 * \param start  the first of the new pixels that is wanted
 * \param count  how many are
 */
static bool axis_make(struct axis *a, int size, int want, int start, int count)
{
	int i, k;

	a->most = want < size ? size / want + 2 : 2;
	a->first = malloc(count * sizeof(*a->first));
	a->weights = calloc((size_t) count * a->most, sizeof(*a->weights));
	if (a->first == NULL || a->weights == NULL) {
		axis_free(a);
		return false;
	}

	for (i = 0; i < count; i++) {
		uint16_t *weights = a->weights + (size_t) i * a->most;
		const int64_t at = start + i;

		if (want < size) {
			/* It covers size of units of which a pixel has want */
			const int64_t from = at * size;
			int64_t done = 0;
			int given = 0;

			a->first[i] = from / want;
			for (k = 0; done < size; k++) {
				int upto;

				done = (a->first[i] + k + 1) * (int64_t) want -
						from;
				if (done > size)
					done = size;
				/* rounded so that they add up */
				upto = (done * ONE + size / 2) / size;
				weights[k] = upto - given;
				given = upto;
			}
		} else {
			/* Its middle, in units of which a pixel has 2 want, from
			 * the middle of the first pixel */
			const int64_t middle = (2 * at + 1) * size - want;
			int second;

			if (middle <= 0) {
				a->first[i] = 0;
				second = 0;
			} else {
				a->first[i] = middle / (2 * (int64_t) want);
				second = (middle % (2 * (int64_t) want)) * ONE /
						(2 * (int64_t) want);
			}
			if (a->first[i] >= size - 1) {
				a->first[i] = size - 1;
				second = 0;
			}
			weights[0] = ONE - second;
			weights[1] = second;
		}
	}
	return true;
}

/** Colours by how opaque they are: what is clear has none to add */
static void premultiply(uint32_t *to, const uint32_t *from, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		const uint32_t p = from[i], a = p >> 24;
		uint32_t rb, g;

		if (a == 255) {
			to[i] = p;
			continue;
		}
		rb = (p & TWO_CHANNELS) * a + HALF;
		rb = ((rb + ((rb >> 8) & TWO_CHANNELS)) >> 8) & TWO_CHANNELS;
		g = ((p >> 8) & 255) * a + 128;
		g = ((g + (g >> 8)) >> 8) & 255;
		to[i] = a << 24 | g << 8 | rb;
	}
}

static uint32_t undo(uint32_t channel, uint32_t a)
{
	const uint32_t c = (channel * 255 + a / 2) / a;

	return c > 255 ? 255 : c;
}

static void unpremultiply(uint32_t *row, int count)
{
	int i;

	for (i = 0; i < count; i++) {
		const uint32_t p = row[i], a = p >> 24;

		if (a != 255 && a != 0)
			row[i] = a << 24 | undo(p >> 16 & 255, a) << 16 |
					undo(p >> 8 & 255, a) << 8 |
					undo(p & 255, a);
	}
}

/** Scale a row to its new width */
static void across(uint32_t *to, const uint32_t *from, const struct axis *a,
		int count)
{
	const uint16_t *weights = a->weights;
	int i, k;

	for (i = 0; i < count; i++, weights += a->most) {
		const uint32_t *p = from + a->first[i];
		uint32_t even = HALF, odd = HALF;

		for (k = 0; k < a->most; k++) {
			if (weights[k] == 0)
				continue;	/* it may not be there */
			even += (p[k] & TWO_CHANNELS) * weights[k];
			odd += ((p[k] >> 8) & TWO_CHANNELS) * weights[k];
		}
		to[i] = ((even >> 8) & TWO_CHANNELS) | (odd & ~TWO_CHANNELS);
	}
}

/* exported interface documented in framebuffer/scale.h */
bool fb_scale(const nsfb_colour_t *from, int from_width, int from_height,
		int from_stride, bool alpha, int width, int height,
		const nsfb_bbox_t *part, nsfb_colour_t *to, int to_stride)
{
	const int columns = part->x1 - part->x0, rows = part->y1 - part->y0;
	struct axis x, y;
	uint32_t *kept, *sums, *opaque = NULL;	/* rows at their new width */
	int *kept_row;				/* which row each of them is */
	bool ok = false;
	int i, k, r;

	if (axis_make(&x, from_width, width, part->x0, columns) == false)
		return false;
	if (axis_make(&y, from_height, height, part->y0, rows) == false) {
		axis_free(&x);
		return false;
	}
	kept = malloc((size_t) y.most * columns * sizeof(*kept));
	kept_row = malloc(y.most * sizeof(*kept_row));
	sums = malloc((size_t) 2 * columns * sizeof(*sums));
	if (alpha)
		opaque = malloc((size_t) from_width * sizeof(*opaque));
	if (kept == NULL || kept_row == NULL || sums == NULL ||
			(alpha && opaque == NULL))
		goto done;
	for (k = 0; k < y.most; k++)
		kept_row[k] = -1;

	for (r = 0; r < rows; r++) {
		const uint16_t *weights = y.weights + (size_t) r * y.most;
		uint32_t *out = (uint32_t *) to + (size_t) r * to_stride;

		for (i = 0; i < 2 * columns; i++)
			sums[i] = HALF;
		for (k = 0; k < y.most; k++) {
			const int row = y.first[r] + k, slot = row % y.most;
			const uint32_t weight = weights[k];
			uint32_t *line = kept + (size_t) slot * columns;

			if (weight == 0)
				continue;
			if (kept_row[slot] != row) {
				const uint32_t *source = (const uint32_t *) from +
						(size_t) row * from_stride;

				if (alpha) {
					premultiply(opaque, source, from_width);
					source = opaque;
				}
				across(line, source, &x, columns);
				kept_row[slot] = row;
			}
			for (i = 0; i < columns; i++) {
				sums[i] += (line[i] & TWO_CHANNELS) * weight;
				sums[columns + i] += ((line[i] >> 8) &
						TWO_CHANNELS) * weight;
			}
		}
		for (i = 0; i < columns; i++)
			out[i] = ((sums[i] >> 8) & TWO_CHANNELS) |
					(sums[columns + i] & ~TWO_CHANNELS);
		if (alpha)
			unpremultiply(out, columns);
	}
	ok = true;

done:
	free(opaque);
	free(sums);
	free(kept_row);
	free(kept);
	axis_free(&y);
	axis_free(&x);
	return ok;
}
