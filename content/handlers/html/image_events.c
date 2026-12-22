/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <math.h>
#include <stdlib.h>
#include <strings.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "netsurf/content.h"
#include "netsurf/misc.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "desktop/gui_internal.h"

#include "html/activation.h"
#include "html/box_construct.h"
#include "html/html.h"
#include "html/image_events.h"
#include "html/image_source.h"
#include "html/rebuild.h"
#include "html/private.h"

/** The image of one img element */
struct html_image {
	struct html_image *next;
	html_content *html;
	dom_node *node;
	nsurl *url;		/**< NULL if the element has none */
	/** While it loads, and then until a box takes it */
	hlcache_handle *handle;
	enum { IMAGE_LOADING, IMAGE_LOADED, IMAGE_BROKEN } state;
	bool told;		/**< Whether load or error was fired */
	int width;		/**< In its own pixels */
	int height;
	float density;		/**< How many of them make a CSS pixel */
	/** Its attributes or those of its picture changed since, by script,
	 * which may not be done with it (HTML 4.8.4.3.5: await a stable state) */
	bool outdated;
	/** What says which image it is was set, maybe to the same: load or error
	 * is fired again (HTML 4.8.4.3.5, 7) */
	bool again;
	bool any;		/**< Whether the element says anything of an image */
};

static void tell(void *pw);

static bool same_url(nsurl *a, nsurl *b)
{
	return a == NULL || b == NULL ? a == b :
			nsurl_compare(a, b, NSURL_COMPLETE);
}

static void release(struct html_image *image)
{
	guit->misc->schedule(-1, tell, image);
	if (image->handle != NULL) {
		if (image->state == IMAGE_LOADING)
			hlcache_handle_abort(image->handle);
		hlcache_handle_release(image->handle);
		image->handle = NULL;
	}
	if (image->url != NULL) {
		nsurl_unref(image->url);
		image->url = NULL;
	}
}

/** Whether an image may move, for which each user of it keeps a timer going */
static bool is_gif(hlcache_handle *handle)
{
	lwc_string *type = content_get_mime_type(handle);
	bool is = false;

	if (type != NULL) {
		is = strcasecmp(lwc_string_data(type), "image/gif") == 0;
		lwc_string_unref(type);
	}
	return is;
}

/** Fire the event of an image that arrived or did not (scheduled) */
static void tell(void *pw)
{
	struct html_image *image = pw;
	dom_node *node = image->node;

	/* A box that is there has fetched it, together with this. The next one
	 * takes it, as the cache may not keep it that long. */
	if (image->handle != NULL && (image->state != IMAGE_LOADED ||
			box_for_node(node) != NULL || is_gif(image->handle))) {
		hlcache_handle_release(image->handle);
		image->handle = NULL;
	}
	if (image->told)
		return;
	image->told = true;
	/* after this event, for which it waited */
	html_fire_load_soon(image->html);

	/* A handler can set another src, or have the whole page replaced */
	dom_node_ref(node);
	fire_generic_dom_event(image->state == IMAGE_LOADED ?
			corestring_dom_load : corestring_dom_error, node,
			false, false);
	dom_node_unref(node);
}

static nserror image_callback(hlcache_handle *handle,
		const hlcache_event *event, void *pw)
{
	struct html_image *image = pw;

	switch (event->type) {
	case CONTENT_MSG_DONE:
		image->state = IMAGE_LOADED;
		image->width = content_get_width(handle);
		image->height = content_get_height(handle);
		guit->misc->schedule(0, tell, image);
		break;

	case CONTENT_MSG_ERROR:
		image->state = IMAGE_BROKEN;
		guit->misc->schedule(0, tell, image);
		break;

	case CONTENT_MSG_GETTHREAD:
		*(event->data.jsthread) = NULL;
		break;

	case CONTENT_MSG_GETDIMS:
		*(event->data.getdims.viewport_width) =
				content__get_width(&image->html->base);
		*(event->data.getdims.viewport_height) =
				content__get_height(&image->html->base);
		break;

	default:
		break;
	}
	return NSERROR_OK;
}

static struct html_image *image_of(html_content *html, dom_node *img)
{
	struct html_image *image = NULL;

	if (dom_node_get_user_data(img, corestring_dom___ns_key_image_node_data,
			(void *) &image) != DOM_NO_ERR || image == NULL ||
			image->html != html)
		return NULL;	/* or it was another document's */
	return image;
}

static void update_soon(void *pw);

/** An image's size in CSS pixels. A density next to 0 makes it huge.
 * IMAGE_CSS_MAX: safety limit; far beyond any page, and what layout adds to it
 * still fits an int; fails if smaller: a picture is cut to it. */
#define IMAGE_CSS_MAX (1 << 24)

/* exported interface documented in html/image_events.h */
int html_image_css_px(int pixels, float density)
{
	const float px = pixels / density;

	return px >= 0 && px < IMAGE_CSS_MAX ? (int) lroundf(px) :
			IMAGE_CSS_MAX;
}

/** The image of an img element, made if there is none yet */
static struct html_image *make_image(html_content *html, dom_node *img)
{
	struct html_image *image = image_of(html, img);
	void *old;

	if (image != NULL)
		return image;
	image = calloc(1, sizeof(*image));
	if (image == NULL)
		return NULL;
	image->html = html;
	image->node = dom_node_ref(img);
	image->state = IMAGE_BROKEN;
	image->told = true;	/* nothing to tell yet */
	image->density = 1;
	image->next = html->images;
	html->images = image;
	if (dom_node_set_user_data(img, corestring_dom___ns_key_image_node_data,
			image, NULL, &old) != DOM_NO_ERR) {
		html->images = image->next;
		dom_node_unref(img);
		free(image);
		return NULL;
	}
	return image;
}

/* exported interface documented in html/image_events.h */
void html_image_update(html_content *html, dom_node *img)
{
	struct html_image *image = image_of(html, img);
	hlcache_child_context child;
	nsurl *url;
	float density;
	const bool any = html_image_choose(html, img, &url, &density,
			NULL);

	if (any == false && image == NULL)
		return;		/* nothing yet */
	image = make_image(html, img);
	if (image == NULL) {
		if (url != NULL)
			nsurl_unref(url);
		return;
	}
	image->density = density;

	if (any == image->any && same_url(url, image->url)) {
		if (url != NULL)
			nsurl_unref(url);
		return;
	}
	image->any = any;
	image->again = false;	/* it hears of the new one */

	release(image);
	image->url = url;
	image->width = image->height = 0;
	image->told = any == false;	/* taken away: that is no error */
	image->state = IMAGE_BROKEN;
	if (any == false) {
		html_fire_load_soon(html);
		return;
	}

	if (url != NULL && nsoption_bool(foreground_images)) {
		child.charset = html->encoding;
		child.quirks = html->base.quirks;
		if (hlcache_handle_retrieve(url, HLCACHE_RETRIEVE_SNIFF_TYPE,
				content_get_url(&html->base), NULL,
				image_callback, image, &child, CONTENT_IMAGE,
				&image->handle) == NSERROR_OK) {
			image->state = IMAGE_LOADING;
			return;
		}
		image->handle = NULL;
	}
	guit->misc->schedule(0, tell, image);
}

/** What an img element shows may be another image now (scheduled) */
static void update_soon(void *pw)
{
	struct html_image *image = pw;
	const float density = image->density;
	nsurl *url = image->url != NULL ? nsurl_ref(image->url) : NULL;

	image->outdated = false;
	html_image_update(image->html, image->node);
	if (density != image->density || same_url(url, image->url) == false) {
		html_box_outdated(image->html, image->node);
	} else if (image->again && image->any && image->told) {
		/* it is there, or it failed: script hears so once more */
		image->told = false;
		guit->misc->schedule(0, tell, image);
	}
	image->again = false;
	html_fire_load_soon(image->html);	/* it waited for this */
	if (url != NULL)
		nsurl_unref(url);
}

/* exported interface documented in html/image_events.h */
void html_image_changed(html_content *html, dom_node *img, bool again)
{
	struct html_image *image = image_of(html, img);
	bool has = false;

	if (image == NULL) {
		dom_element_has_attribute(img, corestring_dom_src, &has);
		if (has == false)
			dom_element_has_attribute(img, corestring_dom_srcset,
					&has);
		if (has == false) {
			dom_node *picture = html_picture_of(img);

			if (picture == NULL)
				return;
			dom_node_unref(picture);
		}
		image = make_image(html, img);
	}
	if (image == NULL)
		return;
	image->again |= again;
	if (image->outdated)
		return;
	image->outdated = true;
	guit->misc->schedule(0, update_soon, image);
}

/* exported interface documented in html/image_events.h */
void html_picture_changed(html_content *html, dom_node *picture)
{
	dom_node *child = NULL, *next;

	dom_node_get_first_child(picture, &child);
	while (child != NULL) {
		if (html_element_is_named(child, "img"))
			html_image_changed(html, child, true);
		next = NULL;
		dom_node_get_next_sibling(child, &next);
		dom_node_unref(child);
		child = next;
	}
}

/* exported interface documented in html/image_events.h */
nsurl *html_image_url(html_content *html, dom_node *img, float *density)
{
	struct html_image *image = image_of(html, img);

	if (density != NULL)
		*density = image != NULL ? image->density : 1;
	return image != NULL ? image->url : NULL;
}

/* exported interface documented in html/image_events.h */
hlcache_handle *html_image_take(html_content *html, nsurl *url,
		hlcache_handle_callback callback, void *pw)
{
	struct html_image *image;

	for (image = html->images; image != NULL; image = image->next) {
		hlcache_handle *handle = image->handle;
		long status;

		if (handle == NULL || image->state != IMAGE_LOADED ||
				nsurl_compare(url, image->url,
						NSURL_COMPLETE) == false)
			continue;
		/* a box does not show what came with an error */
		status = content_get_http_code(handle);
		if (status != 0 && (status < 200 || status > 299))
			continue;
		image->handle = NULL;
		hlcache_handle_replace_callback(handle, callback, pw);
		return handle;
	}
	return NULL;
}

/* exported interface documented in html/image_events.h */
bool html_image_failed(html_content *html, dom_node *img, nsurl *url)
{
	struct html_image *image = image_of(html, img);

	return image != NULL && image->state == IMAGE_BROKEN &&
			image->url != NULL &&
			nsurl_compare(url, image->url, NSURL_COMPLETE);
}

/* exported interface documented in html/image_events.h */
bool html_images_awaited(html_content *html)
{
	struct html_image *image;

	for (image = html->images; image != NULL; image = image->next)
		if (image->told == false || image->outdated)
			return true;
	return false;
}

/* exported interface documented in html/image_events.h */
bool html_image_state(dom_node *img, int *width, int *height)
{
	html_content *html = html_content_of_node(img);
	struct html_image *image = html != NULL ? image_of(html, img) : NULL;

	*width = *height = 0;
	if (image == NULL)
		return true;
	if (image->state == IMAGE_LOADED) {
		*width = html_image_css_px(image->width, image->density);
		*height = html_image_css_px(image->height, image->density);
	}
	return image->state != IMAGE_LOADING && image->outdated == false;
}

/* exported interface documented in html/image_events.h */
void html_images_free(html_content *html)
{
	while (html->images != NULL) {
		struct html_image *image = html->images;
		void *old;

		html->images = image->next;
		guit->misc->schedule(-1, update_soon, image);
		release(image);
		dom_node_set_user_data(image->node,
				corestring_dom___ns_key_image_node_data, NULL,
				NULL, &old);
		dom_node_unref(image->node);
		free(image);
	}
}
