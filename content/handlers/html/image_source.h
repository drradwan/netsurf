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
 * Which image an img element takes: src, srcset, sizes and picture (HTML 4.8.4.3)
 */

#ifndef NETSURF_HTML_IMAGE_SOURCE_H
#define NETSURF_HTML_IMAGE_SOURCE_H

#include <stdbool.h>
#include <dom/dom.h>

struct html_content;
struct nsurl;

/**
 * Choose the image of an img element
 *
 * \param url      updated with its address, for the caller to release, or NULL
 * \param density  updated with how many of its pixels make a CSS pixel
 * \param source   updated with the source element it is from, with a reference,
 *                 or NULL if it is the img; may be NULL
 * \return whether the element says anything of an image; if so and there is no
 *         url, that is an error
 */
bool html_image_choose(struct html_content *html, dom_node *img,
		struct nsurl **url, float *density, dom_node **source);

/**
 * The element whose width and height attributes hold for an img: the source its
 * image is from, if that has any, or itself (HTML 4.8.4.3, dimension attribute
 * source)
 *
 * \return the element, with a reference
 */
dom_node *html_image_sized_by(dom_node *img);

/** The picture element that a node is a child of, with a reference, or NULL */
dom_node *html_picture_of(dom_node *node);

/** Whether an element is one of that name */
bool html_element_is_named(dom_node *node, const char *name);

#endif
