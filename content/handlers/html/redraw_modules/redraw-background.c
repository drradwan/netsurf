/*
 * redraw-background.c — Background rendering
 * Auto-generated from redraw.c refactor.
 */

#include "utils/config.h"
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dom/dom.h>

#include "utils/log.h"
#include "utils/messages.h"
#include "utils/utils.h"
#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "netsurf/content.h"
#include "netsurf/browser_window.h"
#include "netsurf/plotters.h"
#include "netsurf/bitmap.h"
#include "netsurf/layout.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/textsearch.h"
#include "css/utils.h"
#include "desktop/selection.h"
#include "desktop/print.h"
#include "desktop/scrollbar.h"
#include "desktop/textarea.h"
#include "desktop/gui_internal.h"

#include "html/box.h"
#include "html/box_inspect.h"
#include "html/box_manipulate.h"
#include "html/font.h"
#include "html/form_internal.h"
#include "html/private.h"
#include "html/layout.h"
#include "html/object.h"

#include "html/redraw_modules/redraw-background.h"
#include "html/redraw_modules/redraw-gradient.h"

/**
 * Determine if a box has a background that needs drawing
 *
 * \param box  Box to consider
 * \return True if box has a background, false otherwise.
 */
bool html_redraw_box_has_background(struct box *box)
{
	if (box->background != NULL)
		return true;

	if (box->style != NULL) {
		css_color colour;

		css_computed_background_color(box->style, &colour);

		if (nscss_color_is_transparent(colour) == false ||
				html_background_gradients(box->style) != NULL)
			return true;
	}

	return false;
}

/**
 * Find the background box for a box
 *
 * \param box  Box to find background box for
 * \return Pointer to background box, or NULL if there is none
 */
struct box *html_redraw_find_bg_box(struct box *box)
{
	/* Thanks to backwards compatibility, CSS defines the following:
	 *
	 * + If the box is for the root element and it has a background,
	 *   use that (and then process the body box with no special case)
	 * + If the box is for the root element and it has no background,
	 *   then use the background (if any) from the body element as if
	 *   it were specified on the root. Then, when the box for the body
	 *   element is processed, ignore the background.
	 * + For any other box, just use its own styling.
	 */
	if (box->parent == NULL) {
		/* Root box */
		if (html_redraw_box_has_background(box))
			return box;

		/* No background on root box: consider body box, if any */
		if (box->children != NULL) {
			if (html_redraw_box_has_background(box->children))
				return box->children;
		}
	} else if (box->parent != NULL && box->parent->parent == NULL) {
		/* Body box: only render background if root has its own */
		if (html_redraw_box_has_background(box) &&
				html_redraw_box_has_background(box->parent))
			return box;
	} else {
		/* Any other box */
		if (html_redraw_box_has_background(box))
			return box;
	}

	return NULL;
}

/** One side of a background-size: a share of the area's, or a length */
static int background_side(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, css_fixed size, css_unit unit,
		int area)
{
	if (unit == CSS_UNIT_PCT)
		return lroundf(area * FIXTOFLT(size) / 100);
	return lroundf(FIXTOFLT(css_unit_len2device_px(style, unit_len_ctx,
			size, unit)));
}

static void size_of_image(struct hlcache_handle *image,
		const struct box *background, const css_unit_ctx *unit_len_ctx,
		uint8_t type, css_fixed w, css_unit w_unit, css_fixed h,
		css_unit h_unit, int area_width, int area_height, int *width,
		int *height);

/**
 * The size a background image has by background-size (CSS Backgrounds 3, 2.9)
 *
 * \param background   the box whose background it is
 * \param area_width   the size of what it is placed in
 * \param area_height
 * \param width        updated with that of the image
 * \param height
 */
static void background_size(const struct box *background,
		const css_unit_ctx *unit_len_ctx,
		int area_width, int area_height, int *width, int *height)
{
	css_fixed w = 0, h = 0;
	css_unit w_unit = CSS_UNIT_PX, h_unit = CSS_UNIT_PX;
	const uint8_t type = css_computed_background_size(background->style,
			&w, &w_unit, &h, &h_unit);

	size_of_image(background->background, background, unit_len_ctx, type,
			w, w_unit, h, h_unit, area_width, area_height,
			width, height);
}

/** The same for any image, by such a size */
static void size_of_image(struct hlcache_handle *image,
		const struct box *background, const css_unit_ctx *unit_len_ctx,
		uint8_t type, css_fixed w, css_unit w_unit, css_fixed h,
		css_unit h_unit, int area_width, int area_height, int *width,
		int *height)
{
	const int own_width = html_object_width(unit_len_ctx, image);
	const int own_height = html_object_height(unit_len_ctx, image);
	float across, down;

	*width = own_width;
	*height = own_height;
	if (own_width <= 0 || own_height <= 0)
		return;

	switch (type) {
	case CSS_BACKGROUND_SIZE_COVER:
	case CSS_BACKGROUND_SIZE_CONTAIN:
		across = (float) area_width / own_width;
		down = (float) area_height / own_height;
		/* the side that decides is the area's to the pixel */
		if ((across > down) == (type == CSS_BACKGROUND_SIZE_COVER)) {
			*width = area_width;
			*height = lroundf(own_height * across);
		} else {
			*width = lroundf(own_width * down);
			*height = area_height;
		}
		break;

	case CSS_BACKGROUND_SIZE_SET:
		/* below 0 is auto */
		if (w >= 0)
			*width = background_side(background->style,
					unit_len_ctx, w, w_unit, area_width);
		if (h >= 0)
			*height = background_side(background->style,
					unit_len_ctx, h, h_unit, area_height);
		if (w < 0 && h >= 0)
			*width = lroundf((float) own_width * *height /
					own_height);
		else if (h < 0 && w >= 0)
			*height = lroundf((float) own_height * *width /
					own_width);
		break;

	default:
		break;
	}
}

/**
 * Plot background images.
 *
 * The reason for the presence of \a background is the backwards compatibility
 * mess that is backgrounds on &lt;body&gt;. The background will be drawn relative
 * to \a box, using the background information contained within \a background.
 *
 * \param  x	  coordinate of box
 * \param  y	  coordinate of box
 * \param  box	  box to draw background image of
 * \param  scale  scale for redraw
 * \param  clip   current clip rectangle
 * \param  background_colour  current background colour
 * \param  background  box containing background details (usually \a box)
 * \param  unit_len_ctx  Length conversion context
 * \param  ctx      current redraw context
 * \return true if successful, false otherwise
 */

bool html_redraw_background(int x, int y, struct box *box, float scale,
		const struct rect *clip, colour *background_colour,
		struct box *background,
		const css_unit_ctx *unit_len_ctx,
		const struct redraw_context *ctx,
		const html_content *html)
{
	bool repeat_x = false;
	bool repeat_y = false;
	bool plot_colour = true;
	bool plot_content;
	bool clip_to_children = false;
	struct box *clip_box = box;
	int ox = x, oy = y;
	int width, height;
	css_fixed hpos = 0, vpos = 0;
	css_unit hunit = CSS_UNIT_PX, vunit = CSS_UNIT_PX;
	struct box *parent;
	struct rect r = *clip, shown, area = { 0, 0, 0, 0 };
	lwc_string *gradients;
	css_color bgcol;
	plot_style_t pstyle_fill_bg = {
		.fill_type = PLOT_OP_TYPE_SOLID,
		.fill_colour = *background_colour,
	};
	nserror res;

	if (ctx->background_images == false)
		return true;

	gradients = html_background_gradients(background->style);
	plot_content = (background->background != NULL);

	if (plot_content || gradients != NULL) {
		bool bg_fixed = (css_computed_background_attachment(
				background->style) ==
				CSS_BACKGROUND_ATTACHMENT_FIXED);

		if (bg_fixed && html != NULL) {
			/* background-attachment:fixed — position image
			 * relative to the viewport, not the box.
			 * redraw_offset_x/y is the content-to-screen
			 * translation set in html_redraw(). */
			x = html->redraw_offset_x;
			y = html->redraw_offset_y;
			width = html->base.available_width;
			height = html->base.height;
		} else if (!box->parent) {
			/* Root element, special case:
			 * background origin calc. is based on margin box */
			x -= box->margin[LEFT] * scale;
			y -= box->margin[TOP] * scale;
			width = box->margin[LEFT] + box->padding[LEFT] +
					box->width + box->padding[RIGHT] +
					box->margin[RIGHT];
			height = box->margin[TOP] + box->padding[TOP] +
					box->height + box->padding[BOTTOM] +
					box->margin[BOTTOM];
		} else {
			width = box->padding[LEFT] + box->width +
					box->padding[RIGHT];
			height = box->padding[TOP] + box->height +
					box->padding[BOTTOM];
		}
		area.x0 = x;
		area.y0 = y;
		area.x1 = x + ceilf(width * scale);
		area.y1 = y + ceilf(height * scale);
	}

	if (plot_content) {
		/* handle background-repeat */
		switch (css_computed_background_repeat(background->style)) {
		case CSS_BACKGROUND_REPEAT_REPEAT:
			repeat_x = repeat_y = true;
			/* optimisation: only plot the colour if
			 * bitmap is not opaque */
			plot_colour = !content_get_opaque(background->background);
			break;

		case CSS_BACKGROUND_REPEAT_REPEAT_X:
			repeat_x = true;
			break;

		case CSS_BACKGROUND_REPEAT_REPEAT_Y:
			repeat_y = true;
			break;

		case CSS_BACKGROUND_REPEAT_NO_REPEAT:
			break;

		default:
			break;
		}

		/* handle background-position */
		int bg_width, bg_height;

		background_size(background, unit_len_ctx, width, height,
				&bg_width, &bg_height);
		css_computed_background_position(background->style,
				&hpos, &hunit, &vpos, &vunit);
		if (hunit == CSS_UNIT_PCT) {
			x += (width - bg_width) *
				scale * FIXTOFLT(hpos) / 100.;
		} else {
			x += (int) (FIXTOFLT(css_unit_len2device_px(
					background->style, unit_len_ctx,
					hpos, hunit)) * scale);
		}
		if (vunit == CSS_UNIT_PCT) {
			y += (height - bg_height) *
				scale * FIXTOFLT(vpos) / 100.;
		} else {
			y += (int) (FIXTOFLT(css_unit_len2device_px(
					background->style, unit_len_ctx,
					vpos, vunit)) * scale);
		}

		/* from here on those of the image */
		width = bg_width;
		height = bg_height;
		if (width <= 0 || height <= 0) {
			plot_content = false;
			plot_colour = true;	/* it covers nothing */
		}
	}

	/* special case for table rows as their background needs
	 * to be clipped to all the cells */
	if (box->type == BOX_TABLE_ROW) {
		css_fixed h = 0, v = 0;
		css_unit hu = CSS_UNIT_PX, vu = CSS_UNIT_PX;

		for (parent = box->parent;
			((parent) && (parent->type != BOX_TABLE));
				parent = parent->parent);
		assert(parent && (parent->style));

		css_computed_border_spacing(parent->style, &h, &hu, &v, &vu);

		clip_to_children = (h > 0) || (v > 0);

		if (clip_to_children)
			clip_box = box->children;
	}

	for (; clip_box; clip_box = clip_box->next) {
		/* clip to child boxes if needed */
		if (clip_to_children) {
			assert(clip_box->type == BOX_TABLE_CELL);

			/* update clip.* to the child cell */
			r.x0 = ox + (clip_box->x * scale);
			r.y0 = oy + (clip_box->y * scale);
			r.x1 = r.x0 + (clip_box->padding[LEFT] +
					clip_box->width +
					clip_box->padding[RIGHT]) * scale;
			r.y1 = r.y0 + (clip_box->padding[TOP] +
					clip_box->height +
					clip_box->padding[BOTTOM]) * scale;

			if (r.x0 < clip->x0) r.x0 = clip->x0;
			if (r.y0 < clip->y0) r.y0 = clip->y0;
			if (r.x1 > clip->x1) r.x1 = clip->x1;
			if (r.y1 > clip->y1) r.y1 = clip->y1;

			css_computed_background_color(clip_box->style, &bgcol);

			/* <td> attributes override <tr> */
			/* if the background content is opaque there
			 * is no need to plot underneath it.
			 */
			if ((r.x0 >= r.x1) ||
			    (r.y0 >= r.y1) ||
			    (bgcol >> 24) == 0xff ||
			    ((clip_box->background != NULL) &&
			     content_get_opaque(clip_box->background)))
				continue;
		}

		/* plot the background colour */
		css_computed_background_color(background->style, &bgcol);

		if (nscss_color_is_transparent(bgcol) == false) {
			*background_colour = nscss_color_to_ns(bgcol);
			pstyle_fill_bg.fill_colour = *background_colour;
			/* That of the page is in what the page is cleared to:
			 * once is enough if it is not opaque */
			if (plot_colour && (box->parent != NULL ||
					(bgcol >> 24) == 0xff)) {
				res = ctx->plot->rectangle(ctx, &pstyle_fill_bg, &r);
				if (res != NSERROR_OK) {
					return false;
				}
			}
		}
		shown = r;
		if (gradients != NULL && html_redraw_gradients(gradients,
				background->style, unit_len_ctx, &area, &shown,
				scale, false, ctx) == false)
			return false;
		/* and plot the image */
		if (plot_content) {
			/* ensure clip area only as large as required */
			if (!repeat_x) {
				if (r.x0 < x)
					r.x0 = x;
				if (r.x1 > x + width * scale)
					r.x1 = x + width * scale;
			}
			if (!repeat_y) {
				if (r.y0 < y)
					r.y0 = y;
				if (r.y1 > y + height * scale)
					r.y1 = y + height * scale;
			}
			/* valid clipping rectangles only */
			if ((r.x0 < r.x1) && (r.y0 < r.y1)) {
				struct content_redraw_data bg_data;

				res = ctx->plot->clip(ctx, &r);
				if (res != NSERROR_OK) {
					return false;
				}

				bg_data.x = x;
				bg_data.y = y;
				bg_data.width = ceilf(width * scale);
				bg_data.height = ceilf(height * scale);
				bg_data.background_colour = *background_colour;
				bg_data.scale = scale;
				bg_data.repeat_x = repeat_x;
				bg_data.repeat_y = repeat_y;

				/* We just continue if redraw fails */
				content_redraw(background->background,
						&bg_data, &r, ctx);
			}
		}

		if (gradients != NULL) {
			if (ctx->plot->clip(ctx, &shown) != NSERROR_OK ||
					html_redraw_gradients(gradients,
					background->style, unit_len_ctx, &area,
					&shown, scale, true, ctx) == false)
				return false;
		}

		/* only <tr> rows being clipped to child boxes loop */
		if (!clip_to_children)
			return true;
	}
	return true;
}

/**
 * Plot an inline's background and/or background image.
 *
 * \param  x	  coordinate of box
 * \param  y	  coordinate of box
 * \param  box	  BOX_INLINE which created the background
 * \param  scale  scale for redraw
 * \param  clip	  coordinates of clip rectangle
 * \param  b	  coordinates of border edge rectangle
 * \param  first  true if this is the first rectangle associated with the inline
 * \param  last   true if this is the last rectangle associated with the inline
 * \param  background_colour  updated to current background colour if plotted
 * \param  unit_len_ctx  Length conversion context
 * \param  ctx      current redraw context
 * \return true if successful, false otherwise
 */

bool html_redraw_inline_background(int x, int y, struct box *box,
		float scale, const struct rect *clip, struct rect b,
		bool first, bool last, colour *background_colour,
		const css_unit_ctx *unit_len_ctx,
		const html_content *html,
		const struct redraw_context *ctx)
{
	struct rect r = *clip;
	lwc_string *gradients = html_background_gradients(box->style);
	int width = 0, height = 0;	/* those of the image */
	bool repeat_x = false;
	bool repeat_y = false;
	bool plot_colour = true;
	bool plot_content;
	css_fixed hpos = 0, vpos = 0;
	css_unit hunit = CSS_UNIT_PX, vunit = CSS_UNIT_PX;
	css_color bgcol;
	plot_style_t pstyle_fill_bg = {
		.fill_type = PLOT_OP_TYPE_SOLID,
		.fill_colour = *background_colour,
	};
	nserror res;

	plot_content = (box->background != NULL);

	/* background-attachment:fixed — position relative to viewport */
	if (html != NULL) {
		bool bg_fixed = (css_computed_background_attachment(box->style) ==
				CSS_BACKGROUND_ATTACHMENT_FIXED);
		if (bg_fixed) {
			x = html->redraw_offset_x;
			y = html->redraw_offset_y;
		}
	}

	if (html_redraw_printing && nsoption_bool(remove_backgrounds))
		return true;

	if (plot_content) {
		/* handle background-repeat */
		switch (css_computed_background_repeat(box->style)) {
		case CSS_BACKGROUND_REPEAT_REPEAT:
			repeat_x = repeat_y = true;
			/* optimisation: only plot the colour if
			 * bitmap is not opaque
			 */
			plot_colour = !content_get_opaque(box->background);
			break;

		case CSS_BACKGROUND_REPEAT_REPEAT_X:
			repeat_x = true;
			break;

		case CSS_BACKGROUND_REPEAT_REPEAT_Y:
			repeat_y = true;
			break;

		case CSS_BACKGROUND_REPEAT_NO_REPEAT:
			break;

		default:
			break;
		}

		/* handle background-position */
		background_size(box, unit_len_ctx, (b.x1 - b.x0) / scale,
				(b.y1 - b.y0) / scale, &width, &height);
		css_computed_background_position(box->style,
				&hpos, &hunit, &vpos, &vunit);
		if (hunit == CSS_UNIT_PCT) {
			x += (b.x1 - b.x0 - width * scale) *
					FIXTOFLT(hpos) / 100.;

			if (!repeat_x && ((hpos < 2 && !first) ||
					(hpos > 98 && !last))){
				plot_content = false;
			}
		} else {
			x += (int) (FIXTOFLT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					hpos, hunit)) * scale);
		}

		if (vunit == CSS_UNIT_PCT) {
			y += (b.y1 - b.y0 - height * scale) *
					FIXTOFLT(vpos) / 100.;
		} else {
			y += (int) (FIXTOFLT(css_unit_len2device_px(
					box->style, unit_len_ctx,
					vpos, vunit)) * scale);
		}

		if (width <= 0 || height <= 0) {
			plot_content = false;
			plot_colour = true;	/* it covers nothing */
		}
	}

	/* plot the background colour */
	css_computed_background_color(box->style, &bgcol);

	if (nscss_color_is_transparent(bgcol) == false) {
		*background_colour = nscss_color_to_ns(bgcol);
		pstyle_fill_bg.fill_colour = *background_colour;

		if (plot_colour) {
			res = ctx->plot->rectangle(ctx, &pstyle_fill_bg, &r);
			if (res != NSERROR_OK) {
				return false;
			}
		}
	}
	if (gradients != NULL && html_redraw_gradients(gradients, box->style,
			unit_len_ctx, &b, clip, scale, false, ctx) == false)
		return false;
	/* and plot the image */
	if (plot_content) {
		if (!repeat_x) {
			if (r.x0 < x)
				r.x0 = x;
			if (r.x1 > x + width * scale)
				r.x1 = x + width * scale;
		}
		if (!repeat_y) {
			if (r.y0 < y)
				r.y0 = y;
			if (r.y1 > y + height * scale)
				r.y1 = y + height * scale;
		}
		/* valid clipping rectangles only */
		if ((r.x0 < r.x1) && (r.y0 < r.y1)) {
			struct content_redraw_data bg_data;

			res = ctx->plot->clip(ctx, &r);
			if (res != NSERROR_OK) {
				return false;
			}

			bg_data.x = x;
			bg_data.y = y;
			bg_data.width = ceilf(width * scale);
			bg_data.height = ceilf(height * scale);
			bg_data.background_colour = *background_colour;
			bg_data.scale = scale;
			bg_data.repeat_x = repeat_x;
			bg_data.repeat_y = repeat_y;

			/* We just continue if redraw fails */
			content_redraw(box->background, &bg_data, &r, ctx);
		}
	}
	if (gradients != NULL && (ctx->plot->clip(ctx, clip) != NSERROR_OK ||
			html_redraw_gradients(gradients, box->style,
			unit_len_ctx, &b, clip, scale, true, ctx) == false))
		return false;

	return true;
}


/* exported function documented in redraw-background.h */
bool html_has_mask(const struct box *box)
{
	lwc_string *image = NULL;

	/** \todo gradients as masks */
	return css_computed_mask_image(box->style, &image) ==
			CSS_BACKGROUND_IMAGE_IMAGE && image != NULL &&
			css_is_gradient(image) == false;
}

/* exported function documented in redraw-background.h */
bool html_redraw_mask(const struct box *box, const struct rect *edge,
		const struct rect *clip, float scale,
		const css_unit_ctx *unit_len_ctx,
		const struct redraw_context *ctx)
{
	const uint8_t repeat = css_computed_mask_repeat(box->style);
	const int area_width = lroundf((edge->x1 - edge->x0) / scale);
	const int area_height = lroundf((edge->y1 - edge->y0) / scale);
	struct content_redraw_data data;
	struct rect r = { max(clip->x0, edge->x0), max(clip->y0, edge->y0),
			min(clip->x1, edge->x1), min(clip->y1, edge->y1) };
	css_fixed w = 0, h = 0, across = 0, down = 0;
	css_unit w_unit = CSS_UNIT_PX, h_unit = CSS_UNIT_PX;
	uint8_t type;
	int width, height, x, y;

	if (box->mask == NULL)
		return true;	/* nothing of it is seen */
	type = css_computed_mask_size(box->style, &w, &w_unit, &h, &h_unit);
	size_of_image(box->mask, box, unit_len_ctx, type, w, w_unit, h, h_unit,
			area_width, area_height, &width, &height);
	if (width <= 0 || height <= 0)
		return true;
	css_computed_mask_position(box->style, &across, &w_unit, &down,
			&h_unit);
	x = w_unit == CSS_UNIT_PCT ? (area_width - width) * FIXTOFLT(across) /
			100 : FIXTOFLT(css_unit_len2device_px(box->style,
			unit_len_ctx, across, w_unit));
	y = h_unit == CSS_UNIT_PCT ? (area_height - height) * FIXTOFLT(down) /
			100 : FIXTOFLT(css_unit_len2device_px(box->style,
			unit_len_ctx, down, h_unit));

	data.x = edge->x0 + (int) (x * scale);
	data.y = edge->y0 + (int) (y * scale);
	data.width = ceilf(width * scale);
	data.height = ceilf(height * scale);
	data.background_colour = 0;
	data.scale = scale;
	data.repeat_x = repeat == CSS_BACKGROUND_REPEAT_REPEAT ||
			repeat == CSS_BACKGROUND_REPEAT_REPEAT_X;
	data.repeat_y = repeat == CSS_BACKGROUND_REPEAT_REPEAT ||
			repeat == CSS_BACKGROUND_REPEAT_REPEAT_Y;
	if (data.repeat_x == false) {
		r.x0 = max(r.x0, data.x);
		r.x1 = min(r.x1, data.x + data.width);
	}
	if (data.repeat_y == false) {
		r.y0 = max(r.y0, data.y);
		r.y1 = min(r.y1, data.y + data.height);
	}
	if (r.x0 >= r.x1 || r.y0 >= r.y1)
		return true;
	if (ctx->plot->clip(ctx, &r) != NSERROR_OK)
		return false;
	content_redraw(box->mask, &data, &r, ctx);
	return true;
}
