/*
 * Copyright 2004 James Bursa <bursa@users.sourceforge.net>
 * Copyright 2004 Richard Wilson <not_ginger_matt@hotmail.com>
 * Copyright 2008 Daniel Silverstone <dsilvers@netsurf-browser.org>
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

#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <png.h>

#include "netsurf/inttypes.h"
#include "utils/utils.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "desktop/bitmap.h"

#include "image/early.h"
#include "image/image_cache.h"
#include "image/png.h"

/* accommodate for old versions of libpng (beware security holes!) */

#ifndef png_jmpbuf
#warning you have an antique libpng
#define png_jmpbuf(png_ptr) ((png_ptr)->jmpbuf)
#endif

#if PNG_LIBPNG_VER < 10209
#define png_set_expand_gray_1_2_4_to_8(png) png_set_gray_1_2_4_to_8(png)
#endif

typedef struct nspng_content {
	struct content base; /**< base content type */

	bool no_process_data; /**< Do not continue to process data as it arrives */
	png_structp png;
	png_infop info;
	int interlace;
	struct bitmap *bitmap;	/**< Created NetSurf bitmap */
	size_t rowstride, bpp; /**< Bitmap rowstride and bpp */
	size_t rowbytes; /**< Number of bytes per row */
	bool declined; /**< It is not decoded as it comes, unless it is seen */
	bool seen; /**< It was drawn before all of it came */
	size_t delivered; /**< How much came to nspng_process_data() */
	struct image_early early;
} nspng_content;

/* What a pixel of each pass stands for until the later ones come (PNG 8.2) */
static const unsigned int interlace_width[7] = {8, 4, 4, 2, 2, 1, 1};
static const unsigned int interlace_height[7] = {8, 8, 4, 4, 2, 2, 1};

static unsigned int interlace_start[8] = {0, 16, 0, 8, 0, 4, 0};
static unsigned int interlace_step[8] = {28, 28, 12, 12, 4, 4, 0};
static unsigned int interlace_row_start[8] = {0, 0, 4, 0, 2, 0, 1};
static unsigned int interlace_row_step[8] = {8, 8, 8, 4, 4, 2, 2};

/** Callbak error numbers*/
enum nspng_cberr {
	CBERR_NONE = 0, /* no error */
	CBERR_LIBPNG, /* error from png library */
	CBERR_NOPRE, /* no pre-conversion performed */
}; 

/**
 * nspng_warning -- callback for libpng warnings
 */
static void nspng_warning(png_structp png_ptr, png_const_charp warning_message)
{
	NSLOG(netsurf, INFO, "%s", warning_message);
}

/**
 * nspng_error -- callback for libpng errors
 */
static void nspng_error(png_structp png_ptr, png_const_charp error_message)
{
	NSLOG(netsurf, INFO, "%s", error_message);
	longjmp(png_jmpbuf(png_ptr), CBERR_LIBPNG);
}

static void nspng_setup_transforms(png_structp png_ptr, png_infop info_ptr)
{
	int bit_depth, color_type, intent;
	double gamma;

	bit_depth = png_get_bit_depth(png_ptr, info_ptr);
	color_type = png_get_color_type(png_ptr, info_ptr);

	/* Set up our transformations */
	if (color_type == PNG_COLOR_TYPE_PALETTE) {
		png_set_palette_to_rgb(png_ptr);
	}

	if ((color_type == PNG_COLOR_TYPE_GRAY) && (bit_depth < 8)) {
		png_set_expand_gray_1_2_4_to_8(png_ptr);
	}

	if (png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
		png_set_tRNS_to_alpha(png_ptr);
		NSLOG(netsurf, INFO, "PNG_TRNS_DEBUG: tRNS found, calling tRNS_to_alpha ct=%d bd=%d", color_type, bit_depth);
	}

	if (bit_depth == 16) {
		png_set_strip_16(png_ptr);
	}

	if (color_type == PNG_COLOR_TYPE_GRAY ||
	    color_type == PNG_COLOR_TYPE_GRAY_ALPHA) {
		png_set_gray_to_rgb(png_ptr);
	}

	switch (bitmap_fmt.layout) {
	case BITMAP_LAYOUT_B8G8R8A8: /* Fall through. */
	case BITMAP_LAYOUT_A8B8G8R8:
		png_set_bgr(png_ptr);
		break;
	default:
		/* RGB is the default. */
		break;
	}

	if (!(color_type & PNG_COLOR_MASK_ALPHA) &&
	    !png_get_valid(png_ptr, info_ptr, PNG_INFO_tRNS)) {
		/* No alpha and no tRNS transparency: add opaque filler.
		 * Do NOT add a filler when tRNS is present — png_set_tRNS_to_alpha
		 * (above) will expand tRNS to a real alpha channel.  Adding an
		 * 0xFF filler on top would overwrite those alpha values and make
		 * tRNS-transparent pixels appear fully opaque. */
		switch (bitmap_fmt.layout) {
		case BITMAP_LAYOUT_A8R8G8B8: /* Fall through. */
		case BITMAP_LAYOUT_A8B8G8R8:
			png_set_filler(png_ptr, 0xff, PNG_FILLER_BEFORE);
			break;

		default:
			png_set_filler(png_ptr, 0xff, PNG_FILLER_AFTER);
			break;
		}
	} else {
		switch (bitmap_fmt.layout) {
		case BITMAP_LAYOUT_A8R8G8B8: /* Fall through. */
		case BITMAP_LAYOUT_A8B8G8R8:
			png_set_swap_alpha(png_ptr);
			break;
		default:
			/* Alpha as final component is the default. */
			break;
		}
	}

	/* gamma correction - we use 2.2 as our screen gamma
	 * this appears to be correct (at least in respect to !Browse)
	 * see http://www.w3.org/Graphics/PNG/all_seven.html for a test case
	 */
	if (png_get_sRGB(png_ptr, info_ptr, &intent)) {
		png_set_gamma(png_ptr, 2.2, 0.45455);
	} else {
		if (png_get_gAMA(png_ptr, info_ptr, &gamma)) {
			png_set_gamma(png_ptr, 2.2, gamma);
		} else {
			png_set_gamma(png_ptr, 2.2, 0.45455);
		}
	}

	png_read_update_info(png_ptr, info_ptr);
}

/**
 * info_callback -- PNG header has been completely received, prepare to process
 * image data
 */
static void info_callback(png_structp png_s, png_infop info)
{
	int interlace;
	png_uint_32 width, height;
	nspng_content *png_c = png_get_progressive_ptr(png_s);

	width = png_get_image_width(png_s, info);
	height = png_get_image_height(png_s, info);
	interlace = png_get_interlace_type(png_s, info);

	png_c->base.width = width;
	png_c->base.height = height;
	if (png_c->seen == false)	/* or it was here before */
		png_c->base.size += width * height * 4;

	/* see if progressive-conversion should continue */
	if (png_c->seen == false &&
			image_cache_speculate((struct content *)png_c) == false) {
		png_c->declined = true;
		longjmp(png_jmpbuf(png_s), CBERR_NOPRE);
	}

	/* Claim the required memory for the converted PNG; a damaged one does
	 * not write to all of it */
	png_c->bitmap = guit->bitmap->create(width, height, BITMAP_CLEAR);
	if (png_c->bitmap == NULL) {
		/* Failed to create bitmap skip pre-conversion */
		longjmp(png_jmpbuf(png_s), CBERR_NOPRE);
	}

	png_c->rowstride = guit->bitmap->get_rowstride(png_c->bitmap);
	png_c->bpp = sizeof(uint32_t);

	nspng_setup_transforms(png_s, info);

	png_c->rowbytes = png_get_rowbytes(png_s, info);
	png_c->interlace = (interlace == PNG_INTERLACE_ADAM7);

	NSLOG(netsurf, INFO, "size %li * %li, rowbytes %"PRIsizet,
	      (unsigned long)width, (unsigned long)height, png_c->rowbytes);
}

/**
 * Have the pixels of a pass stand for those near them, which come later
 *
 * Every one of these is written again, or it did not come.
 *
 * \param row    the row in the bitmap that has them, which is row_num
 * \param start  where the first is in it, in bytes
 */
static void fill_blocks(nspng_content *png_c, unsigned char *row,
		png_uint_32 row_num, unsigned int start, int pass)
{
	const unsigned int across = interlace_width[pass];
	const png_uint_32 width = png_c->base.width;
	png_uint_32 x, down = interlace_height[pass];
	/* the pixels of a pass are a block apart, or two */
	const unsigned int step = (interlace_step[pass] + 4) / 4;
	uint32_t *pixels = (uint32_t *) (void *) row;
	unsigned int i;

	if (across > 1) {
		for (x = start / 4; x < width; x += step)
			for (i = 1; i < across && x + i < width; i++)
				pixels[x + i] = pixels[x];
	}
	if (down > png_c->base.height - row_num)
		down = png_c->base.height - row_num;
	for (i = 1; i < down; i++) {
		uint32_t *below = (uint32_t *) (void *)
				(row + i * png_c->rowstride);

		for (x = start / 4; x < width; x += step)
			memcpy(below + x, pixels + x, min(across, width - x) *
					sizeof(*pixels));
	}
}

static void row_callback(png_structp png_s, png_bytep new_row,
			 png_uint_32 row_num, int pass)
{
	nspng_content *png_c = png_get_progressive_ptr(png_s);
	unsigned long rowbytes = png_c->rowbytes;
	unsigned char *buffer, *row;

	/* Give up if there's no bitmap */
	if (png_c->bitmap == NULL)
		return;

	/* Abort if we've not got any data */
	if (new_row == NULL)
		return;

	/* Get bitmap buffer */
	buffer = guit->bitmap->get_buffer(png_c->bitmap);
	if (buffer == NULL) {
		/* No buffer, bail out */
		longjmp(png_jmpbuf(png_s), 1);
	}

	/* Calculate address of row start */
	row = buffer + (png_c->rowstride * row_num);

	/* Handle interlaced sprites using the Adam7 algorithm */
	if (png_c->interlace) {
		unsigned long dst_off;
		unsigned long src_off = 0;
		unsigned int start, step;

		start = interlace_start[pass];
		step = interlace_step[pass];
		row_num = interlace_row_start[pass] +
			interlace_row_step[pass] * row_num;

		/* Copy the data to our current row taking interlacing
		 * into consideration */
		row = buffer + (png_c->rowstride * row_num);

		for (dst_off = start; dst_off < rowbytes; dst_off += step) {
			row[dst_off++] = new_row[src_off++];
			row[dst_off++] = new_row[src_off++];
			row[dst_off++] = new_row[src_off++];
			row[dst_off++] = new_row[src_off++];
		}
		fill_blocks(png_c, row, row_num, start, pass);
	} else {
		/* Do a fast memcpy of the row data */
		memcpy(row, new_row, rowbytes);
	}
}


static void end_callback(png_structp png_s, png_infop info)
{
}

static nserror nspng_create_png_data(nspng_content *png_c)
{
	png_c->bitmap = NULL;

	png_c->png = png_create_read_struct(PNG_LIBPNG_VER_STRING, 0, 0, 0);
	if (png_c->png == NULL) {
		return NSERROR_NOMEM;
	}

	png_set_error_fn(png_c->png, NULL, nspng_error, nspng_warning);

	png_c->info = png_create_info_struct(png_c->png);
	if (png_c->info == NULL) {
		png_destroy_read_struct(&png_c->png, &png_c->info, 0);
		return NSERROR_NOMEM;
	}

	if (setjmp(png_jmpbuf(png_c->png))) {
		png_destroy_read_struct(&png_c->png, &png_c->info, 0);
		NSLOG(netsurf, INFO, "Failed to set callbacks");
		png_c->png = NULL;
		png_c->info = NULL;
		return NSERROR_NOMEM;
	}

	png_set_progressive_read_fn(png_c->png, png_c,
			info_callback, row_callback, end_callback);

	return NSERROR_OK;
}

static nserror
nspng_create(const content_handler *handler,
	     lwc_string *imime_type,
	     const struct http_parameter *params,
	     struct llcache_handle *llcache,
	     const char *fallback_charset,
	     bool quirks,
	     struct content **c)
{
	nspng_content *png_c;
	nserror error;

	png_c = calloc(1, sizeof(nspng_content));
	if (png_c == NULL)
		return NSERROR_NOMEM;

	error = content__init(&png_c->base, 
			      handler, 
			      imime_type, 
			      params,
			      llcache, 
			      fallback_charset, 
			      quirks);
	if (error != NSERROR_OK) {
		free(png_c);
		return error;
	}

	error = nspng_create_png_data(png_c);
	if (error != NSERROR_OK) {
		free(png_c);
		return error;
	}

	*c = (struct content *)png_c;

	return NSERROR_OK;
}


static bool nspng_decode(struct content *c, const char *data,
			 unsigned int size)
{
	nspng_content *png_c = (nspng_content *)c;
	volatile bool ret = true;

	if (png_c->no_process_data) {
		return ret;
	}

	switch (setjmp(png_jmpbuf(png_c->png))) {
	case CBERR_NONE: /* direct return */	
		png_process_data(png_c->png, png_c->info, (uint8_t *)data, size);
		break;

	case CBERR_NOPRE: /* not going to progressive convert */
		png_c->no_process_data = true;
		break;

	default: /* fatal error from library processing png */
		if (png_c->bitmap != NULL) {
			/* A bitmap managed to get created so
			 * operation is past header and possibly some
			 * conversion happened before faliure. 
			 *
			 * In this case keep the partial
			 * conversion. This is usually seen if a png
			 * has been truncated (often jsut lost its
			 * last byte and hence end of image marker)
			 */
			png_c->no_process_data = true;
		} else {
			/* not managed to progress past header, clean
			 * up png conversion and signal the content
			 * error 
			 */
			NSLOG(netsurf, INFO,
			      "Fatal PNG error during header, error content");

			png_destroy_read_struct(&png_c->png, &png_c->info, 0);
			png_c->png = NULL;
			png_c->info = NULL;

			content_broadcast_error(c, NSERROR_PNG_ERROR, NULL);

			ret = false;

		}
		break;
	}

	return ret;
}

static bool nspng_process_data(struct content *c, const char *data,
			       unsigned int size)
{
	nspng_content *png_c = (nspng_content *)c;

	if (nspng_decode(c, data, size) == false)
		return false;
	png_c->delivered += size;
	if (png_c->bitmap != NULL)
		guit->bitmap->modified(png_c->bitmap);
	image_early_arrived(c, &png_c->early);
	return true;
}

/** What has come of an image that is still loading */
static struct bitmap *nspng_so_far(struct content *c)
{
	nspng_content *png_c = (nspng_content *)c;
	const uint8_t *data;
	size_t size;

	if (png_c->bitmap == NULL && png_c->declined) {
		/* Now that it is seen it is decoded as it comes after all,
		 * from its beginning */
		png_c->declined = false;
		png_c->seen = true;
		png_destroy_read_struct(&png_c->png, &png_c->info, 0);
		if (nspng_create_png_data(png_c) != NSERROR_OK)
			return NULL;
		png_c->no_process_data = false;
		data = content__get_source_data(c, &size);
		/* There may be more, of which this has yet to be told */
		if (data != NULL)
			nspng_decode(c, (const char *) data,
					min(size, png_c->delivered));
	}
	return png_c->bitmap;
}

static bool nspng_redraw(struct content *c, struct content_redraw_data *data,
			 const struct rect *clip,
			 const struct redraw_context *ctx)
{
	nspng_content *png_c = (nspng_content *)c;

	if (c->status == CONTENT_STATUS_LOADING)
		return image_early_redraw(c, &png_c->early, nspng_so_far, data,
				clip, ctx);
	return image_cache_redraw(c, data, clip, ctx);
}

/** Say what a bitmap is that is decoded as far as it will be */
static void nspng_finish(struct bitmap *bitmap)
{
	bool opaque = bitmap_test_opaque(bitmap);

	guit->bitmap->set_opaque(bitmap, opaque);
	bitmap_format_to_client(bitmap, &(bitmap_fmt_t) {
		.layout = bitmap_fmt.layout,
		.pma = opaque ? bitmap_fmt.pma : false,
	});
	guit->bitmap->modified(bitmap);
}

/** PNG content to bitmap conversion.
 *
 * This routine generates a bitmap object from a PNG image content, by the same
 * decoder as while it loads: one that is cut off looks as it did then
 */
static struct bitmap *
png_cache_convert(struct content *c)
{
	nspng_content *once;
	struct bitmap *bitmap;
	const uint8_t *data;
	size_t size;

	data = content__get_source_data(c, &size);
	if (data == NULL || size <= 8)
		return NULL;
	once = calloc(1, sizeof(*once));
	if (once == NULL)
		return NULL;
	once->seen = true;
	if (nspng_create_png_data(once) != NSERROR_OK) {
		free(once);
		return NULL;
	}
	if (setjmp(png_jmpbuf(once->png)) == CBERR_NONE)
		png_process_data(once->png, once->info, (uint8_t *) data, size);
	/* else it is damaged: what there is */
	png_destroy_read_struct(&once->png, &once->info, 0);
	bitmap = once->bitmap;
	free(once);
	if (bitmap != NULL)
		nspng_finish(bitmap);
	return bitmap;
}

static bool nspng_convert(struct content *c)
{
	nspng_content *png_c = (nspng_content *) c;
	char *title;

	image_early_stop(c);
	/* clean up png structures */
	if (png_c->png != NULL)
		png_destroy_read_struct(&png_c->png, &png_c->info, 0);

	/* set title text */
	title = messages_get_buff("PNGTitle",
			nsurl_access_leaf(llcache_handle_get_url(c->llcache)),
			c->width, c->height);
	if (title != NULL) {
		content__set_title(c, title);
		free(title);
	}

	if (png_c->bitmap != NULL)
		nspng_finish(png_c->bitmap);

	image_cache_add(c, png_c->bitmap, png_cache_convert);

	content_set_ready(c);
	content_set_done(c);
	content_set_status(c, "");

	return true;
}


static nserror nspng_clone(const struct content *old_c, struct content **new_c)
{
	nspng_content *clone_png_c;
	nserror error;
	const uint8_t *data;
	size_t size;

	clone_png_c = calloc(1, sizeof(nspng_content));
	if (clone_png_c == NULL)
		return NSERROR_NOMEM;

	error = content__clone(old_c, &clone_png_c->base);
	if (error != NSERROR_OK) {
		content_destroy(&clone_png_c->base);
		return error;
	}

	/* Simply replay create/process/convert */
	error = nspng_create_png_data(clone_png_c);
	if (error != NSERROR_OK) {
		content_destroy(&clone_png_c->base);
		return error;
	}

	data = content__get_source_data(&clone_png_c->base, &size);
	if (size > 0) {
		if (nspng_process_data(&clone_png_c->base, (const char *)data, size) == false) {
			content_destroy(&clone_png_c->base);
			return NSERROR_NOMEM;
		}
	}

	if ((old_c->status == CONTENT_STATUS_READY) ||
	    (old_c->status == CONTENT_STATUS_DONE)) {
		if (nspng_convert(&clone_png_c->base) == false) {
			content_destroy(&clone_png_c->base);
			return NSERROR_CLONE_FAILED;
		}
	}

	*new_c = (struct content *)clone_png_c;

	return NSERROR_OK;
}

static void nspng_destroy(struct content *c)
{
	nspng_content *png_c = (nspng_content *)c;

	image_early_stop(c);
	/* One that never came whole has these still; the cache has the bitmap
	 * of others */
	if (png_c->png != NULL) {
		png_destroy_read_struct(&png_c->png, &png_c->info, 0);
		if (png_c->bitmap != NULL)
			guit->bitmap->destroy(png_c->bitmap);
		png_c->bitmap = NULL;
	}
	image_cache_destroy(c);
}

static const content_handler nspng_content_handler = {
	.create = nspng_create,
	.process_data = nspng_process_data,
	.data_complete = nspng_convert,
	.clone = nspng_clone,
	.destroy = nspng_destroy,
	.redraw = nspng_redraw,
	.get_internal = image_cache_get_internal,
	.type = image_cache_content_type,
	.is_opaque = image_cache_is_opaque,
	.no_share = false,
};

static const char *nspng_types[] = {
	"image/png",
	"image/x-png"
};

CONTENT_FACTORY_REGISTER_TYPES(nspng, nspng_types, nspng_content_handler);
