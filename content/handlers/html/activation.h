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
 * What elements do when they are activated, and the events of the user's
 * input.
 *
 * A click by the user and one by script take the same path here, so both
 * toggle, submit and follow in the same way and ask the same handlers.
 */

#ifndef NETSURF_HTML_ACTIVATION_H
#define NETSURF_HTML_ACTIVATION_H

#include <stdbool.h>

#include <dom/dom.h>

struct html_content;
struct form_control;

/** The html content that owns a node's document, or NULL */
struct html_content *html_content_of_node(dom_node *node);

/** Whether a node is a form control that is disabled */
bool html_control_is_disabled(dom_node *node);

/**
 * Dispatch a click event and do what the clicked element does
 *
 * \param node         the target
 * \param evt          the click
 * \param follow_link  whether to follow a clicked link; the mouse code does
 *                     it itself, since it knows the modifiers
 * \return whether the default action was not prevented
 */
bool html_click(dom_node *node, dom_event *evt, bool follow_link);

/**
 * Where a click at a node leads to, now
 *
 * \return the address, with a reference, or NULL if it is in no link
 */
struct nsurl *html_link_at(dom_node *node);

/** Make a click event and dispatch it as html_click() */
bool html_synthetic_click(dom_node *node);

/** Whether an element can have the focus (HTML 6.6.2) */
bool html_is_focusable(dom_node *node);

/**
 * The element that has the focus
 *
 * \return the element (borrowed), or NULL if it is the body: nothing has the
 *         focus, or what had it is not in the document any more
 */
dom_node *html_focused(struct html_content *html);

/**
 * Move the focus, with the events blur, focusout, focus and focusin
 *
 * \param html  the content
 * \param node  the element, which must be focusable, or NULL for none
 */
void html_focus_to(struct html_content *html, dom_node *node);

/** The focused element of the document a node is in (borrowed), or NULL */
dom_node *html_focus_in_document_of(dom_node *node);

/** Focus the first element that asks for it by its attribute autofocus */
void html_autofocus(struct html_content *html);

/** Give the focused text control the caret once it has a box */
void html_focus_show(struct html_content *html);

/**
 * Do what a key does to the focused link, button or checkbox
 *
 * \return whether it did anything
 */
bool html_key_activates(struct html_content *html, uint32_t key);

/** The text area of a text control, or NULL while it has no box */
struct textarea *html_text_of(dom_node *node);

/** Set the state of a checkbox or radio button, and of its radio group */
void html_input_set_checked(dom_node *input, bool checked);

/** Show a control's value after script changed it */
void html_control_value_changed(dom_node *node);

/**
 * Submit a form
 *
 * \param form       the form element
 * \param submitter  the button it is submitted by, or NULL
 * \param ask        whether to fire submit, whose handler can prevent it
 */
void html_submit(dom_node *form, dom_node *submitter, bool ask);

/** Reset a form to its defaults, unless a handler of reset prevents it */
void html_reset(dom_node *form);

/** The button is not pressed, at a node: the page is told if that ended a drag */
void html_pointer_released(struct html_content *html, dom_node *node, int x,
		int y);

/**
 * Fire the events of the pointer at, or moving to, a place on the page
 *
 * \param html    the content
 * \param node    the node there
 * \param mouse   the buttons
 * \param x       page coordinate
 * \param y       page coordinate
 * \param within  the pointer is on a page within the node, a frame's: that has
 *                the events, but for those of coming to the node and leaving it
 * \param follow  updated with false if the default action is prevented
 */
void html_pointer_events(struct html_content *html, dom_node *node,
		unsigned int mouse, int x, int y, bool within, bool *follow);

/** Fire input and change after the user changed a control at once */
void html_fire_input_change(dom_node *node);

/** Fire change if the user edited a text control since the last time */
void html_commit_text(struct form_control *control);

#endif
