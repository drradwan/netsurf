/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

/**
 * \file
 * The load and error events of img elements, and the size of their images
 *
 * An img element loads its image whether or not it has a box: script makes
 * one with new Image() to have an image ready. A box takes the image that its
 * element has (HTML 4.8.4.2.1, the list of available images); one that is made
 * while it loads fetches it too, and the content cache gives both the same.
 */

#ifndef NETSURF_HTML_IMAGE_EVENTS_H
#define NETSURF_HTML_IMAGE_EVENTS_H

#include <stdbool.h>
#include <dom/dom.h>

#include "content/hlcache.h"

struct html_content;
struct nsurl;

/**
 * Load the image of an img element, unless that is its image already
 *
 * Called when the parser made the element, and before it gets a box. load or
 * error is fired at it from the main loop.
 */
void html_image_update(struct html_content *html, dom_node *img);

/**
 * Script may have changed which image an img element has: see once it ends
 *
 * \param again  it set one of what says so: the event is fired again if that is
 *               the same image
 */
void html_image_changed(struct html_content *html, dom_node *img, bool again);

/** A size of an image in CSS pixels, by how many of its pixels make one */
int html_image_css_px(int pixels, float density);

/** The same for those in a picture element whose children changed */
void html_picture_changed(struct html_content *html, dom_node *picture);

/**
 * The address of the image that an img element has now
 *
 * \param density  updated with how many of its pixels make a CSS pixel, or NULL
 * \return the address, without a reference, or NULL
 */
struct nsurl *html_image_url(struct html_content *html, dom_node *img,
		float *density);

/**
 * Tell about the image of an img element
 *
 * \param img     the element
 * \param width   updated with its width, 0 until it has loaded
 * \param height  updated with its height
 * \return whether it is neither being loaded nor about to be
 */
bool html_image_state(dom_node *img, int *width, int *height);

/**
 * Take an image that an img element has loaded and no box has yet
 *
 * \return its handle, which now calls callback with pw, or NULL if there is none
 */
hlcache_handle *html_image_take(struct html_content *html, struct nsurl *url,
		hlcache_handle_callback callback, void *pw);

/** Whether an img element tried to load the image at url and could not */
bool html_image_failed(struct html_content *html, dom_node *img,
		struct nsurl *url);

/** Stop all loading and release everything */
void html_images_free(struct html_content *html);

/** Whether an img element is yet to hear load or error, for which the load event
 * of the page waits (HTML 4.8.4.3.5) */
bool html_images_awaited(struct html_content *html);

#endif
