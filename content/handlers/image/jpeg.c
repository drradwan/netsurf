/*
 * Copyright 2004 James Bursa <bursa@users.sourceforge.net>
 * Copyright 2004 John M Bell <jmb202@ecs.soton.ac.uk>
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
 * implementation of content handling for image/jpeg
 *
 * This implementation uses the IJG JPEG library.
 */

#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <setjmp.h>

#include "utils/utils.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "desktop/bitmap.h"

#include "image/early.h"
#include "image/image_cache.h"

#define JPEG_INTERNAL_OPTIONS
#include "jpeglib.h"
#include "jpeg.h"

/** absolute minimum size of a jpeg below which it is not even worth
 * trying to read header data
 */
#define MIN_JPEG_SIZE 20

#ifndef LIBJPEG_TURBO_VERSION
#warning Using libjpeg (libjpeg-turbo is recommended)
#endif

static char nsjpeg_error_buffer[JMSG_LENGTH_MAX];

static unsigned char nsjpeg_eoi[] = { 0xff, JPEG_EOI };

/**
 * JPEG data source manager: initialize source.
 */
static void nsjpeg_init_source(j_decompress_ptr cinfo)
{
}


/**
 * JPEG data source manager: fill the input buffer.
 *
 * This can only occur if the JPEG data was truncated or corrupted. Insert a
 * fake EOI marker to allow the decompressor to output as much as possible.
 */
static boolean nsjpeg_fill_input_buffer(j_decompress_ptr cinfo)
{
	cinfo->src->next_input_byte = nsjpeg_eoi;
	cinfo->src->bytes_in_buffer = 2;
 	return TRUE;
}


/**
 * JPEG data source manager: skip num_bytes worth of data.
 */

static void nsjpeg_skip_input_data(j_decompress_ptr cinfo, long num_bytes)
{
	if ((long) cinfo->src->bytes_in_buffer < num_bytes) {
		cinfo->src->next_input_byte = 0;
		cinfo->src->bytes_in_buffer = 0;
	} else {
		cinfo->src->next_input_byte += num_bytes;
		cinfo->src->bytes_in_buffer -= num_bytes;
	}
}


/**
 * JPEG data source manager: terminate source.
 */
static void nsjpeg_term_source(j_decompress_ptr cinfo)
{
}


/**
 * Error output handler for JPEG library.
 *
 * This logs to NetSurf log instead of stderr.
 * Warnings only - fatal errors are trapped by nsjpeg_error_exit
 *                 and do not call the output handler.
 */
static void nsjpeg_error_log(j_common_ptr cinfo)
{
	cinfo->err->format_message(cinfo, nsjpeg_error_buffer);
	NSLOG(netsurf, INFO, "%s", nsjpeg_error_buffer);
}


/**
 * Fatal error handler for JPEG library.
 *
 * This prevents jpeglib calling exit() on a fatal error.
 */
static void nsjpeg_error_exit(j_common_ptr cinfo)
{
	jmp_buf *setjmp_buffer = (jmp_buf *) cinfo->client_data;

	cinfo->err->format_message(cinfo, nsjpeg_error_buffer);
	NSLOG(netsurf, INFO, "%s", nsjpeg_error_buffer);

	longjmp(*setjmp_buffer, 1);
}

/** Convert a row from CMYK to core client bitmap layout. */
static inline void nsjpeg__cmyk_row(JSAMPROW row, int width)
{
	for (int i = (width - 1) * 4; 0 <= i; i -= 4) {
		/* Trivial inverse CMYK -> RGBA */
		const int c = row[i + 0];
		const int m = row[i + 1];
		const int y = row[i + 2];
		const int k = row[i + 3];

		const int ck = c * k;
		const int mk = m * k;
		const int yk = y * k;

#define DIV255(x) ((x) + 1 + ((x) >> 8)) >> 8
		row[i + bitmap_layout.r] = DIV255(ck);
		row[i + bitmap_layout.g] = DIV255(mk);
		row[i + bitmap_layout.b] = DIV255(yk);
		row[i + bitmap_layout.a] = 0xff;
#undef DIV255
	}
}

/** Convert a row from the RGB of libjpeg to core client bitmap layout. */
static inline void nsjpeg__rgb_row(JSAMPROW row, int width)
{
#if RGB_RED != 0 || RGB_GREEN != 1 || RGB_BLUE != 2 || RGB_PIXELSIZE != 4
	/* Missmatch between configured libjpeg pixel format and
	 * NetSurf pixel format.  Convert to RGBA */
	for (int i = width - 1; 0 <= i; i--) {
		int r = row[i * RGB_PIXELSIZE + RGB_RED];
		int g = row[i * RGB_PIXELSIZE + RGB_GREEN];
		int b = row[i * RGB_PIXELSIZE + RGB_BLUE];
		row[i * 4 + bitmap_layout.r] = r;
		row[i * 4 + bitmap_layout.g] = g;
		row[i * 4 + bitmap_layout.b] = b;
		row[i * 4 + bitmap_layout.a] = 0xff;
	}
#endif
}

/** Read the next row into a bitmap's pixels; false if it has not come */
static bool nsjpeg__read_row(struct jpeg_decompress_struct *cinfo,
		uint8_t *pixels, size_t rowstride)
{
	JSAMPROW row = pixels + rowstride * cinfo->output_scanline;

	if (jpeg_read_scanlines(cinfo, &row, 1) != 1)
		return false;
	if (cinfo->out_color_space == JCS_CMYK)
		nsjpeg__cmyk_row(row, cinfo->output_width);
	else if (cinfo->out_color_space == JCS_RGB)
		nsjpeg__rgb_row(row, cinfo->output_width);
	return true;
}

/** Have a JPEG decoded to the pixels of bitmaps; false if there is no way to */
static bool nsjpeg_set_output(struct jpeg_decompress_struct *cinfo)
{
	/* A progressive one takes memory for all of it before there is a bitmap:
	 * none where the bitmap would be refused (framebuffer/bitmap.c) */
	if (cinfo->image_width > INT_MAX / 32 / cinfo->image_height)
		return false;
	cinfo->dct_method = JDCT_ISLOW;
	if (cinfo->jpeg_color_space == JCS_CMYK ||
	    cinfo->jpeg_color_space == JCS_YCCK) {
		cinfo->out_color_space = JCS_CMYK;
		return true;
	}
#ifdef JCS_ALPHA_EXTENSIONS
	switch (bitmap_fmt.layout) {
	case BITMAP_LAYOUT_R8G8B8A8:
		cinfo->out_color_space = JCS_EXT_RGBA;
		break;
	case BITMAP_LAYOUT_B8G8R8A8:
		cinfo->out_color_space = JCS_EXT_BGRA;
		break;
	case BITMAP_LAYOUT_A8R8G8B8:
		cinfo->out_color_space = JCS_EXT_ARGB;
		break;
	case BITMAP_LAYOUT_A8B8G8R8:
		cinfo->out_color_space = JCS_EXT_ABGR;
		break;
	default:
		NSLOG(netsurf, ERROR, "Unexpected bitmap format: %u",
				bitmap_fmt.layout);
		return false;
	}
#else
	cinfo->out_color_space = JCS_RGB;
#endif
	return true;
}

/* ── One that is shown while it loads ──────────────────────────────────── */

/**
 * Decodes what has come of an image, and later goes on from there
 *
 * One in a single scan gets row after row. One in several, a progressive one,
 * is there whole after the first, and better after each; they are read as they
 * come, which takes memory for all of it, and drawn once they are complete.
 */
struct nsjpeg_early {
	struct jpeg_decompress_struct cinfo;
	struct jpeg_error_mgr jerr;
	struct jpeg_source_mgr source;
	jmp_buf jump;
	size_t used;		/**< How much of the data is behind */
	size_t skip;		/**< How much that is yet to come is to be */
	bool whole;		/**< All the data is there */
	enum {
		EARLY_HEADER,	/**< Its size is not known yet */
		EARLY_WAITING,	/**< Nobody has seen it */
		EARLY_PIXELS,
		EARLY_DONE,
		EARLY_FAILED
	} at;
	int scan;		/**< The last one that was drawn, or 0 */
	struct bitmap *bitmap;
};

typedef struct nsjpeg_content {
	struct content base;
	struct nsjpeg_early *early;	/**< While it loads */
	struct image_early drawn;
} nsjpeg_content;

/** JPEG data source manager: there is no more, for now or for good */
static boolean nsjpeg_early_fill(j_decompress_ptr cinfo)
{
	struct nsjpeg_early *e = cinfo->client_data;

	return e->whole ? nsjpeg_fill_input_buffer(cinfo) : FALSE;
}

/** JPEG data source manager: skip data, also what has not come yet */
static void nsjpeg_early_skip(j_decompress_ptr cinfo, long count)
{
	struct nsjpeg_early *e = cinfo->client_data;
	const size_t there = cinfo->src->bytes_in_buffer;

	if (count <= 0)
		return;
	if ((size_t) count > there)
		e->skip += count - there;
	nsjpeg_skip_input_data(cinfo, count);
}

static void nsjpeg_early_error(j_common_ptr cinfo)
{
	struct nsjpeg_early *e = cinfo->client_data;

	cinfo->err->format_message(cinfo, nsjpeg_error_buffer);
	NSLOG(netsurf, INFO, "%s", nsjpeg_error_buffer);
	longjmp(e->jump, 1);
}

static struct nsjpeg_early *nsjpeg_early_create(void)
{
	struct nsjpeg_early *e = calloc(1, sizeof(*e));

	if (e == NULL)
		return NULL;
	e->cinfo.err = jpeg_std_error(&e->jerr);
	e->jerr.error_exit = nsjpeg_early_error;
	e->jerr.output_message = nsjpeg_error_log;
	e->cinfo.client_data = e;
	if (setjmp(e->jump)) {
		jpeg_destroy_decompress(&e->cinfo);
		free(e);
		return NULL;
	}
	jpeg_create_decompress(&e->cinfo);
	e->source.init_source = nsjpeg_init_source;
	e->source.fill_input_buffer = nsjpeg_early_fill;
	e->source.skip_input_data = nsjpeg_early_skip;
	e->source.resync_to_restart = jpeg_resync_to_restart;
	e->source.term_source = nsjpeg_term_source;
	e->cinfo.src = &e->source;
	return e;
}

static void nsjpeg_early_destroy(nsjpeg_content *jpeg)
{
	struct nsjpeg_early *e = jpeg->early;

	if (e == NULL)
		return;
	jpeg_destroy_decompress(&e->cinfo);
	if (e->bitmap != NULL)
		guit->bitmap->destroy(e->bitmap);
	free(e);
	jpeg->early = NULL;
}

/** Point the decoder at the data after what it has used, which may have moved */
static void nsjpeg_early_feed(nsjpeg_content *jpeg)
{
	struct nsjpeg_early *e = jpeg->early;
	const uint8_t *data;
	size_t size, skip;

	data = content__get_source_data(&jpeg->base, &size);
	skip = min(e->skip, size - e->used);
	e->used += skip;
	e->skip -= skip;
	e->source.next_input_byte = data + e->used;
	e->source.bytes_in_buffer = size - e->used;
}

/** Remember how far it came. The end that is made up for one that is cut off is
 * no part of the data. */
static void nsjpeg_early_fed(nsjpeg_content *jpeg)
{
	struct nsjpeg_early *e = jpeg->early;
	size_t size;

	content__get_source_data(&jpeg->base, &size);
	if (e->whole == false)
		e->used = size - e->source.bytes_in_buffer;
}

/** Read the size of the image, once its header is there */
static void nsjpeg_early_header(nsjpeg_content *jpeg)
{
	struct nsjpeg_early *e = jpeg->early;

	if (setjmp(e->jump)) {
		e->at = EARLY_FAILED;	/* nsjpeg_convert() tells of it */
		return;
	}
	nsjpeg_early_feed(jpeg);
	if (jpeg_read_header(&e->cinfo, TRUE) == JPEG_HEADER_OK) {
		e->at = EARLY_WAITING;
		jpeg->base.width = e->cinfo.image_width;
		jpeg->base.height = e->cinfo.image_height;
	}
	nsjpeg_early_fed(jpeg);
}

/** Read the next row; false if it has not come */
static bool nsjpeg_early_row(struct nsjpeg_early *e)
{
	return nsjpeg__read_row(&e->cinfo,
			guit->bitmap->get_buffer(e->bitmap),
			guit->bitmap->get_rowstride(e->bitmap));
}

/** Decode what has come since the last time */
static void nsjpeg_early_decode(nsjpeg_content *jpeg)
{
	struct nsjpeg_early *e = jpeg->early;
	struct jpeg_decompress_struct *cinfo = &e->cinfo;
	bool begun;

	if (e->at != EARLY_WAITING && e->at != EARLY_PIXELS)
		return;
	if (setjmp(e->jump)) {
		e->at = EARLY_FAILED;
		return;
	}
	nsjpeg_early_feed(jpeg);
	if (e->at == EARLY_WAITING) {
		if (nsjpeg_set_output(cinfo) == false) {
			e->at = EARLY_FAILED;
			return;
		}
		cinfo->buffered_image = jpeg_has_multiple_scans(cinfo);
		begun = jpeg_start_decompress(cinfo);
		if (begun == false) {
			nsjpeg_early_fed(jpeg);
			return;
		}
		/* clear where nothing is yet */
		e->bitmap = guit->bitmap->create(cinfo->output_width,
				cinfo->output_height, BITMAP_CLEAR);
		if (e->bitmap == NULL ||
				guit->bitmap->get_buffer(e->bitmap) == NULL) {
			e->at = EARLY_FAILED;
			return;
		}
		e->at = EARLY_PIXELS;
	}

	if (cinfo->buffered_image == FALSE) {
		while (cinfo->output_scanline < cinfo->output_height &&
				nsjpeg_early_row(e))
			;
		if (cinfo->output_scanline == cinfo->output_height)
			e->at = EARLY_DONE;
	} else {
		int state, scan;

		do {
			state = jpeg_consume_input(cinfo);
		} while (state != JPEG_SUSPENDED && state != JPEG_REACHED_EOI);
		/* one that is still being read would be waited for */
		scan = cinfo->input_scan_number -
				(jpeg_input_complete(cinfo) ? 0 : 1);
		if (scan > e->scan) {
			jpeg_start_output(cinfo, scan);
			while (cinfo->output_scanline < cinfo->output_height &&
					nsjpeg_early_row(e))
				;
			jpeg_finish_output(cinfo);
			e->scan = scan;
		}
		if (jpeg_input_complete(cinfo))
			e->at = EARLY_DONE;
	}
	guit->bitmap->modified(e->bitmap);
	nsjpeg_early_fed(jpeg);
}

/** More data came */
static bool nsjpeg_process_data(struct content *c, const char *data,
		unsigned int size)
{
	nsjpeg_content *jpeg = (nsjpeg_content *) c;

	if (jpeg->early == NULL)
		jpeg->early = nsjpeg_early_create();
	if (jpeg->early == NULL)
		return true;	/* it is shown once it is there */
	if (jpeg->early->at == EARLY_HEADER)
		nsjpeg_early_header(jpeg);
	if (jpeg->early->at == EARLY_WAITING || jpeg->early->at == EARLY_PIXELS)
		image_early_arrived(c, &jpeg->drawn);
	return true;
}

/** What has come of an image that is still loading */
static struct bitmap *nsjpeg_so_far(struct content *c)
{
	nsjpeg_content *jpeg = (nsjpeg_content *) c;

	if (jpeg->early == NULL)
		return NULL;
	nsjpeg_early_decode(jpeg);
	return jpeg->early->bitmap;
}

static bool nsjpeg_redraw(struct content *c, struct content_redraw_data *data,
		const struct rect *clip, const struct redraw_context *ctx)
{
	if (c->status == CONTENT_STATUS_LOADING)
		return image_early_redraw(c, &((nsjpeg_content *) c)->drawn,
				nsjpeg_so_far, data, clip, ctx);
	return image_cache_redraw(c, data, clip, ctx);
}

/**
 * Finish an image that was seen while it loaded
 *
 * \return its bitmap, for the caller, or NULL if it is to be decoded when it is
 *         drawn, as those are that nobody saw
 */
static struct bitmap *nsjpeg_early_finish(nsjpeg_content *jpeg)
{
	struct bitmap *bitmap = NULL;

	if (jpeg->early != NULL && (jpeg->early->at == EARLY_PIXELS ||
			jpeg->early->at == EARLY_DONE)) {
		jpeg->early->whole = true;
		nsjpeg_early_decode(jpeg);
		if (jpeg->early->at == EARLY_DONE) {
			bitmap = jpeg->early->bitmap;
			jpeg->early->bitmap = NULL;
			guit->bitmap->set_opaque(bitmap, true);
		}
	}
	nsjpeg_early_destroy(jpeg);
	return bitmap;
}

static void nsjpeg_destroy(struct content *c)
{
	image_early_stop(c);
	nsjpeg_early_destroy((nsjpeg_content *) c);
	image_cache_destroy(c);
}

/**
 * Content create entry point.
 */
static nserror nsjpeg_create(const content_handler *handler,
		lwc_string *imime_type, const struct http_parameter *params,
		llcache_handle *llcache, const char *fallback_charset,
		bool quirks, struct content **c)
{
	struct content *jpeg;
	nserror error;

	jpeg = calloc(1, sizeof(nsjpeg_content));
	if (jpeg == NULL)
		return NSERROR_NOMEM;

	error = content__init(jpeg, handler, imime_type, params,
			      llcache, fallback_charset, quirks);
	if (error != NSERROR_OK) {
		free(jpeg);
		return error;
	}

	*c = jpeg;

	return NSERROR_OK;
}

/* ── One that is there ─────────────────────────────────────────────────── */

/**
 * create a bitmap from jpeg content.
 */
static struct bitmap *
jpeg_cache_convert(struct content *c)
{
	const uint8_t *source_data; /* Jpeg source data */
	size_t source_size; /* length of Jpeg source data */
	struct jpeg_decompress_struct cinfo;
	struct jpeg_error_mgr jerr;
	jmp_buf setjmp_buffer;
	struct bitmap * volatile bitmap = NULL;
	uint8_t * volatile pixels = NULL;
	size_t rowstride;
	struct jpeg_source_mgr source_mgr = {
		0,
		0,
		nsjpeg_init_source,
		nsjpeg_fill_input_buffer,
		nsjpeg_skip_input_data,
		jpeg_resync_to_restart,
		nsjpeg_term_source };

	/* obtain jpeg source data and perfom minimal sanity checks */
	source_data = content__get_source_data(c, &source_size);

	if ((source_data == NULL) ||
	    (source_size < MIN_JPEG_SIZE)) {
		return NULL;
	}

	/* setup a JPEG library error handler */
	cinfo.err = jpeg_std_error(&jerr);
	jerr.error_exit = nsjpeg_error_exit;
	jerr.output_message = nsjpeg_error_log;

	/* handler for fatal errors during decompression */
	if (setjmp(setjmp_buffer)) {
		jpeg_destroy_decompress(&cinfo);
		return bitmap;
	}

	cinfo.client_data = &setjmp_buffer;
	jpeg_create_decompress(&cinfo);

	/* setup data source */
	source_mgr.next_input_byte = source_data;
	source_mgr.bytes_in_buffer = source_size;
	cinfo.src = &source_mgr;

	/* read JPEG header information */
	jpeg_read_header(&cinfo, TRUE);

	/* set output processing parameters */
	if (nsjpeg_set_output(&cinfo) == false) {
		jpeg_destroy_decompress(&cinfo);
		return NULL;
	}

	/* commence the decompression, output parameters now valid */
	jpeg_start_decompress(&cinfo);

	/* create opaque bitmap (jpegs cannot be transparent) */
	bitmap = guit->bitmap->create(
			cinfo.output_width,
			cinfo.output_height, BITMAP_OPAQUE);
	if (bitmap == NULL) {
		/* empty bitmap could not be created */
		jpeg_destroy_decompress(&cinfo);
		return NULL;
	}

	pixels = guit->bitmap->get_buffer(bitmap);
	if (pixels == NULL) {
		/* bitmap with no buffer available */
		guit->bitmap->destroy(bitmap);
		jpeg_destroy_decompress(&cinfo);
		return NULL;
	}

	/* Convert scanlines from jpeg into bitmap */
	rowstride = guit->bitmap->get_rowstride(bitmap);

	while (cinfo.output_scanline < cinfo.output_height &&
			nsjpeg__read_row(&cinfo, pixels, rowstride))
		;

	guit->bitmap->modified(bitmap);

	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);

	return bitmap;
}

/**
 * Convert a CONTENT_JPEG for display.
 */
static bool nsjpeg_convert(struct content *c)
{
	struct jpeg_decompress_struct cinfo;
	struct jpeg_error_mgr jerr;
	jmp_buf setjmp_buffer;
	struct jpeg_source_mgr source_mgr = { 0, 0,
		nsjpeg_init_source, nsjpeg_fill_input_buffer,
		nsjpeg_skip_input_data, jpeg_resync_to_restart,
		nsjpeg_term_source };
	union content_msg_data msg_data;
	const uint8_t *data;
	size_t size;
	char *title;

	image_early_stop(c);
	/* check image header is valid and get width/height */
	data = content__get_source_data(c, &size);

	cinfo.err = jpeg_std_error(&jerr);
	jerr.error_exit = nsjpeg_error_exit;
	jerr.output_message = nsjpeg_error_log;

	if (setjmp(setjmp_buffer)) {
		jpeg_destroy_decompress(&cinfo);

		msg_data.errordata.errorcode = NSERROR_UNKNOWN;
		msg_data.errordata.errormsg = nsjpeg_error_buffer;
		content_broadcast(c, CONTENT_MSG_ERROR, &msg_data);
		return false;
	}

	cinfo.client_data = &setjmp_buffer;
	jpeg_create_decompress(&cinfo);
	source_mgr.next_input_byte = (unsigned char *) data;
	source_mgr.bytes_in_buffer = size;
	cinfo.src = &source_mgr;
	jpeg_read_header(&cinfo, TRUE);
	cinfo.out_color_space = JCS_RGB;
	cinfo.dct_method = JDCT_ISLOW;

	jpeg_calc_output_dimensions(&cinfo);

	c->width = cinfo.output_width;
	c->height = cinfo.output_height;
	c->size = c->width * c->height * 4;

	jpeg_destroy_decompress(&cinfo);

	image_cache_add(c, nsjpeg_early_finish((nsjpeg_content *) c),
			jpeg_cache_convert);

	/* set title text */
	title = messages_get_buff("JPEGTitle",
			nsurl_access_leaf(llcache_handle_get_url(c->llcache)),
			c->width, c->height);
	if (title != NULL) {
		content__set_title(c, title);
		free(title);
	}

	content_set_ready(c);
	content_set_done(c);	
	content_set_status(c, ""); /* Done: update status bar */

	return true;
}



/**
 * Clone content.
 */
static nserror nsjpeg_clone(const struct content *old, struct content **newc)
{
	struct content *jpeg_c;
	nserror error;

	jpeg_c = calloc(1, sizeof(nsjpeg_content));
	if (jpeg_c == NULL)
		return NSERROR_NOMEM;

	error = content__clone(old, jpeg_c);
	if (error != NSERROR_OK) {
		content_destroy(jpeg_c);
		return error;
	}

	/* re-convert if the content is ready */
	if ((old->status == CONTENT_STATUS_READY) ||
	    (old->status == CONTENT_STATUS_DONE)) {
		if (nsjpeg_convert(jpeg_c) == false) {
			content_destroy(jpeg_c);
			return NSERROR_CLONE_FAILED;
		}
	}

	*newc = jpeg_c;

	return NSERROR_OK;
}

static const content_handler nsjpeg_content_handler = {
	.create = nsjpeg_create,
	.process_data = nsjpeg_process_data,
	.data_complete = nsjpeg_convert,
	.destroy = nsjpeg_destroy,
	.redraw = nsjpeg_redraw,
	.clone = nsjpeg_clone,
	.get_internal = image_cache_get_internal,
	.type = image_cache_content_type,
	.is_opaque = image_cache_is_opaque,
	.no_share = false,
};

static const char *nsjpeg_types[] = {
	"image/jpeg",
	"image/jpg",
	"image/pjpeg"
};

CONTENT_FACTORY_REGISTER_TYPES(nsjpeg, nsjpeg_types, nsjpeg_content_handler);
