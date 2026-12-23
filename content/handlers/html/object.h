/*
 * Copyright 2020 Vincent Sanders <vince@netsurf-browser.org>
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
 * HTML content object interface
 */

#ifndef NETSURF_HTML_OBJECT_H
#define NETSURF_HTML_OBJECT_H

struct html_content;
struct browser_window;
struct box;
struct nsurl;
struct hlcache_handle;
struct css_unit_ctx;

/**
 * Start a fetch for an object required by a page.
 *
 * The created content object is added to the HTML content which is
 *  updated as the fetch progresses. The box (if any) is updated when
 *  the object content becomes done.
 *
 * \param c content of type CONTENT_HTML
 * \param url URL of object to fetch
 * \param box box that will contain the object or NULL if none
 * \param permitted_types bitmap of acceptable types
 * \param background this is a background image
 * \return true on success, false on memory exhaustion
 */
bool html_fetch_object(struct html_content *c, struct nsurl *url, struct box *box, content_type permitted_types, bool background);

/** Start a fetch for the image of a box's mask, as html_fetch_object() */
bool html_fetch_mask(struct html_content *c, struct nsurl *url, struct box *box);

/**
 * Detach all objects from a box tree that is about to be replaced
 *
 * Script can have the boxes rebuilt while objects are still arriving. The
 * events of the objects must no longer reach the old boxes.
 * html_fetch_object() gives a retired object to the first new box that asks
 * for the same; those nobody asked for are released once control is back in
 * the main loop.
 *
 * \param html The html content whose box tree is to be replaced.
 * \param flagged_only Only those in boxes within one that is flagged REMAKE
 */
void html_object_retire_objects(struct html_content *html, bool flagged_only);

/**
 * Put the objects that had arrived before into the boxes they were given to
 *
 * \param html The html content whose box tree was replaced.
 */
void html_object_show_kept(struct html_content *html);

/**
 * Have the conversion of the document to boxes wait for what its boxes fetch
 *
 * Boxes that script asked for before the conversion fetch objects that the
 * conversion does not wait for.
 */
void html_object_await(struct html_content *html);

/**
 * release memory of content objects associated with a HTML content
 *
 * The content objects contents should have been previously closed
 *  with html_object_close_objects().
 *
 * \param html The html content to release the objects from.
 * \return NSERROR_OK on success else appropriate error code.
 */
nserror html_object_free_objects(struct html_content *html);

/**
 * close content of content objects associated with a HTML content
 *
 * \param html The html content to close the objects from.
 * \return NSERROR_OK on success else appropriate error code.
 */
nserror html_object_close_objects(struct html_content *html);


/**
 * open content of content objects associated with a HTML content
 *
 * \param html The html content to open the objects from.
 * \param bw Browser window handle to open contents with.
 * \return NSERROR_OK on success else appropriate error code.
 */
nserror html_object_open_objects(struct html_content *html, struct browser_window *bw);


/**
 * abort any content objects that have not completed fetching.
 *
 * \param html The html content to abort the objects from.
 * \return NSERROR_OK on success else appropriate error code.
 */
nserror html_object_abort_objects(struct html_content *html);

/**
 * Get the natural width of an object in device pixels.
 *
 * An image's natural size is in CSS pixels, so it is scaled to the
 * device's resolution.  Other content types, such as HTML in an
 * object, are laid out in device pixels and are returned unchanged.
 *
 * \param unit_len_ctx  Length conversion context.
 * \param object        The object to get the width of.
 * \return the object's natural width in device pixels.
 */
int html_object_width(const struct css_unit_ctx *unit_len_ctx,
		struct hlcache_handle *object);

/**
 * Get the natural height of an object in device pixels.
 *
 * An image's natural size is in CSS pixels, so it is scaled to the
 * device's resolution.  Other content types, such as HTML in an
 * object, are laid out in device pixels and are returned unchanged.
 *
 * \param unit_len_ctx  Length conversion context.
 * \param object        The object to get the height of.
 * \return the object's natural height in device pixels.
 */
int html_object_height(const struct css_unit_ctx *unit_len_ctx,
		struct hlcache_handle *object);

struct dom_node;
struct dom_document;

/**
 * Whether an object shows a document (HTML or text), which has no natural
 * dimensions of its own: its box is 300 by 150 CSS px unless styled
 */
bool html_object_is_document(struct hlcache_handle *object);

/**
 * The document an object element shows, once its data came: an HTML
 * content's, or the object's own of an XML content (an SVG file)
 *
 * \param element An object element of an HTML content's document
 * \param client The address of the page that asks
 * \return The document, which the object keeps (no reference given), or NULL
 *         (none yet, or not the page's origin)
 */
struct dom_document *html_object_get_document(struct dom_node *element,
		struct nsurl *client);

/**
 * Lay the page out for the objects that came, now (also a scheduled callback)
 */
void html_object_layout(void *pw);

/** The width of what is in a box, as html_object_width(): an image from srcset
 * may have several pixels for each CSS pixel */
int html_box_object_width(const struct css_unit_ctx *unit_len_ctx,
		const struct box *box);

/** Its height */
int html_box_object_height(const struct css_unit_ctx *unit_len_ctx,
		const struct box *box);

#endif
