/*
 * Copyright 2008 Vincent Sanders <vince@simtec.co.uk>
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
 * Framebuffer implementation of generic bitmap interface.
 */

#include <inttypes.h>
#include <sys/types.h>
#include <stdbool.h>
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libnsfb.h>
#include <libnsfb_plot.h>

#include "utils/log.h"
#include "utils/utils.h"
#include "netsurf/bitmap.h"
#include "netsurf/plotters.h"
#include "netsurf/content.h"

#include "framebuffer/gui.h"
#include "framebuffer/fbtk.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/bitmap.h"
#include "framebuffer/scale.h"

/* Memory limit: screenfuls of scaled copies that are kept. One is what a page
 * shows at once, the other what a scroll brings back. Fails if larger: memory
 * for what nobody sees; if smaller: a page is scaled anew at each repaint. */
#define KEPT_SCREENS 2

/** A bitmap at another size */
struct scaled {
	struct scaled *next;
	nsfb_t *of;
	nsfb_t *copy;		/**< NULL if there is none now */
	bool changed;		/**< The bitmap did since it was shown */
	int width;
	int height;
	unsigned int paint;	/**< The last one that showed it */
};

/** Those that are kept, the last used first */
static struct scaled *kept;

/** Which repaint this is */
static unsigned int paint;

/* exported interface documented in framebuffer/bitmap.h */
void framebuffer_bitmap_paint_begins(void)
{
	paint++;
}

static void scaled_free(struct scaled *s)
{
	if (s->copy != NULL)
		nsfb_free(s->copy);
	free(s);
}

/** A bitmap has other pixels now: its copies are of no use */
static void scaled_changed(nsfb_t *of)
{
	struct scaled *s;

	for (s = kept; s != NULL; s = s->next) {
		if (s->of != of)
			continue;
		if (s->copy != NULL)
			nsfb_free(s->copy);
		s->copy = NULL;
		s->changed = true;
	}
}

/**
 * Make room for a copy, by what was not used for the longest time
 *
 * \return false if what this repaint shows leaves none
 */
static bool scaled_make_room(size_t wanted, size_t screen_pixels)
{
	for (;;) {
		struct scaled *s, *last = NULL;
		size_t pixels = wanted;

		for (s = kept; s != NULL; s = s->next) {
			if (s->copy == NULL)
				continue;
			pixels += (size_t) s->width * s->height;
			if (s->paint != paint)
				last = s;
		}
		if (pixels <= KEPT_SCREENS * screen_pixels)
			return true;
		if (last == NULL)
			return false;
		nsfb_free(last->copy);
		last->copy = NULL;
	}
}

/** A bitmap goes, and all that is known of its copies */
static void forget_scaled(nsfb_t *of)
{
	struct scaled **link = &kept;

	while (*link != NULL) {
		struct scaled *s = *link;

		if (s->of == of) {
			*link = s->next;
			scaled_free(s);
		} else {
			link = &s->next;
		}
	}
}

/* exported interface documented in framebuffer/bitmap.h */
nsfb_t *framebuffer_bitmap_scaled_part(nsfb_t *bitmap, int width, int height,
		const nsfb_bbox_t *part)
{
	unsigned char *from, *to;
	int from_width, from_height, from_line, to_line;
	enum nsfb_format_e format;
	nsfb_t *copy = nsfb_new(NSFB_SURFACE_RAM);

	if (copy == NULL)
		return NULL;
	nsfb_get_geometry(bitmap, &from_width, &from_height, &format);
	nsfb_get_buffer(bitmap, &from, &from_line);
	nsfb_set_geometry(copy, part->x1 - part->x0, part->y1 - part->y0,
			format);
	if (nsfb_init(copy) == -1) {
		nsfb_free(copy);
		return NULL;
	}
	nsfb_get_buffer(copy, &to, &to_line);
	if (from == NULL || to == NULL || fb_scale(
			(const nsfb_colour_t *) (void *) from, from_width,
			from_height, from_line / 4,
			format == NSFB_FMT_ABGR8888, width, height, part,
			(nsfb_colour_t *) (void *) to, to_line / 4) == false) {
		nsfb_free(copy);
		return NULL;
	}
	return copy;
}

/* exported interface documented in framebuffer/bitmap.h */
nsfb_t *framebuffer_bitmap_scaled(nsfb_t *bitmap, int width, int height,
		size_t screen_pixels, bool tiled)
{
	const nsfb_bbox_t whole = { 0, 0, width, height };
	static size_t largest;
	struct scaled **link, *s = NULL;

	/* what is half clear is drawn on a surface of its own, a smaller one */
	if (screen_pixels > largest)
		largest = screen_pixels;
	screen_pixels = largest;

	for (link = &kept; *link != NULL; link = &(*link)->next) {
		s = *link;
		if (s->of == bitmap && s->width == width &&
				s->height == height) {
			*link = s->next;
			break;
		}
		s = NULL;
	}
	if ((size_t) width * height > screen_pixels)
		s = NULL;	/* it was never kept */
	else if (s == NULL)
		s = calloc(1, sizeof(*s));
	if (s == NULL)
		return NULL;
	s->of = bitmap;
	s->width = width;
	s->height = height;
	s->next = kept;
	kept = s;
	s->paint = paint;
	if (s->copy != NULL)
		return s->copy;

	/* One that changed since the last repaint may do so again, as an
	 * animation: only what is seen of it is made, until a repaint finds it as
	 * it was. Of tiles all is needed anyway. */
	if (s->changed && tiled == false) {
		s->changed = false;
		return NULL;
	}
	s->changed = false;
	if (scaled_make_room((size_t) width * height, screen_pixels))
		s->copy = framebuffer_bitmap_scaled_part(bitmap, width, height,
				&whole);
	return s->copy;
}

/**
 * Create a bitmap.
 *
 * \param  width   width of image in pixels
 * \param  height  width of image in pixels
 * \param  state   a flag word indicating the initial state
 * \return an opaque struct bitmap, or NULL on memory exhaustion
 */
static void *bitmap_create(int width, int height, enum gui_bitmap_flags flags)
{
	nsfb_t *bm;

	/* libnsfb counts the bits in an int */
	if (width <= 0 || height <= 0 || width > INT_MAX / 32 / height)
		return NULL;

	bm = nsfb_new(NSFB_SURFACE_RAM);
	if (bm == NULL) {
		return NULL;
	}

	if ((flags & BITMAP_OPAQUE) == 0) {
		nsfb_set_geometry(bm, width, height, NSFB_FMT_ABGR8888);
	} else {
		nsfb_set_geometry(bm, width, height, NSFB_FMT_XBGR8888);
	}

	if (nsfb_init(bm) == -1) {
		nsfb_free(bm);
		return NULL;
	}

	if (flags & BITMAP_CLEAR) {
		unsigned char *pixels;
		int stride;

		nsfb_get_buffer(bm, &pixels, &stride);
		memset(pixels, 0, (size_t)stride * height);
	}

	return bm;
}


/**
 * Return a pointer to the pixel data in a bitmap.
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 * \return pointer to the pixel buffer
 *
 * The pixel data is packed as BITMAP_FORMAT, possibly with padding at the end
 * of rows. The width of a row in bytes is given by bitmap_get_rowstride().
 */
static unsigned char *bitmap_get_buffer(void *bitmap)
{
	nsfb_t *bm = bitmap;
	unsigned char *bmpptr;

	assert(bm != NULL);

	nsfb_get_buffer(bm, &bmpptr, NULL);

	return bmpptr;
}


/**
 * Find the width of a pixel row in bytes.
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 * \return width of a pixel row in the bitmap
 */
static size_t bitmap_get_rowstride(void *bitmap)
{
	nsfb_t *bm = bitmap;
	int bmpstride;

	assert(bm != NULL);

	nsfb_get_buffer(bm, NULL, &bmpstride);

	return bmpstride;
}


/**
 * Free a bitmap.
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 */
static void bitmap_destroy(void *bitmap)
{
	nsfb_t *bm = bitmap;

	assert(bm != NULL);

	forget_scaled(bm);
	nsfb_free(bm);
}


/**
 * The bitmap image has changed, so flush any persistant cache.
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 */
static void bitmap_modified(void *bitmap)
{
	scaled_changed(bitmap);
}

/**
 * Sets wether a bitmap should be plotted opaque
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 * \param  opaque  whether the bitmap should be plotted opaque
 */
static void bitmap_set_opaque(void *bitmap, bool opaque)
{
	nsfb_t *bm = bitmap;

	assert(bm != NULL);

	if (framebuffer_bitmap_get_opaque(bm) != opaque)
		scaled_changed(bm);
	if (opaque) {
		nsfb_set_geometry(bm, 0, 0, NSFB_FMT_XBGR8888);
	} else {
		nsfb_set_geometry(bm, 0, 0, NSFB_FMT_ABGR8888);
	}
}


/**
 * Gets weather a bitmap should be plotted opaque
 *
 * \param  bitmap  a bitmap, as returned by bitmap_create()
 */
bool framebuffer_bitmap_get_opaque(void *bitmap)
{
	nsfb_t *bm = bitmap;
	enum nsfb_format_e format;

	assert(bm != NULL);

	nsfb_get_geometry(bm, NULL, NULL, &format);

	if (format == NSFB_FMT_ABGR8888)
		return false;

	return true;
}

static int bitmap_get_width(void *bitmap)
{
	nsfb_t *bm = bitmap;
	int width;

	assert(bm != NULL);

	nsfb_get_geometry(bm, &width, NULL, NULL);

	return(width);
}

static int bitmap_get_height(void *bitmap)
{
	nsfb_t *bm = bitmap;
	int height;

	assert(bm != NULL);

	nsfb_get_geometry(bm, NULL, &height, NULL);

	return(height);
}

/**
 * Render content into a bitmap.
 *
 * \param bitmap the bitmap to draw to
 * \param content content structure to render
 * \return true on success and bitmap updated else false
 */
static nserror
bitmap_render(struct bitmap *bitmap,
	      struct hlcache_handle *content)
{
	nsfb_t *tbm = (nsfb_t *)bitmap; /* target bitmap */
	nsfb_t *bm; /* temporary bitmap */
	nsfb_t *current; /* current main fb */
	int width, height; /* target bitmap width height */
	int cwidth, cheight;/* content width /height */
	nsfb_bbox_t loc;

	struct redraw_context ctx = {
		.interactive = false,
		.background_images = true,
		.plot = &fb_plotters
	};

	nsfb_get_geometry(tbm, &width, &height, NULL);

	NSLOG(netsurf, INFO, "width %d, height %d", width, height);

	/* Calculate size of buffer to render the content into */
	/* We get the width from the largest of the bitmap width and the content
	 * width, unless it exceeds 1024, in which case we use 1024. This means
	 * we never create excessively large render buffers for huge contents,
	 * which would eat memory and cripple performance. */
	cwidth = max(width, min(content_get_width(content), 1024));
	/* The height is set in proportion with the width, according to the
	 * aspect ratio of the required thumbnail. */
	cheight = ((cwidth * height) + (width / 2)) / width;

	/* create temporary surface */
	bm = nsfb_new(NSFB_SURFACE_RAM);
	if (bm == NULL) {
		return NSERROR_NOMEM;
	}

	nsfb_set_geometry(bm, cwidth, cheight, NSFB_FMT_XBGR8888);

	if (nsfb_init(bm) == -1) {
		nsfb_free(bm);
		return NSERROR_NOMEM;
	}

	current = framebuffer_set_surface(bm);

	/* render the content into temporary surface */
	content_scaled_redraw(content, cwidth, cheight, &ctx);

	framebuffer_set_surface(current);

	loc.x0 = 0;
	loc.y0 = 0;
	loc.x1 = width;
	loc.y1 = height;

	nsfb_plot_copy(bm, NULL, tbm, &loc);
	scaled_changed(tbm);

	nsfb_free(bm);

	return NSERROR_OK;
}

static struct gui_bitmap_table bitmap_table = {
	.create = bitmap_create,
	.destroy = bitmap_destroy,
	.set_opaque = bitmap_set_opaque,
	.get_opaque = framebuffer_bitmap_get_opaque,
	.get_buffer = bitmap_get_buffer,
	.get_rowstride = bitmap_get_rowstride,
	.get_width = bitmap_get_width,
	.get_height = bitmap_get_height,
	.modified = bitmap_modified,
	.render = bitmap_render,
};

struct gui_bitmap_table *framebuffer_bitmap_table = &bitmap_table;


/*
 * Local Variables:
 * c-basic-offset:8
 * End:
 */
