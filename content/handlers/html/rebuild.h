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
 * Keeping the boxes of a document that changes
 *
 * Every element keeps the style it was given. A change marks the styles it can
 * reach as outdated, judged by the names that the selectors use, and notes
 * which elements need other boxes. html_js_reflow() then makes again only the
 * contents of the smallest blocks those boxes are in.
 */

#ifndef NETSURF_HTML_REBUILD_H
#define NETSURF_HTML_REBUILD_H

#include <stdbool.h>
#include <dom/dom.h>
#include <libcss/libcss.h>

struct box;
struct html_content;

/**
 * The computed styles of an element, selected only if they are outdated
 *
 * \param c       The document's content
 * \param n       The element
 * \param parent  Styles of its parent, or NULL for the root element
 * \return the styles, for the caller to destroy, or NULL on failure
 */
css_select_results *html_style_of(struct html_content *c, dom_node *n,
		css_select_results *parent);

/**
 * Whether changes of the document have to be told here, as they come
 *
 * If not, asking is enough.
 */
bool html_follows_changes(struct html_content *c);

/**
 * An attribute of an element changes
 *
 * \param name  Its name, or NULL if that is not known
 * \param prev  Its value before, or NULL
 * \param next  Its value after, or NULL
 */
void html_attribute_changed(struct html_content *c, dom_node *element,
		dom_string *name, dom_string *prev, dom_string *next);

/** What a pseudo class tells of an element changed, e.g. "checked" */
void html_state_changed(struct html_content *c, dom_node *element,
		const char *pseudo);

/** A child was put into a node, or is being taken out */
void html_child_changed(struct html_content *c, dom_node *parent,
		dom_node *child, bool inserted);

/** The text of a text node changed */
void html_text_changed(struct html_content *c, dom_node *text);

/**
 * A stylesheet went, or came, or both
 *
 * The content's list has it already; both must still be there for the call.
 *
 * \param root  The shadow root it is for, or NULL for the document
 */
void html_sheet_changed(struct html_content *c, struct dom_shadow_root *root,
		const css_stylesheet *gone, const css_stylesheet *came);

/** A rule was put into a stylesheet or is about to be taken out of it */
void html_rule_changed(struct html_content *c, struct dom_shadow_root *root,
		const char *text);

/**
 * The computed styles of an element now, whether it is shown or not
 *
 * \return the styles, for the caller to destroy, or NULL if it is not in the
 *         document
 */
css_select_results *html_current_style(struct html_content *c,
		dom_node *element);

/** The styles an element was last given, without a reference, or NULL */
css_select_results *html_kept_style(dom_node *n);

/** The box of an element is to be made again */
void html_box_outdated(struct html_content *c, dom_node *element);

/** An element got a shadow root */
void html_shadow_attached(dom_node *host);

/** The rules of the shadow root that an element is the host of, or NULL */
css_select_ctx *html_shadow_select_ctx(dom_node *host);

/** Whether script defined a custom element, and it was upgraded */
bool html_element_is_defined(dom_node *element);

/** Free the rules of shadow roots, which may outlive the content */
void html_shadow_styles_free(struct html_content *c);

/** Note that a rule counted what comes after an element, see node_count_siblings */
void html_note_counted_after(dom_node *n);

/** Note that a rule counted what comes before an element */
void html_note_counted_before(dom_node *n);

/** Note that a rule looked whether an element, or one of its name, is the last */
void html_note_asked_last(dom_node *n, bool same_name);

/** Note that a rule looked whether an element is empty */
void html_note_asked_empty(dom_node *n);

/**
 * What an element's :has() was when it was asked last, if that holds
 *
 * \return whether it is known
 */
bool html_kept_answer(dom_node *n, const css_selector_list *list, bool *match);

/** Keep it, to outdate the styles that depend on it once it is another */
void html_note_answer(dom_node *n, css_selector_list *list, bool match);

/**
 * Find the container that an @container rule asks for an element, see
 * node_container in css_select_handler. Its styles are outdated when that has
 * another size after a layout.
 */
bool html_find_container(dom_node *n, bool itself, lwc_string *name,
		uint32_t axes, css_container *container);

/**
 * Outdate the styles that depend on containers whose size is another one since
 * the last layout
 *
 * \return whether there are any: the boxes are to be made and laid out again
 */
bool html_containers_resized(struct html_content *c);

/** Forget them, which may outlive the content */
void html_containers_free(struct html_content *c);

/** Do not call back for changes any more */
void html_cancel_rebuild(struct html_content *c);

/** Free what is kept of changes and of boxes that were replaced */
void html_rebuild_free(struct html_content *c);

#endif
