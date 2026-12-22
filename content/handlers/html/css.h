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
 * HTML content handler CSS interface.
 */

#ifndef NETSURF_HTML_CSS_H
#define NETSURF_HTML_CSS_H

/**
 * Initialise html content css handling.
 *
 * \return NSERROR_OK on success else error code
 */
nserror html_css_init(void);

/**
 * Finalise html content css handling.
 */
void html_css_fini(void);

/**
 * create a new css selection context for an html content.
 *
 * \param c The html content to create css selction on.
 * \param root       The shadow root whose elements it is for, or NULL for those
 *                   of the document.
 * \param select_ctx A pointer to receive the new context.
 * \return NSERROR_OK on success and \a select_ctx updated else error code
 */
nserror html_css_new_selection_context(struct html_content *c,
		struct dom_shadow_root *root, css_select_ctx **select_ctx);

/**
 * Initialise core stylesheets for a content
 *
 * \param c content structure to update
 * \return NSERROR_OK on success or error code
 */
nserror html_css_new_stylesheets(struct html_content *c);

/**
 * Initialise quirk stylesheets for a content
 *
 * \param c content structure to update
 * \return NSERROR_OK on success or error code
 */
nserror html_css_quirks_stylesheets(struct html_content *c);

/**
 * Stop the web fonts a document is still fetching (CSS @font-face)
 *
 * \param html The document
 */
void html_css_free_font_fetches(struct html_content *html);

/**
 * Free all css stylesheets associated with an HTML content. 
 *
 * \param html The HTML content to free stylesheets from.
 * \return NSERROR_OK on success or error code.
 */
nserror html_css_free_stylesheets(struct html_content *html);

/**
 * determine if any of the stylesheets were loaded insecurely
 *
 * \param htmlc The HTML content to check.
 * \return true if there were insecurely loadd stylesheets else false.
 */
bool html_css_saw_insecure_stylesheets(struct html_content *htmlc);

/**
 * process a css stylesheet dom LINK node 
 *
 * \param htmlc The HTML content.
 * \param node the DOM link node to process. 
 * \return true on success else false.
 */
bool html_css_process_link(struct html_content *htmlc, dom_node *node);

/**
 * Have a style element read again, whose text or media changed
 *
 * \param htmlc The HTML content.
 * \param node the element, which is in the document
 * \return true on success else false.
 */
bool html_css_update_style(struct html_content *htmlc, dom_node *node);

/** Read the style elements that wait for it now */
void html_css_read_styles(struct html_content *htmlc);

/** The stylesheet of an entry, or NULL while it is being fetched */
css_stylesheet *html_css_sheet(const struct html_stylesheet *s);

/**
 * The stylesheet of an entry, for script to see its rules and change them
 *
 * A linked one is shared by all documents that link to it, so this one gets a
 * copy of its own. It is used as soon as a rule changes; see
 * html_rule_changed().
 */
css_stylesheet *html_css_sheet_to_edit(struct html_content *htmlc,
		struct html_stylesheet *s);

/** Drop the stylesheets of a node that leaves the document, and of those in it */
void html_css_node_removed(struct html_content *htmlc, dom_node *node);

/** Have a stylesheet apply or not */
void html_css_set_disabled(struct html_content *htmlc,
		struct html_stylesheet *s, bool disabled);

/** Whether a link element is yet to hear load or error, for which the page's load
 * waits */
bool html_css_links_awaited(struct html_content *c);

#endif
