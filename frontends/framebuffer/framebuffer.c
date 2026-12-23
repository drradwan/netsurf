/*
 * Copyright 2008 Vincent Sanders <vince@simtec.co.uk>
 *
 * Framebuffer interface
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

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libnsfb.h>
#include <libnsfb_plot.h>
#include <libnsfb_event.h>
#include <libnsfb_cursor.h>

#include "utils/utils.h"
#include "utils/log.h"
#include "utils/utf8.h"
#include "netsurf/browser_window.h"
#include "netsurf/plotters.h"
#include "netsurf/round_rect.h"
#include "netsurf/bitmap.h"

#include "framebuffer/gui.h"
#include "framebuffer/fbtk.h"
#include "framebuffer/framebuffer.h"
#include "framebuffer/font.h"
#include "framebuffer/bitmap.h"

/* netsurf framebuffer library handle */
static nsfb_t *nsfb;


/**
 * A group of objects painted as a whole with an opacity (CSS opacity).
 *
 * The plotters draw the group onto a copy of the backdrop held in a
 * RAM surface of the target's format, and the group is blended onto
 * the target once, at group end. With the backdrop copied in, every
 * plot composites against what it would have composited against on the
 * target (libnsfb blends against the destination pixel and has no
 * group opacity of its own), so the group's contents overlap each other
 * as if opaque, and the result is then faded as a whole. Pixels are
 * straight (not premultiplied) 0x00RRGGBB; the layer is XRGB8888.
 */
struct fb_group {
	nsfb_t *target;		/* surface the group is blended onto */
	nsfb_t *layer;		/* RAM surface the group is drawn on */
	int x0;			/* layer origin, in its target's coordinates */
	int y0;
	int width;		/* layer size in pixels */
	int height;
	unsigned int opacity;	/* 0 (nothing shows) to 255 (opaque) */
	int tx0;		/* layer origin in the framebuffer's coordinates:
				 * the target's own tx0, ty0 plus x0, y0 */
	int ty0;
	uint8_t *alpha;		/* of a transform, once it is plotted again:
				 * how opaque each pixel is */
	uint32_t *black;	/* what it was over black */
};

/* Safety limit; nesting depth of opacity groups, a layer is allocated
 * per level for as long as it is drawn; source: unmeasured, the memory
 * budget in the prototype PLAN (under 50 MB) against a viewport-sized
 * layer (8.3 MB at 1920x1080); larger: a hostile page holds that much
 * more memory per extra level while it redraws; smaller: groups nested
 * deeper are painted opaque inside their parent group.
 * fb_groups_refused counts the groups it bound. */
#define FB_GROUPS_MAX 4

static struct fb_group fb_groups[FB_GROUPS_MAX];
static int fb_group_depth = 0;
static unsigned int fb_groups_refused = 0;


/**
 * Move a rectangle from target coordinates to the current group's layer.
 *
 * \param box rectangle to move
 */
static inline void group_move_bbox(nsfb_bbox_t *box)
{
	if (fb_group_depth > 0) {
		const struct fb_group *group = &fb_groups[fb_group_depth - 1];

		box->x0 -= group->tx0;
		box->y0 -= group->ty0;
		box->x1 -= group->tx0;
		box->y1 -= group->ty0;
	}
}


/**
 * Move a point from target coordinates to the current group's layer.
 *
 * \param x horizontal coordinate to move
 * \param y vertical coordinate to move
 */
static inline void group_move_point(int *x, int *y)
{
	if (fb_group_depth > 0) {
		const struct fb_group *group = &fb_groups[fb_group_depth - 1];

		*x -= group->tx0;
		*y -= group->ty0;
	}
}


/* The groups are after the plotters that use them for what is not opaque */
static nserror framebuffer_plot_group_opacity_start(
		const struct redraw_context *ctx, const struct rect *area,
		unsigned int opacity);
static nserror framebuffer_plot_group_opacity_end(
		const struct redraw_context *ctx);

/**
 * Blend a colour over what is in a rectangle
 *
 * \param rect  in the coordinates of the current surface
 * \param c     a colour with an opacity
 * \return false if the surface has another format
 */
static bool fill_blended(const nsfb_bbox_t *rect, colour c)
{
	/* 0 to 256, so that opaque is all of it */
	uint32_t weight = colour_opacity(c) + (colour_opacity(c) >> 7);
	const uint8_t bytes[4] = { c >> 16, c >> 8, c, 0 };
	enum nsfb_format_e format;
	nsfb_bbox_t clip;
	uint32_t source, even, odd;
	uint8_t *ptr;
	int linelen, x, y, x0, y0, x1, y1;

	nsfb_get_geometry(nsfb, NULL, NULL, &format);
	if (format != NSFB_FMT_XRGB8888)
		return false;
	nsfb_plot_get_clip(nsfb, &clip);
	x0 = rect->x0 > clip.x0 ? rect->x0 : clip.x0;
	y0 = rect->y0 > clip.y0 ? rect->y0 : clip.y0;
	x1 = rect->x1 < clip.x1 ? rect->x1 : clip.x1;
	y1 = rect->y1 < clip.y1 ? rect->y1 : clip.y1;

	nsfb_get_buffer(nsfb, &ptr, &linelen);
	/* The bytes of a pixel are blended alike, in whichever order the
	 * machine has them */
	memcpy(&source, bytes, sizeof(source));
	even = (source & 0xff00ff) * weight;
	odd = ((source >> 8) & 0xff00ff) * weight;
	weight = 256 - weight;
	for (y = y0; y < y1; y++) {
		uint32_t *row = (uint32_t *)(ptr + y * linelen);

		for (x = x0; x < x1; x++) {
			uint32_t t = row[x];

			row[x] = (((even + (t & 0xff00ff) * weight) >> 8) &
					0xff00ff) |
				((odd + ((t >> 8) & 0xff00ff) * weight) &
					0xff00ff00);
		}
	}
	return true;
}

/**
 * Have what is drawn next blended if its colour is not opaque
 *
 * \param c        Made opaque
 * \param started  Updated with whether a group is to be ended
 * \return false if nothing of it shows
 */
static bool start_blending(const struct redraw_context *ctx,
		const struct rect *area, colour *c, bool *started)
{
	unsigned int opacity = colour_opacity(*c);
	nserror res;

	*started = false;
	*c &= 0xffffff;
	if (opacity == 255)
		return true;
	if (opacity == 0)
		return false;
	res = framebuffer_plot_group_opacity_start(ctx, area, opacity);
	*started = res == NSERROR_OK;
	/* It is outside of the clip rectangle */
	return res != NSERROR_INVALID;
}


/**
 * \brief Sets a clip rectangle for subsequent plot operations.
 *
 * \param ctx The current redraw context.
 * \param clip The rectangle to limit all subsequent plot
 *              operations within.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_clip(const struct redraw_context *ctx, const struct rect *clip)
{
	nsfb_bbox_t nsfb_clip;
	nsfb_clip.x0 = clip->x0;
	nsfb_clip.y0 = clip->y0;
	nsfb_clip.x1 = clip->x1;
	nsfb_clip.y1 = clip->y1;
	group_move_bbox(&nsfb_clip);

	if (!nsfb_plot_set_clip(nsfb, &nsfb_clip)) {
		return NSERROR_INVALID;
	}
	return NSERROR_OK;
}


/**
 * Plots an arc
 *
 * plot an arc segment around (x,y), anticlockwise from angle1
 *  to angle2. Angles are measured anticlockwise from
 *  horizontal, in degrees.
 *
 * \param ctx The current redraw context.
 * \param style Style controlling the arc plot.
 * \param x The x coordinate of the arc.
 * \param y The y coordinate of the arc.
 * \param radius The radius of the arc.
 * \param angle1 The start angle of the arc.
 * \param angle2 The finish angle of the arc.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_arc(const struct redraw_context *ctx,
	       const plot_style_t *style,
	       int x, int y, int radius, int angle1, int angle2)
{
	group_move_point(&x, &y);

	if (!nsfb_plot_arc(nsfb, x, y, radius, angle1, angle2, style->fill_colour)) {
		return NSERROR_INVALID;
	}
	return NSERROR_OK;
}


/**
 * Plots a circle
 *
 * Plot a circle centered on (x,y), which is optionally filled.
 *
 * \param ctx The current redraw context.
 * \param style Style controlling the circle plot.
 * \param x x coordinate of circle centre.
 * \param y y coordinate of circle centre.
 * \param radius circle radius.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_disc(const struct redraw_context *ctx,
		const plot_style_t *style,
		int x, int y, int radius)
{
	nsfb_bbox_t ellipse;
	ellipse.x0 = x - radius;
	ellipse.y0 = y - radius;
	ellipse.x1 = x + radius;
	ellipse.y1 = y + radius;
	group_move_bbox(&ellipse);

	if (style->fill_type != PLOT_OP_TYPE_NONE) {
		nsfb_plot_ellipse_fill(nsfb, &ellipse, style->fill_colour);
	}

	if (style->stroke_type != PLOT_OP_TYPE_NONE) {
		nsfb_plot_ellipse(nsfb, &ellipse, style->stroke_colour);
	}
	return NSERROR_OK;
}


/**
 * Plots a line
 *
 * plot a line from (x0,y0) to (x1,y1). Coordinates are at
 *  centre of line width/thickness.
 *
 * \param ctx The current redraw context.
 * \param style Style controlling the line plot.
 * \param line A rectangle defining the line to be drawn
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_line(const struct redraw_context *ctx,
		const plot_style_t *style,
		const struct rect *line)
{
	int half = plot_style_fixed_to_int(style->stroke_width) / 2 + 1;
	struct rect area = {
		.x0 = (line->x0 < line->x1 ? line->x0 : line->x1) - half,
		.y0 = (line->y0 < line->y1 ? line->y0 : line->y1) - half,
		.x1 = (line->x0 < line->x1 ? line->x1 : line->x0) + half + 1,
		.y1 = (line->y0 < line->y1 ? line->y1 : line->y0) + half + 1
	};
	colour stroke = style->stroke_colour;
	nsfb_bbox_t rect;
	nsfb_plot_pen_t pen;
	bool blended = false;

	if (style->stroke_type != PLOT_OP_TYPE_NONE &&
			start_blending(ctx, &area, &stroke, &blended) == false)
		return NSERROR_OK;

	rect.x0 = line->x0;
	rect.y0 = line->y0;
	rect.x1 = line->x1;
	rect.y1 = line->y1;
	group_move_bbox(&rect);

	if (style->stroke_type != PLOT_OP_TYPE_NONE) {

		if (style->stroke_type == PLOT_OP_TYPE_DOT) {
			pen.stroke_type = NFSB_PLOT_OPTYPE_PATTERN;
			pen.stroke_pattern = 0xAAAAAAAA;
		} else if (style->stroke_type == PLOT_OP_TYPE_DASH) {
			pen.stroke_type = NFSB_PLOT_OPTYPE_PATTERN;
			pen.stroke_pattern = 0xF0F0F0F0;
		} else {
			pen.stroke_type = NFSB_PLOT_OPTYPE_SOLID;
		}

		pen.stroke_colour = stroke;
		pen.stroke_width = plot_style_fixed_to_int(style->stroke_width);
		nsfb_plot_line(nsfb, &rect, &pen);
	}

	return blended ? framebuffer_plot_group_opacity_end(ctx) : NSERROR_OK;
}


/**
 * Plots a rectangle.
 *
 * The rectangle can be filled an outline or both controlled
 *  by the plot style The line can be solid, dotted or
 *  dashed. Top left corner at (x0,y0) and rectangle has given
 *  width and height.
 *
 * \param ctx The current redraw context.
 * \param style Style controlling the rectangle plot.
 * \param nsrect A rectangle defining the line to be drawn
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_rectangle(const struct redraw_context *ctx,
		     const plot_style_t *style,
		     const struct rect *nsrect)
{
	nsfb_bbox_t rect;
	bool dotted = false;
	bool dashed = false;

	rect.x0 = nsrect->x0;
	rect.y0 = nsrect->y0;
	rect.x1 = nsrect->x1;
	rect.y1 = nsrect->y1;
	group_move_bbox(&rect);

	if (style->fill_type != PLOT_OP_TYPE_NONE &&
			(colour_opacity(style->fill_colour) == 255 ||
			fill_blended(&rect, style->fill_colour) == false)) {
		nsfb_plot_rectangle_fill(nsfb, &rect, style->fill_colour);
	}

	if (style->stroke_type != PLOT_OP_TYPE_NONE) {
		if (style->stroke_type == PLOT_OP_TYPE_DOT) {
			dotted = true;
		}

		if (style->stroke_type == PLOT_OP_TYPE_DASH) {
			dashed = true;
		}

		nsfb_plot_rectangle(nsfb, &rect,
				plot_style_fixed_to_int(style->stroke_width),
				style->stroke_colour, dotted, dashed);
	}
	return NSERROR_OK;
}


/**
 * Plot a polygon
 *
 * Plots a filled polygon with straight lines between
 * points. The lines around the edge of the ploygon are not
 * plotted. The polygon is filled with the non-zero winding
 * rule.
 *
 * \param ctx The current redraw context.
 * \param style Style controlling the polygon plot.
 * \param p verticies of polygon
 * \param n number of verticies.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_polygon(const struct redraw_context *ctx,
		   const plot_style_t *style,
		   const int *p,
		   unsigned int n)
{
	const int *points = p;
	int *moved = NULL;
	colour fill = style->fill_colour;
	struct rect area = { INT_MAX, INT_MAX, INT_MIN, INT_MIN };
	bool plotted, blended;
	unsigned int k;

	for (k = 0; k < n; k++) {
		if (p[k * 2] < area.x0) area.x0 = p[k * 2];
		if (p[k * 2] >= area.x1) area.x1 = p[k * 2] + 1;
		if (p[k * 2 + 1] < area.y0) area.y0 = p[k * 2 + 1];
		if (p[k * 2 + 1] >= area.y1) area.y1 = p[k * 2 + 1] + 1;
	}
	if (start_blending(ctx, &area, &fill, &blended) == false)
		return NSERROR_OK;

	if (fb_group_depth > 0) {
		const struct fb_group *group = &fb_groups[fb_group_depth - 1];
		unsigned int i;

		moved = malloc(n * 2 * sizeof(int));
		if (moved == NULL) {
			if (blended)
				framebuffer_plot_group_opacity_end(ctx);
			return NSERROR_NOMEM;
		}
		for (i = 0; i < n; i++) {
			moved[i * 2] = p[i * 2] - group->tx0;
			moved[i * 2 + 1] = p[i * 2 + 1] - group->ty0;
		}
		points = moved;
	}

	plotted = nsfb_plot_polygon(nsfb, points, n, fill);
	free(moved);
	if (blended)
		framebuffer_plot_group_opacity_end(ctx);

	if (!plotted) {
		return NSERROR_INVALID;
	}
	return NSERROR_OK;
}


/**
 * Plots a path.
 *
 * Path plot consisting of cubic Bezier curves. Line and fill colour is
 *  controlled by the plot style.
 *
 * \param ctx The current redraw context.
 * \param pstyle Style controlling the path plot.
 * \param p elements of path
 * \param n nunber of elements on path
 * \param transform A transform to apply to the path.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_path(const struct redraw_context *ctx,
		const plot_style_t *pstyle,
		const float *p,
		unsigned int n,
		const float transform[6])
{
	NSLOG(netsurf, INFO, "path unimplemented");
	return NSERROR_OK;
}


/**
 * Plot what the clip shows of a bitmap that is larger than the screen at the
 * size it is to have
 */
static nserror framebuffer_plot_part(nsfb_t *bm, int x, int y, int width,
		int height, const nsfb_bbox_t *clip)
{
	nsfb_bbox_t loc = { x, y, x + width, y + height };
	nsfb_bbox_t part;
	nsfb_t *copy;
	bool ok;

	if (loc.x0 < clip->x0)
		loc.x0 = clip->x0;
	if (loc.y0 < clip->y0)
		loc.y0 = clip->y0;
	if (loc.x1 > clip->x1)
		loc.x1 = clip->x1;
	if (loc.y1 > clip->y1)
		loc.y1 = clip->y1;
	if (loc.x0 >= loc.x1 || loc.y0 >= loc.y1)
		return NSERROR_OK;

	part.x0 = loc.x0 - x;
	part.y0 = loc.y0 - y;
	part.x1 = loc.x1 - x;
	part.y1 = loc.y1 - y;
	copy = framebuffer_bitmap_scaled_part(bm, width, height, &part);
	if (copy == NULL) {
		/* without memory for it, the pixels that are nearest */
		loc = (nsfb_bbox_t) { x, y, x + width, y + height };
		ok = nsfb_plot_copy(bm, NULL, nsfb, &loc);
	} else {
		ok = nsfb_plot_copy(copy, NULL, nsfb, &loc);
		nsfb_free(copy);
	}
	return ok ? NSERROR_OK : NSERROR_INVALID;
}

/** The place of the first tile that reaches into the clip, along one side */
static int first_tile(int at, int size, int clip)
{
	const int before = clip - at;

	return before >= 0 ? at + before / size * size :
			at - (size - 1 - before) / size * size;
}

/**
 * Plot tiles larger than the screen, of which the clip can only show a few
 */
static nserror framebuffer_plot_large_tiles(nsfb_t *bm, int x, int y, int width,
		int height, bool repeat_x, bool repeat_y,
		const nsfb_bbox_t *clip)
{
	nserror res = NSERROR_OK;
	int across;

	if (repeat_x)
		x = first_tile(x, width, clip->x0);
	if (repeat_y)
		y = first_tile(y, height, clip->y0);
	do {
		across = x;
		do {
			res = framebuffer_plot_part(bm, across, y, width,
					height, clip);
			across += width;
		} while (res == NSERROR_OK && repeat_x && across < clip->x1);
		y += height;
	} while (res == NSERROR_OK && repeat_y && y < clip->y1);
	return res;
}

/**
 * Plot a bitmap
 *
 * Tiled plot of a bitmap image. (x,y) gives the top left
 * coordinate of an explicitly placed tile. From this tile the
 * image can repeat in all four directions -- up, down, left
 * and right -- to the extents given by the current clip
 * rectangle.
 *
 * The bitmap_flags say whether to tile in the x and y
 * directions. If not tiling in x or y directions, the single
 * image is plotted. The width and height give the dimensions
 * the image is to be scaled to.
 *
 * \param ctx The current redraw context.
 * \param bitmap The bitmap to plot
 * \param x The x coordinate to plot the bitmap
 * \param y The y coordiante to plot the bitmap
 * \param width The width of area to plot the bitmap into
 * \param height The height of area to plot the bitmap into
 * \param bg the background colour to alpha blend into
 * \param flags the flags controlling the type of plot operation
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_bitmap(const struct redraw_context *ctx,
		  struct bitmap *bitmap,
		  int x, int y,
		  int width,
		  int height,
		  colour bg,
		  bitmap_flags_t flags)
{
	nsfb_bbox_t loc;
	nsfb_bbox_t clipbox;
	bool repeat_x = (flags & BITMAPF_REPEAT_X);
	bool repeat_y = (flags & BITMAPF_REPEAT_Y);
	int bmwidth;
	int bmheight;
	int bmstride;
	enum nsfb_format_e bmformat;
	unsigned char *bmptr;
	nsfb_t *bm = (nsfb_t *)bitmap;

	group_move_point(&x, &y);

	/* x and y define coordinate of top left of of the initial explicitly
	 * placed tile. The width and height are the image scaling and the
	 * bounding box defines the extent of the repeat (which may go in all
	 * four directions from the initial tile).
	 */

	nsfb_plot_get_clip(nsfb, &clipbox);
	nsfb_get_geometry(bm, &bmwidth, &bmheight, &bmformat);

	/* At another size there is a smooth copy, if it is not too large. One
	 * pixel is the same at any size. */
	if (width > 0 && height > 0 && (width != bmwidth ||
			height != bmheight) && bmwidth * bmheight > 1) {
		int screen_width, screen_height;
		nsfb_t *copy;

		nsfb_get_geometry(nsfb, &screen_width, &screen_height, NULL);
		copy = framebuffer_bitmap_scaled(bm, width, height,
				(size_t) screen_width * screen_height,
				repeat_x || repeat_y);
		if (copy != NULL) {
			bm = copy;
			nsfb_get_geometry(bm, &bmwidth, &bmheight, &bmformat);
		} else if (!(repeat_x || repeat_y)) {
			return framebuffer_plot_part(bm, x, y, width, height,
					&clipbox);
		} else if ((size_t) width * height >
				(size_t) screen_width * screen_height) {
			return framebuffer_plot_large_tiles(bm, x, y, width,
					height, repeat_x, repeat_y, &clipbox);
		}
	}

	if (!(repeat_x || repeat_y)) {
		/* Not repeating at all, so just plot it */
		loc.x0 = x;
		loc.y0 = y;
		loc.x1 = loc.x0 + width;
		loc.y1 = loc.y0 + height;

		if (!nsfb_plot_copy(bm, NULL, nsfb, &loc)) {
			return NSERROR_INVALID;
		}
		return NSERROR_OK;
	}

	nsfb_get_buffer(bm, &bmptr, &bmstride);

	/* Optimise tiled plots of 1x1 bitmaps by replacing with a flat fill
	 * of the area.  Can only be done when image is fully opaque. */
	if ((bmwidth == 1) && (bmheight == 1)) {
		if ((*(nsfb_colour_t *)bmptr & 0xff000000) != 0) {
			if (!nsfb_plot_rectangle_fill(nsfb, &clipbox,
						      *(nsfb_colour_t *)bmptr)) {
				return NSERROR_INVALID;
			}
			return NSERROR_OK;
		}
	}

	/* Optimise tiled plots of bitmaps scaled to 1x1 by replacing with
	 * a flat fill of the area.  Can only be done when image is fully
	 * opaque. */
	if ((width == 1) && (height == 1)) {
		if (framebuffer_bitmap_get_opaque(bm)) {
			/** TODO: Currently using top left pixel. Maybe centre
			 *        pixel or average value would be better. */
			if (!nsfb_plot_rectangle_fill(nsfb, &clipbox,
						      *(nsfb_colour_t *)bmptr)) {
				return NSERROR_INVALID;
			}
			return NSERROR_OK;
		}
	}

	/* get left most tile position */
	if (repeat_x) {
		if (x < clipbox.x0) {
			/* Fast-forward: tile origin is left of clip (e.g. fixed
			 * background positioned at viewport origin while the
			 * element is far to the right).  Advance by whole tile
			 * steps so the first tile overlaps clipbox.x0.
			 * Without this, bitmap_tiles_x receives xoff >= width
			 * and computes a negative pvideo_pos, rendering at the
			 * wrong screen position. */
			x += ((clipbox.x0 - x) / width) * width;
		} else {
			for (; x > clipbox.x0; x -= width);
		}
	}

	/* get top most tile position */
	if (repeat_y) {
		if (y < clipbox.y0) {
			/* Same fix for the vertical axis. */
			y += ((clipbox.y0 - y) / height) * height;
		} else {
			for (; y > clipbox.y0; y -= height);
		}
	}

	/* set up top left tile location */
	loc.x0 = x;
	loc.y0 = y;
	loc.x1 = loc.x0 + width;
	loc.y1 = loc.y0 + height;

	/* plot tiling across and down to extents */
	nsfb_plot_bitmap_tiles(nsfb, &loc,
			repeat_x ? ((clipbox.x1 - x) + width  - 1) / width  : 1,
			repeat_y ? ((clipbox.y1 - y) + height - 1) / height : 1,
			(nsfb_colour_t *)bmptr, bmwidth, bmheight,
			bmstride * 8 / 32, bmformat == NSFB_FMT_ABGR8888);

	return NSERROR_OK;
}


#ifdef FB_USE_FREETYPE
/**
 * Text plotting.
 *
 * \param ctx The current redraw context.
 * \param fstyle plot style for this text
 * \param x x coordinate
 * \param y y coordinate
 * \param text UTF-8 string to plot
 * \param length length of string, in bytes
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_text(const struct redraw_context *ctx,
		const struct plot_font_style *fstyle,
		int x,
		int y,
		const char *text,
		size_t length)
{
	uint32_t ucs4;
	size_t nxtchr = 0;
	FT_Glyph glyph;
	FT_BitmapGlyph bglyph;
	nsfb_bbox_t loc;

	unsigned int opacity = colour_opacity(fstyle->foreground);
	uint8_t *faded = NULL;
	size_t faded_size = 0;

	/* color: transparent */
	if (fstyle->foreground == NS_TRANSPARENT || opacity == 0)
		return NSERROR_OK;

	group_move_point(&x, &y);

	while (nxtchr < length) {
		ucs4 = utf8_to_ucs4(text + nxtchr, length - nxtchr);
		nxtchr = utf8_next(text, length, nxtchr);

		glyph = fb_getglyph(fstyle, ucs4);
		if (glyph == NULL)
			continue;

		if (glyph->format == FT_GLYPH_FORMAT_BITMAP) {
			bglyph = (FT_BitmapGlyph)glyph;

			loc.x0 = x + bglyph->left;
			loc.y0 = y - bglyph->top;
			loc.x1 = loc.x0 + bglyph->bitmap.width;
			loc.y1 = loc.y0 + bglyph->bitmap.rows;

			/* now, draw to our target surface */
			if (bglyph->bitmap.pixel_mode == FT_PIXEL_MODE_MONO &&
					opacity < 255) {
			    const FT_Bitmap *bits = &bglyph->bitmap;
			    size_t size = (size_t) bits->width * bits->rows, i;

			    if (size > faded_size) {
				    uint8_t *more = realloc(faded, size);

				    if (more == NULL)
					    break;
				    faded = more;
				    faded_size = size;
			    }
			    for (i = 0; i < size; i++) {
				    size_t col = i % bits->width;
				    const uint8_t *row = bits->buffer +
						    (int) (i / bits->width) *
						    bits->pitch;

				    faded[i] = (row[col >> 3] & (0x80 >>
						    (col & 7))) != 0 ?
						    opacity : 0;
			    }
			    nsfb_plot_glyph8(nsfb, &loc, faded, bits->width,
					     fstyle->foreground & 0xffffff);
			} else if (bglyph->bitmap.pixel_mode ==
					FT_PIXEL_MODE_MONO) {
			    nsfb_plot_glyph1(nsfb,
					     &loc,
					     bglyph->bitmap.buffer,
					     bglyph->bitmap.pitch,
					     fstyle->foreground);
			} else {
			    const uint8_t *shape = bglyph->bitmap.buffer;
			    size_t size = (size_t)abs(bglyph->bitmap.pitch) *
					    bglyph->bitmap.rows, i;

			    /* The glyph is kept for others */
			    if (opacity < 255 && size > faded_size) {
				    uint8_t *more = realloc(faded, size);

				    if (more == NULL)
					    break;
				    faded = more;
				    faded_size = size;
			    }
			    if (opacity < 255) {
				    for (i = 0; i < size; i++)
					    faded[i] = shape[i] * opacity / 255;
				    shape = faded;
			    }
			    nsfb_plot_glyph8(nsfb,
					     &loc,
					     shape,
					     bglyph->bitmap.pitch,
					     fstyle->foreground);
			}
		}
		x += glyph->advance.x >> 16;

	}
	free(faded);
	return NSERROR_OK;

}

#else

/**
 * Text plotting.
 *
 * \param ctx The current redraw context.
 * \param fstyle plot style for this text
 * \param x x coordinate
 * \param y y coordinate
 * \param text UTF-8 string to plot
 * \param length length of string, in bytes
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_text(const struct redraw_context *ctx,
		const struct plot_font_style *fstyle,
		int x,
		int y,
		const char *text,
		size_t length)
{
    enum fb_font_style style = fb_get_font_style(fstyle);
    int size = fb_get_font_size(fstyle);
    const uint8_t *chrp;
    size_t nxtchr = 0;
    nsfb_bbox_t loc;
    uint32_t ucs4;
    int p = FB_FONT_PITCH * size;
    int w = FB_FONT_WIDTH * size;
    int h = FB_FONT_HEIGHT * size;

    group_move_point(&x, &y);

    y -= ((h * 3) / 4);
    /* the coord is the bottom-left of the pixels offset by 1 to make
     * it work since fb coords are the top-left of pixels */
    y += 1;

    while (nxtchr < length) {
	ucs4 = utf8_to_ucs4(text + nxtchr, length - nxtchr);
	nxtchr = utf8_next(text, length, nxtchr);

	if (!codepoint_displayable(ucs4))
		continue;

	loc.x0 = x;
	loc.y0 = y;
	loc.x1 = loc.x0 + w;
	loc.y1 = loc.y0 + h;

	chrp = fb_get_glyph(ucs4, style, size);
	nsfb_plot_glyph1(nsfb, &loc, chrp, p, fstyle->foreground);

	x += w;

    }

    return NSERROR_OK;
}
#endif


/**
 * Blend a group's layer onto its target with the group's opacity.
 *
 * Each layer pixel is the group's colour over the backdrop copy; it
 * takes the place of the target pixel (the backdrop) to the extent of
 * the opacity. Pixels are XRGB8888; their four bytes are blended alike,
 * in whichever order the machine has them.
 *
 * \param group the group to blend
 */
static void
fb_group_blend(struct fb_group *group)
{
	uint32_t layer_weight = group->opacity;		/* 0 to 255 */
	uint32_t target_weight = 256 - group->opacity;	/* 256 to 1 */
	uint8_t *layer_ptr;
	uint8_t *target_ptr;
	int layer_linelen;
	int target_linelen;
	int x;
	int y;

	nsfb_get_buffer(group->layer, &layer_ptr, &layer_linelen);
	nsfb_get_buffer(group->target, &target_ptr, &target_linelen);

	for (y = 0; y < group->height; y++) {
		const uint32_t *layer =
			(const uint32_t *)(layer_ptr + y * layer_linelen);
		uint32_t *target = (uint32_t *)(target_ptr +
				(group->y0 + y) * target_linelen +
				group->x0 * (int)sizeof(uint32_t));

		for (x = 0; x < group->width; x++) {
			uint32_t l = layer[x];
			uint32_t t = target[x];

			target[x] =
				((((l & 0xff00ff) * layer_weight +
				   (t & 0xff00ff) * target_weight) >> 8) &
				 0xff00ff) |
				((((l >> 8) & 0xff00ff) * layer_weight +
				  ((t >> 8) & 0xff00ff) * target_weight) &
				 0xff00ff00);
		}
	}
}


/**
 * Start a group of objects painted as a whole with an opacity.
 *
 * The plotters are switched to a RAM layer holding a copy of the
 * group's backdrop; see struct fb_group.
 *
 * \param ctx The current redraw context.
 * \param area The rectangle of the target the group may alter.
 * \param opacity of the group, 0 (nothing shows) to 255 (opaque).
 * \return NSERROR_OK if the group was started, else an error: no
 *         group was started and the group is plotted opaque.
 */
static nserror
framebuffer_plot_group_opacity_start(const struct redraw_context *ctx,
		const struct rect *area,
		unsigned int opacity)
{
	enum nsfb_format_e format;
	nsfb_bbox_t clip;
	nsfb_bbox_t layer_clip;
	struct rect moved;
	struct fb_group *group;
	nsfb_t *layer;
	uint8_t *target_ptr;
	uint8_t *layer_ptr;
	int target_linelen;
	int layer_linelen;
	int x0;
	int y0;
	int x1;
	int y1;
	int y;

	if (fb_group_depth >= FB_GROUPS_MAX) {
		if (fb_groups_refused++ == 0) {
			NSLOG(netsurf, WARNING,
			      "opacity groups nested deeper than %d are painted opaque",
			      FB_GROUPS_MAX);
		}
		return NSERROR_NOMEM;
	}

	/* Only a 32bpp XRGB8888 target can be blended onto, and the layer
	 * needs only the part of the area within the current clip.  The
	 * current surface is the enclosing group's layer when the group is
	 * nested: its clip is in that layer's coordinates, so the area
	 * (which arrives in target coordinates) is moved the same way the
	 * plotters move what they draw. */
	nsfb_get_geometry(nsfb, NULL, NULL, &format);
	if (format != NSFB_FMT_XRGB8888) {
		return NSERROR_NOT_IMPLEMENTED;
	}
	if (fb_group_depth > 0) {
		const struct fb_group *enclosing =
			&fb_groups[fb_group_depth - 1];

		moved.x0 = area->x0 - enclosing->tx0;
		moved.y0 = area->y0 - enclosing->ty0;
		moved.x1 = area->x1 - enclosing->tx0;
		moved.y1 = area->y1 - enclosing->ty0;
		area = &moved;
	}
	nsfb_plot_get_clip(nsfb, &clip);
	x0 = area->x0 > clip.x0 ? area->x0 : clip.x0;
	y0 = area->y0 > clip.y0 ? area->y0 : clip.y0;
	x1 = area->x1 < clip.x1 ? area->x1 : clip.x1;
	y1 = area->y1 < clip.y1 ? area->y1 : clip.y1;
	if (x0 >= x1 || y0 >= y1) {
		return NSERROR_INVALID;
	}

	layer = nsfb_new(NSFB_SURFACE_RAM);
	if (layer == NULL) {
		return NSERROR_NOMEM;
	}
	if ((nsfb_set_geometry(layer, x1 - x0, y1 - y0, NSFB_FMT_XRGB8888) == -1) ||
	    (nsfb_init(layer) == -1)) {
		nsfb_free(layer);
		return NSERROR_NOMEM;
	}

	group = &fb_groups[fb_group_depth];
	group->target = nsfb;
	group->layer = layer;
	group->x0 = x0;
	group->y0 = y0;
	group->width = x1 - x0;
	group->height = y1 - y0;
	group->opacity = opacity;
	group->alpha = NULL;
	group->black = NULL;
	if (fb_group_depth > 0) {
		group->tx0 = fb_groups[fb_group_depth - 1].tx0 + x0;
		group->ty0 = fb_groups[fb_group_depth - 1].ty0 + y0;
	} else {
		group->tx0 = x0;
		group->ty0 = y0;
	}

	/* the group is drawn over a copy of its backdrop */
	nsfb_get_buffer(nsfb, &target_ptr, &target_linelen);
	nsfb_get_buffer(layer, &layer_ptr, &layer_linelen);
	for (y = 0; y < group->height; y++) {
		memcpy(layer_ptr + y * layer_linelen,
				target_ptr + (y0 + y) * target_linelen +
					x0 * (int)sizeof(uint32_t),
				(size_t)group->width * sizeof(uint32_t));
	}

	nsfb = layer;
	fb_group_depth++;

	layer_clip.x0 = 0;
	layer_clip.y0 = 0;
	layer_clip.x1 = group->width;
	layer_clip.y1 = group->height;
	nsfb_plot_set_clip(nsfb, &layer_clip);

	return NSERROR_OK;
}


/**
 * End the most recently started opacity group: blend it onto its
 * target.
 *
 * \param ctx The current redraw context.
 * \return NSERROR_OK on success else error code.
 */
static nserror
framebuffer_plot_group_opacity_end(const struct redraw_context *ctx)
{
	struct fb_group *group;

	if (fb_group_depth == 0) {
		return NSERROR_INVALID;
	}

	fb_group_depth--;
	group = &fb_groups[fb_group_depth];
	nsfb = group->target;
	fb_group_blend(group);
	nsfb_free(group->layer);

	return NSERROR_OK;
}


/* Safety limit; the pixels of the layer of a transform; source: two viewports
 * of 1920x1080, as something half as large needs four times what shows of it at
 * most; larger: a page that shows a huge box small takes the TV's memory (9
 * bytes a pixel), smaller: such a box is painted at its own size.
 * fb_transforms_refused counts those it bound. */
#define FB_TRANSFORM_PIXELS (4 * 1920 * 1080)

/* Confidence; how many samples in a row make a pixel of something smaller;
 * larger: small things take long, smaller: thin lines come and go in them */
#define FB_TRANSFORM_SAMPLES 8

/* Confidence; how many samples in a row a pixel at the edge takes; larger:
 * large boxes take longer, smaller: steps show in the edges of turned ones */
#define FB_TRANSFORM_EDGE 4

static unsigned int fb_transforms_refused = 0;


/** Start a group that is painted scaled, turned or skewed: over black */
static nserror
framebuffer_plot_group_transform_start(const struct redraw_context *ctx,
		const struct rect *area)
{
	enum nsfb_format_e format;
	struct fb_group *group;
	nsfb_bbox_t clip;
	nsfb_t *layer;
	uint8_t *pixels;
	int linelen;
	int64_t width = (int64_t)area->x1 - area->x0;
	int64_t height = (int64_t)area->y1 - area->y0;

	nsfb_get_geometry(nsfb, NULL, NULL, &format);
	if (format != NSFB_FMT_XRGB8888) {
		return NSERROR_NOT_IMPLEMENTED;
	}
	if (width <= 0 || height <= 0) {
		return NSERROR_INVALID;
	}
	if (fb_group_depth >= FB_GROUPS_MAX ||
			width * height > FB_TRANSFORM_PIXELS) {
		if (fb_transforms_refused++ == 0) {
			NSLOG(netsurf, WARNING, "a transform of %d by %d pixels, %d deep, is painted flat",
			      (int)width, (int)height, fb_group_depth);
		}
		return NSERROR_NOMEM;
	}

	layer = nsfb_new(NSFB_SURFACE_RAM);
	if (layer == NULL) {
		return NSERROR_NOMEM;
	}
	if ((nsfb_set_geometry(layer, width, height, NSFB_FMT_XRGB8888) == -1) ||
	    (nsfb_init(layer) == -1)) {
		nsfb_free(layer);
		return NSERROR_NOMEM;
	}

	group = &fb_groups[fb_group_depth];
	group->target = nsfb;
	group->layer = layer;
	group->x0 = group->y0 = 0;
	group->width = width;
	group->height = height;
	group->opacity = 255;
	/* wherever the target is: it is plotted by the page's coordinates */
	group->tx0 = area->x0;
	group->ty0 = area->y0;
	group->alpha = malloc(width * height);
	group->black = malloc(width * height * sizeof(uint32_t));
	if (group->alpha == NULL || group->black == NULL) {
		free(group->alpha);
		free(group->black);
		nsfb_free(layer);
		return NSERROR_NOMEM;
	}
	nsfb_get_buffer(layer, &pixels, &linelen);
	memset(pixels, 0, (size_t)linelen * height);

	nsfb = layer;
	fb_group_depth++;

	clip.x0 = clip.y0 = 0;
	clip.x1 = width;
	clip.y1 = height;
	nsfb_plot_set_clip(nsfb, &clip);

	return NSERROR_OK;
}


/** It is all there over black, and now comes over white */
static nserror
framebuffer_plot_group_transform_again(const struct redraw_context *ctx)
{
	struct fb_group *group = &fb_groups[fb_group_depth - 1];
	nsfb_bbox_t clip = { 0, 0, group->width, group->height };
	uint8_t *pixels;
	int linelen;
	int y;

	nsfb_get_buffer(group->layer, &pixels, &linelen);
	for (y = 0; y < group->height; y++) {
		memcpy(group->black + (size_t)y * group->width,
				pixels + (size_t)y * linelen,
				group->width * sizeof(uint32_t));
	}
	memset(pixels, 0xff, (size_t)linelen * group->height);
	nsfb_plot_set_clip(nsfb, &clip);

	return NSERROR_OK;
}


/** The colour of a point of the flat group times how opaque it is, and that:
 * mixed from the four pixels around it, but not across the edge of the box,
 * which is no pixel that fades out. The edge is in the group's own pixels. */
static inline void
fb_transform_sample(const struct fb_group *group, const struct rect *edge,
		double x, double y, uint32_t sum[5])
{
	int fx, fy, px, py, i, c;
	int x0 = 0, y0 = 0, x1 = group->width, y1 = group->height;

	x -= group->tx0;
	y -= group->ty0;
	if (!(x >= 0 && y >= 0 && x < x1 && y < y1)) {
		return;
	}
	if (x >= edge->x0 && x < edge->x1 && y >= edge->y0 && y < edge->y1) {
		x0 = edge->x0;
		y0 = edge->y0;
		x1 = edge->x1;
		y1 = edge->y1;
	} else if (x > edge->x0 - 1 && x < edge->x1 + 1 &&
			y > edge->y0 - 1 && y < edge->y1 + 1) {
		/* next to it: this pixel alone */
		x0 = (int)x;
		y0 = (int)y;
		x1 = x0 + 1;
		y1 = y0 + 1;
	}
	/* the middle of a pixel is half a pixel from its corner */
	fx = (int)((x + 0.5) * 256);
	fy = (int)((y + 0.5) * 256);
	px = (fx >> 8) - 1;
	py = (fy >> 8) - 1;
	fx &= 0xff;
	fy &= 0xff;
	for (i = 0; i < 4; i++) {
		int ix = px + (i & 1), iy = py + (i >> 1);
		uint32_t weight = ((i & 1) ? fx : 256 - fx) *
				((i >> 1) ? fy : 256 - fy);
		const uint8_t *pixel;
		size_t at;

		if (weight == 0) {
			continue;
		}
		ix = ix < x0 ? x0 : ix >= x1 ? x1 - 1 : ix;
		iy = iy < y0 ? y0 : iy >= y1 ? y1 - 1 : iy;
		at = (size_t)iy * group->width + ix;
		if (group->alpha[at] == 0) {
			continue;
		}
		pixel = (const uint8_t *)&group->black[at];
		for (c = 0; c < 4; c++) {
			sum[c] += (pixel[c] * weight) >> 8;
		}
		sum[4] += (group->alpha[at] * weight) >> 8;
	}
}


/** Take more samples of a pixel that an edge of the box goes through, or near
 * it: how much of it is within that. The edge is at u of the flat group, and
 * across and down are how far u goes in a pixel that way */
static inline void fb_transform_edge(double u, double low, double high,
		double across, double down, int *n_across, int *n_down)
{
	const double reach = fabs(across) + fabs(down);

	if (fabs(u - low) >= reach && fabs(u - high) >= reach) {
		return;
	}
	/* confidence: next to nothing of a pixel; fails if larger: steps show
	 * in edges that are nearly level, if smaller: level ones take longer */
	if (fabs(across) > 1e-3 && *n_across < FB_TRANSFORM_EDGE) {
		*n_across = FB_TRANSFORM_EDGE;
	}
	if (fabs(down) > 1e-3 && *n_down < FB_TRANSFORM_EDGE) {
		*n_down = FB_TRANSFORM_EDGE;
	}
}


/** How many samples a pixel takes one way: as many as pixels it covers */
static int fb_transform_samples(double x, double y)
{
	double covers = ceil(sqrt(x * x + y * y) - 0.01);

	return covers > FB_TRANSFORM_SAMPLES ? FB_TRANSFORM_SAMPLES :
			covers > 1 ? (int)covers : 1;
}


/** End the group: paint it, scaled, turned or skewed */
static nserror
framebuffer_plot_group_transform_end(const struct redraw_context *ctx,
		const struct rect *to, const double from[3][3],
		const struct rect *box)
{
	struct fb_group *group;
	struct rect edge;
	struct rect seen;	/* what is not clear, of the group's pixels */
	nsfb_bbox_t clip;
	uint8_t *pixels;
	int linelen;
	int tx0 = 0, ty0 = 0;	/* of the target, in the page's coordinates */
	int x0, y0, x1, y1, x, y;

	if (fb_group_depth == 0) {
		return NSERROR_INVALID;
	}
	group = &fb_groups[fb_group_depth - 1];
	/* the part of it that is there */
	edge.x0 = clamp(box->x0 - group->tx0, 0, group->width);
	edge.y0 = clamp(box->y0 - group->ty0, 0, group->height);
	edge.x1 = clamp(box->x1 - group->tx0, 0, group->width);
	edge.y1 = clamp(box->y1 - group->ty0, 0, group->height);
	nsfb_get_buffer(group->layer, &pixels, &linelen);
	seen.x0 = seen.y0 = INT_MAX;
	seen.x1 = seen.y1 = 0;
	for (y = 0; y < group->height; y++) {
		for (x = 0; x < group->width; x++) {
			size_t at = (size_t)y * group->width + x;
			const uint8_t *black = (uint8_t *)&group->black[at];
			const uint8_t *white = pixels + (size_t)y * linelen +
					x * sizeof(uint32_t);
			int c, clear = 255;

			/* What shows through brings white in, alike in all of
			 * its colours; the last byte is none (libnsfb), and
			 * blending leaves 0 there */
			for (c = 0; c < 3; c++) {
				if (white[c] - black[c] < clear)
					clear = white[c] - black[c];
			}
			group->alpha[at] = 255 - (clear > 0 ? clear : 0);
			if (clear < 255) {
				seen.x0 = min(seen.x0, x);
				seen.x1 = max(seen.x1, x + 1);
				seen.y0 = min(seen.y0, y);
				seen.y1 = y + 1;
			}
		}
	}

	fb_group_depth--;
	nsfb = group->target;
	if (fb_group_depth > 0) {
		tx0 = fb_groups[fb_group_depth - 1].tx0;
		ty0 = fb_groups[fb_group_depth - 1].ty0;
	}
	nsfb_plot_get_clip(nsfb, &clip);
	x0 = to->x0 - tx0 > clip.x0 ? to->x0 - tx0 : clip.x0;
	y0 = to->y0 - ty0 > clip.y0 ? to->y0 - ty0 : clip.y0;
	x1 = to->x1 - tx0 < clip.x1 ? to->x1 - tx0 : clip.x1;
	y1 = to->y1 - ty0 < clip.y1 ? to->y1 - ty0 : clip.y1;

	nsfb_get_buffer(nsfb, &pixels, &linelen);
	for (y = seen.x1 > 0 ? y0 : y1; y < y1; y++) {
		uint8_t *target = pixels + (size_t)y * linelen +
				x0 * sizeof(uint32_t);

		for (x = x0; x < x1; x++, target += sizeof(uint32_t)) {
			uint32_t sum[5] = { 0, 0, 0, 0, 0 };
			double px = x + tx0, py = y + ty0;
			/* in the middle, and how that changes */
			double w = from[0][2] * (px + 0.5) +
					from[1][2] * (py + 0.5) + from[2][2];
			double u, v, reach_u, reach_v;
			int across, down, i, j, n, c;

			if (!(w > 0)) {
				continue;
			}
			u = (from[0][0] * (px + 0.5) + from[1][0] * (py + 0.5) +
					from[2][0]) / w;
			v = (from[0][1] * (px + 0.5) + from[1][1] * (py + 0.5) +
					from[2][1]) / w;
			/* nothing within a pixel of the target around it */
			reach_u = (fabs(from[0][0] - u * from[0][2]) +
					fabs(from[1][0] - u * from[1][2])) / w + 1;
			reach_v = (fabs(from[0][1] - v * from[0][2]) +
					fabs(from[1][1] - v * from[1][2])) / w + 1;
			if (u - group->tx0 < seen.x0 - reach_u ||
					u - group->tx0 > seen.x1 + reach_u ||
					v - group->ty0 < seen.y0 - reach_v ||
					v - group->ty0 > seen.y1 + reach_v) {
				continue;
			}
			across = fb_transform_samples(
					(from[0][0] - u * from[0][2]) / w,
					(from[0][1] - v * from[0][2]) / w);
			down = fb_transform_samples(
					(from[1][0] - u * from[1][2]) / w,
					(from[1][1] - v * from[1][2]) / w);
			fb_transform_edge(u - group->tx0, edge.x0, edge.x1,
					(from[0][0] - u * from[0][2]) / w,
					(from[1][0] - u * from[1][2]) / w,
					&across, &down);
			fb_transform_edge(v - group->ty0, edge.y0, edge.y1,
					(from[0][1] - v * from[0][2]) / w,
					(from[1][1] - v * from[1][2]) / w,
					&across, &down);
			n = across * down;
			for (j = 0; j < down; j++) {
				double sy = py + (j + 0.5) / down;

				for (i = 0; i < across; i++) {
					double sx = px + (i + 0.5) / across;

					w = from[0][2] * sx + from[1][2] * sy +
							from[2][2];
					if (!(w > 0)) {
						continue;
					}
					fb_transform_sample(group, &edge,
						(from[0][0] * sx +
						from[1][0] * sy +
						from[2][0]) / w,
						(from[0][1] * sx +
						from[1][1] * sy +
						from[2][1]) / w, sum);
				}
			}
			if (sum[4] == 0) {
				continue;
			}
			for (c = 0; c < 4; c++) {
				uint32_t was = target[c];
				uint32_t opaque = sum[4] / n;	/* of 65280 */
				uint32_t is = (sum[c] / n + was *
						(65280 - opaque) / 255 + 128) >>
						8;

				target[c] = is > 255 ? 255 : is;
			}
		}
	}
	free(group->alpha);
	free(group->black);
	group->alpha = NULL;
	group->black = NULL;
	nsfb_free(group->layer);

	return NSERROR_OK;
}


/** Something that is seen as far as a mask is opaque */
struct fb_mask {
	struct rect area;	/**< in the surface's coordinates */
	uint32_t *had;		/**< before; behind it as many of what is masked
				 * and of the mask on black */
	int step;
	struct fb_mask *outer;
};
static struct fb_mask *fb_masks = NULL;

/* Safety limit; pixels of all that are in each other; source: one as large as
 * the TV's screen of 1920x1080, with small ones in it; larger: a page that has
 * many in each other takes the TV's memory (12 bytes each), smaller: a large
 * one is seen as if it had no mask. fb_masks_refused counts those it bound. */
#define FB_MASK_PIXELS (2 * 1920 * 1080)
static size_t fb_mask_pixels = 0;
static unsigned int fb_masks_refused = 0;

static uint32_t *surface_row(uint8_t *ptr, int linelen, int y);

static nserror framebuffer_plot_mask_start(const struct redraw_context *ctx,
		const struct rect *area)
{
	enum nsfb_format_e format;
	struct fb_mask *mask;
	struct rect r = *area;
	int width, height, linelen, y, w;
	size_t n;
	uint8_t *ptr;

	nsfb_get_geometry(nsfb, &width, &height, &format);
	if (format != NSFB_FMT_XRGB8888)
		return NSERROR_NOT_IMPLEMENTED;
	if (fb_group_depth > 0) {
		const struct fb_group *group = &fb_groups[fb_group_depth - 1];

		r.x0 -= group->tx0;
		r.y0 -= group->ty0;
		r.x1 -= group->tx0;
		r.y1 -= group->ty0;
	}
	if (r.x0 < 0) r.x0 = 0;
	if (r.y0 < 0) r.y0 = 0;
	if (r.x1 > width) r.x1 = width;
	if (r.y1 > height) r.y1 = height;
	w = r.x1 - r.x0;
	if (w <= 0 || r.y1 <= r.y0)
		return NSERROR_INVALID;
	n = (size_t) w * (r.y1 - r.y0);
	if (fb_mask_pixels + n > FB_MASK_PIXELS) {
		if (fb_masks_refused++ == 0)
			NSLOG(netsurf, WARNING, "a mask is too large");
		return NSERROR_NOMEM;
	}
	mask = calloc(1, sizeof(*mask));
	if (mask == NULL)
		return NSERROR_NOMEM;
	mask->had = malloc(n * 3 * sizeof(uint32_t));
	if (mask->had == NULL) {
		free(mask);
		return NSERROR_NOMEM;
	}
	mask->area = r;
	nsfb_get_buffer(nsfb, &ptr, &linelen);
	for (y = r.y0; y < r.y1; y++)
		memcpy(mask->had + (size_t) (y - r.y0) * w,
				surface_row(ptr, linelen, y) + r.x0,
				w * sizeof(uint32_t));
	fb_mask_pixels += n;
	mask->outer = fb_masks;
	fb_masks = mask;
	return NSERROR_OK;
}

/** Keep what is there and go on on black, and the second time on white */
static nserror framebuffer_plot_mask_step(const struct redraw_context *ctx)
{
	struct fb_mask *mask = fb_masks;
	const struct rect *r = &mask->area;
	const int w = r->x1 - r->x0;
	uint32_t *to = mask->had + (size_t) w * (r->y1 - r->y0) * ++mask->step;
	int linelen, y;
	uint8_t *ptr;

	nsfb_get_buffer(nsfb, &ptr, &linelen);
	for (y = r->y0; y < r->y1; y++, to += w) {
		uint32_t *row = surface_row(ptr, linelen, y) + r->x0;

		memcpy(to, row, w * sizeof(uint32_t));
		memset(row, mask->step == 1 ? 0 : 0xff, w * sizeof(uint32_t));
	}
	return NSERROR_OK;
}

static nserror framebuffer_plot_mask_end(const struct redraw_context *ctx)
{
	struct fb_mask *mask = fb_masks;
	const struct rect *r = &mask->area;
	const int w = r->x1 - r->x0;
	const size_t n = (size_t) w * (r->y1 - r->y0);
	const uint32_t *had = mask->had;
	int linelen, x, y;
	uint8_t *ptr;

	nsfb_get_buffer(nsfb, &ptr, &linelen);
	for (y = r->y0; y < r->y1; y++) {
		uint32_t *row = surface_row(ptr, linelen, y) + r->x0;

		for (x = 0; x < w; x++, had++) {
			const uint32_t shown = had[n];
			/* green, which is at the same place in both orders of
			 * bytes; on white less black is what shows through */
			const uint32_t white = (row[x] >> 8) & 0xff;
			const uint32_t black = (had[2 * n] >> 8) & 0xff;
			uint32_t in = 255 - (white > black ? white - black : 0);

			in += in >> 7;
			/* bytes alike, as in fill_blended() */
			row[x] = ((((shown & 0xff00ff) * in + (*had &
					0xff00ff) * (256 - in)) >> 8) &
					0xff00ff) |
				((((shown >> 8) & 0xff00ff) * in + ((*had >>
					8) & 0xff00ff) * (256 - in)) &
					0xff00ff00);
		}
	}
	fb_mask_pixels -= n;
	fb_masks = mask->outer;
	free(mask->had);
	free(mask);
	return NSERROR_OK;
}

/** What was at the corners of a shape before something was plotted in it */
struct fb_round {
	struct round_rect shape;	/**< in the surface's coordinates */
	struct rect corner[4];		/**< of it, within the surface */
	uint32_t *had[4];
	size_t pixels;			/**< of all four */
	struct fb_round *outer;
};
static struct fb_round *fb_rounds = NULL;

/* Safety limit; pixels kept for all shapes within each other; source: two
 * circles as large as the TV's screen of 1920x1080; larger: a page that has
 * many in each other takes the TV's memory (4 bytes each), smaller: the inner
 * ones of such a page stay square. fb_rounds_refused counts those it bound. */
#define FB_ROUND_PIXELS (2 * 1920 * 1080)
static size_t fb_round_pixels = 0;
static unsigned int fb_rounds_refused = 0;

/** Whether a pixel is at an earlier corner of a shape too */
static bool at_earlier_corner(const struct fb_round *round, int corner, int x,
		int y)
{
	while (corner-- > 0) {
		const struct rect *r = &round->corner[corner];

		if (round->had[corner] != NULL && x >= r->x0 && x < r->x1 &&
				y >= r->y0 && y < r->y1)
			return true;
	}
	return false;
}

static uint32_t *surface_row(uint8_t *ptr, int linelen, int y)
{
	return (uint32_t *) (void *) (ptr + y * linelen);
}

/** Plot a row of pixels, each in a colour of its own */
static nserror framebuffer_plot_pixels(const struct redraw_context *ctx,
		int x, int y, const colour *c, int n)
{
	enum nsfb_format_e format;
	nsfb_bbox_t clip;
	uint8_t *ptr;
	uint32_t *row;
	int linelen, i, end;

	nsfb_get_geometry(nsfb, NULL, NULL, &format);
	if (format != NSFB_FMT_XRGB8888)
		return NSERROR_NOT_IMPLEMENTED;
	if (fb_group_depth > 0) {
		x -= fb_groups[fb_group_depth - 1].tx0;
		y -= fb_groups[fb_group_depth - 1].ty0;
	}
	nsfb_plot_get_clip(nsfb, &clip);
	if (y < clip.y0 || y >= clip.y1)
		return NSERROR_OK;
	i = x < clip.x0 ? clip.x0 - x : 0;
	end = x + n > clip.x1 ? clip.x1 - x : n;
	nsfb_get_buffer(nsfb, &ptr, &linelen);
	row = surface_row(ptr, linelen, y);
	for (; i < end; i++) {
		const uint32_t opacity = colour_opacity(c[i]);
		const uint32_t in = opacity + (opacity >> 7);
		const uint8_t bytes[4] = { c[i] >> 16, c[i] >> 8, c[i], 0 };
		uint32_t source, had;

		if (c[i] == NS_TRANSPARENT)
			continue;
		memcpy(&source, bytes, sizeof(source));
		if (in < 256) {		/* as fill_blended() */
			had = row[x + i];
			source = ((((source & 0xff00ff) * in + (had &
					0xff00ff) * (256 - in)) >> 8) &
					0xff00ff) |
				((((source >> 8) & 0xff00ff) * in + ((had >>
					8) & 0xff00ff) * (256 - in)) &
					0xff00ff00);
		}
		row[x + i] = source;
	}
	return NSERROR_OK;
}

/**
 * Start of what is seen only within a shape with rounded corners
 *
 * It is plotted on the surface as it is, and at the end what was at the corners
 * is put back over it.
 */
static nserror framebuffer_plot_round_start(const struct redraw_context *ctx,
		const struct round_rect *shape, const struct rect *clip)
{
	struct rect seen = *clip;
	enum nsfb_format_e format;
	struct fb_round *round;
	int width, height, linelen, i, y;
	size_t width_of_row, pixels;
	uint8_t *ptr;

	nsfb_get_geometry(nsfb, &width, &height, &format);
	if (format != NSFB_FMT_XRGB8888)
		return NSERROR_NOT_IMPLEMENTED;
	round = calloc(1, sizeof(*round));
	if (round == NULL)
		return NSERROR_NOMEM;
	round->shape = *shape;
	if (fb_group_depth > 0) {
		const struct fb_group *group = &fb_groups[fb_group_depth - 1];

		round->shape.edge.x0 -= group->tx0;
		round->shape.edge.y0 -= group->ty0;
		round->shape.edge.x1 -= group->tx0;
		round->shape.edge.y1 -= group->ty0;
		seen.x0 -= group->tx0;
		seen.y0 -= group->ty0;
		seen.x1 -= group->tx0;
		seen.y1 -= group->ty0;
	}
	if (seen.x0 < 0) seen.x0 = 0;
	if (seen.y0 < 0) seen.y0 = 0;
	if (seen.x1 > width) seen.x1 = width;
	if (seen.y1 > height) seen.y1 = height;
	nsfb_get_buffer(nsfb, &ptr, &linelen);
	for (i = 0; i < 4; i++) {
		struct rect *r = &round->corner[i];

		*r = round_rect_corner(&round->shape, i);
		if (r->x0 < seen.x0) r->x0 = seen.x0;
		if (r->y0 < seen.y0) r->y0 = seen.y0;
		if (r->x1 > seen.x1) r->x1 = seen.x1;
		if (r->y1 > seen.y1) r->y1 = seen.y1;
		if (r->x0 >= r->x1 || r->y0 >= r->y1)
			continue;
		pixels = (size_t) (r->x1 - r->x0) * (r->y1 - r->y0);
		if (fb_round_pixels + pixels > FB_ROUND_PIXELS) {
			if (fb_rounds_refused++ == 0)
				NSLOG(netsurf, WARNING,
				      "round corners within others: too many pixels");
			continue;
		}
		width_of_row = (size_t) (r->x1 - r->x0) * sizeof(uint32_t);
		/* one that there is no memory for stays square */
		round->had[i] = malloc(pixels * sizeof(uint32_t));
		if (round->had[i] == NULL)
			continue;
		round->pixels += pixels;
		fb_round_pixels += pixels;
		for (y = r->y0; y < r->y1; y++)
			memcpy(round->had[i] + (y - r->y0) * (r->x1 - r->x0),
					surface_row(ptr, linelen, y) + r->x0,
					width_of_row);
	}
	round->outer = fb_rounds;
	fb_rounds = round;
	return NSERROR_OK;
}

static nserror framebuffer_plot_round_end(const struct redraw_context *ctx)
{
	struct fb_round *round = fb_rounds;
	int linelen, i, x, y;
	uint8_t *ptr;

	if (round == NULL)
		return NSERROR_INVALID;
	nsfb_get_buffer(nsfb, &ptr, &linelen);
	for (i = 0; i < 4; i++) {
		const struct rect *r = &round->corner[i];
		const uint32_t *had = round->had[i];

		if (had == NULL)
			continue;
		for (y = r->y0; y < r->y1; y++) {
			uint32_t *row = surface_row(ptr, linelen, y);

			for (x = r->x0; x < r->x1; x++, had++) {
				uint32_t in, out = 256;

				if (row[x] == *had || at_earlier_corner(round,
						i, x, y))
					continue;
				in = round_rect_coverage(&round->shape, x, y);
				if (in == 256)
					continue;
				out -= in;
				/* bytes alike, as in fill_blended() */
				row[x] = ((((row[x] & 0xff00ff) * in +
						(*had & 0xff00ff) * out) >>
						8) & 0xff00ff) |
					((((row[x] >> 8) & 0xff00ff) * in +
					((*had >> 8) & 0xff00ff) * out) &
					0xff00ff00);
			}
		}
	}
	for (i = 0; i < 4; i++)
		free(round->had[i]);
	fb_round_pixels -= round->pixels;
	fb_rounds = round->outer;
	free(round);
	return NSERROR_OK;
}

/** framebuffer plot operation table */
const struct plotter_table fb_plotters = {
	.clip = framebuffer_plot_clip,
	.arc = framebuffer_plot_arc,
	.disc = framebuffer_plot_disc,
	.line = framebuffer_plot_line,
	.rectangle = framebuffer_plot_rectangle,
	.polygon = framebuffer_plot_polygon,
	.path = framebuffer_plot_path,
	.bitmap = framebuffer_plot_bitmap,
	.text = framebuffer_plot_text,
	.group_opacity_start = framebuffer_plot_group_opacity_start,
	.group_opacity_end = framebuffer_plot_group_opacity_end,
	.group_transform_start = framebuffer_plot_group_transform_start,
	.group_transform_again = framebuffer_plot_group_transform_again,
	.group_transform_end = framebuffer_plot_group_transform_end,
	.pixels = framebuffer_plot_pixels,
	.mask_start = framebuffer_plot_mask_start,
	.mask_step = framebuffer_plot_mask_step,
	.mask_end = framebuffer_plot_mask_end,
	.round_start = framebuffer_plot_round_start,
	.round_end = framebuffer_plot_round_end,
	.option_knockout = true,
};


static bool framebuffer_format_from_bpp(int bpp, enum nsfb_format_e *fmt)
{
	switch (bpp) {
	case 32:
		*fmt = NSFB_FMT_XRGB8888;
		break;

	case 24:
		*fmt = NSFB_FMT_RGB888;
		break;

	case 16:
		*fmt = NSFB_FMT_RGB565;
		break;

	case 8:
		*fmt = NSFB_FMT_I8;
		break;

	case 4:
		*fmt = NSFB_FMT_I4;
		break;

	case 1:
		*fmt = NSFB_FMT_I1;
		break;

	default:
		NSLOG(netsurf, INFO, "Bad bits per pixel (%d)\n", bpp);
		return false;
	}

	return true;
}



nsfb_t *
framebuffer_initialise(const char *fename, int width, int height, int bpp)
{
    enum nsfb_type_e fbtype;
    enum nsfb_format_e fbfmt;

    /* libnsfb takes images as arrays of nsfb_colour_t, 0xAABBGGRR */
    bitmap_set_format(&(bitmap_fmt_t) { .layout = BITMAP_LAYOUT_ABGR8888 });

    /* bpp is a proxy for the framebuffer format */
    if (framebuffer_format_from_bpp(bpp, &fbfmt) == false) {
	return NULL;
    }

    fbtype = nsfb_type_from_name(fename);
    if (fbtype == NSFB_SURFACE_NONE) {
	NSLOG(netsurf, INFO,
              "The %s surface is not available from libnsfb\n", fename);
	return NULL;
    }

    nsfb = nsfb_new(fbtype);
    if (nsfb == NULL) {
	NSLOG(netsurf, INFO, "Unable to create %s fb surface\n", fename);
	return NULL;
    }

    if (nsfb_set_geometry(nsfb, width, height, fbfmt) == -1) {
	NSLOG(netsurf, INFO, "Unable to set surface geometry\n");
	nsfb_free(nsfb);
	return NULL;
    }

    nsfb_cursor_init(nsfb);

    if (nsfb_init(nsfb) == -1) {
	NSLOG(netsurf, INFO, "Unable to initialise nsfb surface\n");
	nsfb_free(nsfb);
	return NULL;
    }

    return nsfb;

}

bool
framebuffer_resize(nsfb_t *nsfb, int width, int height, int bpp)
{
    enum nsfb_format_e fbfmt;

    /* bpp is a proxy for the framebuffer format */
    if (framebuffer_format_from_bpp(bpp, &fbfmt) == false) {
	return false;
    }

    if (nsfb_set_geometry(nsfb, width, height, fbfmt) == -1) {
	NSLOG(netsurf, INFO, "Unable to change surface geometry\n");
	return false;
    }

    return true;

}

void
framebuffer_finalise(void)
{
    nsfb_free(nsfb);
}

/* What was set last: a surface need not draw it */
static const struct fbtk_bitmap *cursor_shown;

/* documented in framebuffer.h */
const struct fbtk_bitmap *framebuffer_get_cursor(void)
{
    return cursor_shown;
}

bool
framebuffer_set_cursor(struct fbtk_bitmap *bm)
{
    cursor_shown = bm;
    return nsfb_cursor_set(nsfb, (nsfb_colour_t *)bm->pixdata, bm->width, bm->height, bm->width, bm->hot_x, bm->hot_y);
}

nsfb_t *framebuffer_set_surface(nsfb_t *new_nsfb)
{
	nsfb_t *old_nsfb;
	old_nsfb = nsfb;
	nsfb = new_nsfb;
	return old_nsfb;
}
