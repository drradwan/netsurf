/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <stdlib.h>
#include <string.h>

#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "content/llcache.h"
#include "desktop/gui_internal.h"

#include "html/html.h"
#include "html/private.h"
#include "html/rebuild.h"
#include "html/web_font.h"

/** A font file, which several faces may name: one for each weight, say */
struct html_web_file {
	struct html_web_file *next;
	html_content *html;
	nsurl *url;
	llcache_handle *handle;		/**< While it is fetched */
	enum { FILE_LOADING, FILE_LOADED, FILE_FAILED } state;
	struct web_font *given;		/**< The font that has it, once loaded */
};

/** A face the document declares */
struct html_web_face {
	struct html_web_face *next;
	html_content *html;
	struct web_font *font;		/**< The layout's */
	char *name;
	int weight_min, weight_max;
	int stretch_min, stretch_max;
	bool italic;
	uint32_t (*ranges)[2];
	size_t n_ranges;
	nsurl **urls;			/**< Its sources that can be read */
	unsigned int n_urls;
	unsigned int at;		/**< The one that is tried */
	bool awaited;			/**< Text needs it, and it may come yet */
};

static void try_source(struct html_web_face *face);

/** A face has its file, or will not have one */
static void settle(struct html_web_face *face, bool loaded)
{
	html_content *html = face->html;

	NSLOG(netsurf, INFO, "web font %s, %d to %d: %s", face->name,
			face->weight_min, face->weight_max,
			loaded ? "loaded" : "failed");
	face->awaited = false;
	html->web_faces_awaited--;
	html_fetch_ended(html);
	if (loaded == false)
		html->font_func->fail_font(face->font);
	if (html->converting) {
		/* the font, or another in its place, changes glyph widths,
		 * which the boxes keep */
		html->remake_boxes = true;
		html_dom_changed(html);
	}
}

/** Give a file that has come to those that wait for it, or have them try what is
 * next */
static void file_settled(struct html_web_file *file)
{
	struct html_web_face *face;

	for (face = file->html->web_faces; face != NULL; face = face->next) {
		if (face->awaited && face->at < face->n_urls &&
				nsurl_compare(face->urls[face->at], file->url,
						NSURL_COMPLETE))
			try_source(face);
	}
}

static nserror file_callback(llcache_handle *handle, const llcache_event *event,
		void *pw)
{
	struct html_web_file *file = pw;
	const struct gui_layout_table *fonts = file->html->font_func;
	struct html_web_face *face;
	const uint8_t *data;
	size_t len;
	long status;

	if (event->type != LLCACHE_EVENT_DONE &&
			event->type != LLCACHE_EVENT_ERROR)
		return NSERROR_OK;

	file->state = FILE_FAILED;
	status = llcache_handle_get_http_code(handle);
	data = llcache_handle_get_source_data(handle, &len);
	if (event->type == LLCACHE_EVENT_DONE && len > 0 && (status == 0 ||
			(status >= 200 && status <= 299))) {
		for (face = file->html->web_faces; face != NULL &&
				file->given == NULL; face = face->next) {
			if (face->awaited && face->at < face->n_urls &&
					nsurl_compare(face->urls[face->at],
						file->url, NSURL_COMPLETE)) {
				if (fonts->give_font(face->font, data, len) !=
						NSERROR_OK)
					break;
				file->given = face->font;
				file->state = FILE_LOADED;
			}
		}
	}
	NSLOG(netsurf, INFO, "font file %s: %s", nsurl_access(file->url),
			file->state == FILE_LOADED ? "loaded" : "failed");
	file->handle = NULL;
	llcache_handle_release(handle);
	file_settled(file);
	return NSERROR_OK;
}

/** Have a face take the source it is at, or the next one that is any good */
static void try_source(struct html_web_face *face)
{
	html_content *html = face->html;

	for (; face->at < face->n_urls; face->at++) {
		nsurl *url = face->urls[face->at];
		struct html_web_file *file;

		for (file = html->web_files; file != NULL; file = file->next)
			if (nsurl_compare(file->url, url, NSURL_COMPLETE))
				break;
		if (file == NULL) {
			file = calloc(1, sizeof(*file));
			if (file == NULL)
				break;
			file->html = html;
			file->url = nsurl_ref(url);
			file->next = html->web_files;
			html->web_files = file;
			NSLOG(netsurf, INFO, "fetching web font %s: %s",
					face->name, nsurl_access(url));
			if (llcache_handle_retrieve(url,
					LLCACHE_RETRIEVE_NO_ERROR_PAGES,
					content_get_url(&html->base), NULL,
					file_callback, file,
					&file->handle) != NSERROR_OK) {
				file->handle = NULL;
				file->state = FILE_FAILED;
			}
		}
		if (file->state == FILE_LOADING)
			return;		/* to come back when it has */
		if (file->state == FILE_LOADED && (file->given == face->font ||
				html->font_func->share_font(face->font,
					file->given) == NSERROR_OK)) {
			settle(face, true);
			return;
		}
	}
	settle(face, false);
}

static void try_source_cb(void *pw)
{
	struct html_web_face *face = pw;

	/* its file may have come for another one meanwhile */
	if (face->awaited)
		try_source(face);
}

/** Text needs the file of a face: called within a layout */
static void want(void *pw)
{
	struct html_web_face *face = pw;

	if (face->html->aborted)
		return;
	face->awaited = true;
	face->html->web_faces_awaited++;
	face->html->base.active++;
	guit->misc->schedule(0, try_source_cb, face);
}

/** Whether FreeType, as it is built here, reads what a source's format() says
 * it is. One that says nothing is tried. */
static bool is_readable(const css_font_face_src *src)
{
	const css_font_face_format format = css_font_face_src_format(src);

	return format == CSS_FONT_FACE_FORMAT_UNSPECIFIED || (format &
			(CSS_FONT_FACE_FORMAT_WOFF |
			 CSS_FONT_FACE_FORMAT_WOFF2 |
			 CSS_FONT_FACE_FORMAT_OPENTYPE)) != 0;
}

static void free_face(struct html_web_face *face)
{
	unsigned int i;

	guit->misc->schedule(-1, try_source_cb, face);
	for (i = 0; i < face->n_urls; i++)
		nsurl_unref(face->urls[i]);
	free(face->urls);
	free(face->ranges);
	free(face->name);
	free(face);
}

/** What a rule says of a face, or NULL if there is nothing to read of it */
static struct html_web_face *read_face(html_content *html, nsurl *sheet_url,
		const css_font_face *from)
{
	struct html_web_face *face;
	const css_unicode_range *ranges;
	lwc_string *family = NULL;
	uint32_t n_srcs = 0, n_ranges, i;

	if (css_font_face_get_font_family(from, &family) != CSS_OK ||
			family == NULL ||
			css_font_face_count_srcs(from, &n_srcs) != CSS_OK ||
			n_srcs == 0)
		return NULL;
	css_font_face_unicode_ranges(from, &ranges, &n_ranges);

	face = calloc(1, sizeof(*face));
	if (face == NULL)
		return NULL;
	face->html = html;
	face->name = strndup(lwc_string_data(family),
			lwc_string_length(family));
	face->urls = calloc(n_srcs, sizeof(*face->urls));
	face->ranges = malloc((n_ranges + 1) * sizeof(*face->ranges));
	if (face->name == NULL || face->urls == NULL || face->ranges == NULL) {
		free_face(face);
		return NULL;
	}
	css_font_face_weights(from, &face->weight_min, &face->weight_max);
	css_font_face_stretch(from, &face->stretch_min, &face->stretch_max);
	face->italic = css_font_face_font_style(from) == CSS_FONT_STYLE_ITALIC ||
			css_font_face_font_style(from) == CSS_FONT_STYLE_OBLIQUE;
	for (i = 0; i < n_ranges; i++) {
		face->ranges[i][0] = ranges[i].first;
		face->ranges[i][1] = ranges[i].last;
	}
	face->n_ranges = n_ranges;

	for (i = 0; i < n_srcs; i++) {
		const css_font_face_src *src = NULL;
		lwc_string *location = NULL;

		if (css_font_face_get_src(from, i, &src) == CSS_OK &&
				css_font_face_src_location_type(src) ==
					CSS_FONT_FACE_LOCATION_TYPE_URI &&
				is_readable(src) &&
				css_font_face_src_get_location(src,
					&location) == CSS_OK &&
				nsurl_join(sheet_url, lwc_string_data(location),
					&face->urls[face->n_urls]) ==
					NSERROR_OK)
			face->n_urls++;
	}
	if (face->n_urls == 0) {
		free_face(face);
		return NULL;
	}
	return face;
}

static bool same_face(const struct html_web_face *a,
		const struct html_web_face *b)
{
	unsigned int i;

	if (a->weight_min != b->weight_min || a->weight_max != b->weight_max ||
			a->stretch_min != b->stretch_min ||
			a->stretch_max != b->stretch_max ||
			a->italic != b->italic || a->n_urls != b->n_urls ||
			a->n_ranges != b->n_ranges ||
			memcmp(a->ranges, b->ranges, a->n_ranges *
				sizeof(*a->ranges)) != 0 ||
			strcmp(a->name, b->name) != 0)
		return false;
	for (i = 0; i < a->n_urls; i++)
		if (nsurl_compare(a->urls[i], b->urls[i], NSURL_COMPLETE) ==
				false)
			return false;
	return true;
}

/** The faces of which stylesheet are declared */
struct declaring {
	html_content *html;
	nsurl *sheet_url;
	bool any;		/**< Whether one is new */
};

static void declare_face(const css_font_face *from, void *pw)
{
	struct declaring *d = pw;
	html_content *html = d->html;
	struct html_web_face *face = read_face(html, d->sheet_url, from);
	struct html_web_face *other;
	struct web_font_face says;

	if (face == NULL)
		return;
	/* a style element is read again whenever script changes it */
	for (other = html->web_faces; other != NULL; other = other->next)
		if (same_face(face, other))
			break;
	if (other != NULL) {
		free_face(face);
		return;
	}
	says = (struct web_font_face) {
		.name = face->name,
		.owner = &html->unit_len_ctx,
		.weight_min = face->weight_min,
		.weight_max = face->weight_max,
		.stretch_min = face->stretch_min,
		.stretch_max = face->stretch_max,
		.italic = face->italic,
		.ranges = (const uint32_t (*)[2]) face->ranges,
		.n_ranges = face->n_ranges,
		.want = want,
		.pw = face
	};
	face->font = html->font_func->declare_font(&says);
	if (face->font == NULL) {
		free_face(face);
		return;
	}
	face->next = html->web_faces;
	html->web_faces = face;
	d->any = true;
}

/* exported interface documented in html/web_font.h */
void html_web_fonts_declare(html_content *html, nsurl *sheet_url,
		const css_stylesheet *sheet)
{
	struct declaring d = { html, sheet_url, false };

	if (sheet == NULL || html->font_func->declare_font == NULL)
		return;
	if (html->media.width == 0)
		html_get_dimensions(html);
	css_stylesheet_each_font_face(sheet, &html->unit_len_ctx, &html->media,
			declare_face, &d);
	if (d.any && html->converting) {
		/* text that is there may take them */
		html->remake_boxes = true;
		html_dom_changed(html);
	}
}

/* exported interface documented in html/web_font.h */
void html_web_fonts_stop(html_content *html)
{
	struct html_web_file *file;
	struct html_web_face *face;

	for (file = html->web_files; file != NULL; file = file->next) {
		if (file->handle != NULL) {
			llcache_handle_abort(file->handle);
			llcache_handle_release(file->handle);
			file->handle = NULL;
			file->state = FILE_FAILED;
		}
	}
	for (face = html->web_faces; face != NULL; face = face->next) {
		if (face->awaited) {
			guit->misc->schedule(-1, try_source_cb, face);
			face->awaited = false;
			html->web_faces_awaited--;
			html->base.active--;
			html->font_func->fail_font(face->font);
		}
	}
}

/* exported interface documented in html/web_font.h */
void html_web_fonts_free(html_content *html)
{
	while (html->web_files != NULL) {
		struct html_web_file *file = html->web_files;

		html->web_files = file->next;
		if (file->handle != NULL) {
			llcache_handle_abort(file->handle);
			llcache_handle_release(file->handle);
		}
		nsurl_unref(file->url);
		free(file);
	}
	while (html->web_faces != NULL) {
		struct html_web_face *face = html->web_faces;

		html->web_faces = face->next;
		html->font_func->drop_font(face->font);
		free_face(face);
	}
}
