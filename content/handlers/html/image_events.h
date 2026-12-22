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
 * one with new Image() to have an image ready. The boxes fetch what they show
 * on their own; the content cache gives both the same image.
 */

#ifndef NETSURF_HTML_IMAGE_EVENTS_H
#define NETSURF_HTML_IMAGE_EVENTS_H

#include <stdbool.h>
#include <dom/dom.h>

struct html_content;

/**
 * Load the image of an img element, unless that is its image already
 *
 * Called when the element is made or its src changes. load or error is fired
 * at it from the main loop.
 */
void html_image_update(struct html_content *html, dom_node *img);

/**
 * Tell about the image of an img element
 *
 * \param img     the element
 * \param width   updated with its width, 0 until it has loaded
 * \param height  updated with its height
 * \return whether it is neither being loaded nor about to be
 */
bool html_image_state(dom_node *img, int *width, int *height);

/** Stop all loading and release everything */
void html_images_free(struct html_content *html);

/** Whether an img element is yet to hear load or error, for which the load event
 * of the page waits (HTML 4.8.4.3.5) */
bool html_images_awaited(struct html_content *html);

#endif
