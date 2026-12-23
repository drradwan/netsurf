/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/types.h"
#include "netsurf/browser_window.h"
#include "netsurf/content.h"
#include "netsurf/keypress.h"
#include "netsurf/mouse.h"
#include "netsurf/window.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "netsurf/types.h"
#include "desktop/frame_types.h"
#include "desktop/browser_private.h"
#include "desktop/gui_internal.h"
#include "desktop/textarea.h"

#include "html/activation.h"
#include "html/rebuild.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_inspect.h"
#include "html/dom_event.h"
#include "html/form_internal.h"
#include "html/html.h"
#include "html/private.h"
#include "html/interaction.h"

/* exported interface documented in html/activation.h */
html_content *html_content_of_node(dom_node *node)
{
	dom_document *doc = NULL;
	dom_node_type type;
	void *htmlc = NULL;

	if (dom_node_get_node_type(node, &type) != DOM_NO_ERR)
		return NULL;

	if (type == DOM_DOCUMENT_NODE) {
		doc = (dom_document *) dom_node_ref(node);
	} else if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR ||
			doc == NULL) {
		return NULL;
	}

	if (dom_node_get_user_data(doc,
			corestring_dom___ns_key_html_content_data,
			&htmlc) != DOM_NO_ERR)
		htmlc = NULL;
	dom_node_unref(doc);

	return htmlc;
}

static dom_html_element_type tag_of(dom_node *node)
{
	dom_node_type type;
	dom_html_element_type tag;

	if (node == NULL || dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE ||
			dom_html_element_get_tag_type(node, &tag) != DOM_NO_ERR)
		return DOM_HTML_ELEMENT_TYPE__UNKNOWN;

	return tag;
}

/** An attribute's value for the caller to unref, or NULL */
static dom_string *attribute(dom_node *node, const char *name)
{
	dom_string *key, *value = NULL;

	if (dom_string_create_interned((const uint8_t *) name, strlen(name),
			&key) != DOM_NO_ERR)
		return NULL;
	if (dom_element_get_attribute(node, key, &value) != DOM_NO_ERR)
		value = NULL;
	dom_string_unref(key);

	return value;
}

static bool attribute_is(dom_node *node, const char *name, const char *want)
{
	dom_string *value = attribute(node, name);
	bool same = value != NULL &&
			strcasecmp(dom_string_data(value), want) == 0;

	if (value != NULL)
		dom_string_unref(value);
	return same;
}

static dom_node *parent_of(dom_node *node)
{
	dom_node *parent = NULL;

	if (dom_node_get_parent_node(node, &parent) != DOM_NO_ERR)
		return NULL;
	return parent;
}

/** The node an event goes to after this one, with a reference */
static dom_node *above(dom_node *node)
{
	dom_node *up = dom_node_assigned_slot(node);

	if (up != NULL)
		return dom_node_ref(up);
	if (dom_node_as_shadow_root(node) != NULL)
		return dom_node_ref(dom_shadow_root_host(
				dom_node_as_shadow_root(node)));
	return parent_of(node);
}

/** The next node in tree order below root; takes over the reference on node */
static dom_node *next_below(dom_node *root, dom_node *node)
{
	dom_node *next = NULL;

	if (dom_node_get_first_child(node, &next) == DOM_NO_ERR &&
			next != NULL) {
		dom_node_unref(node);
		return next;
	}

	while (node != NULL && node != root) {
		next = NULL;
		if (dom_node_get_next_sibling(node, &next) == DOM_NO_ERR &&
				next != NULL) {
			dom_node_unref(node);
			return next;
		}
		next = parent_of(node);
		dom_node_unref(node);
		node = next;
	}

	if (node != NULL)
		dom_node_unref(node);
	return NULL;
}

/** The topmost ancestor of a node, with a reference */
static dom_node *root_of(dom_node *node)
{
	dom_node *root = dom_node_ref(node);
	dom_node *parent;

	while ((parent = parent_of(root)) != NULL) {
		dom_node_unref(root);
		root = parent;
	}
	return root;
}

/** Whether an event at a node goes by another, or is at it */
static bool is_around(dom_node *around, dom_node *node)
{
	dom_node *n = dom_node_ref(node);

	while (n != NULL && n != around) {
		dom_node *up = above(n);

		dom_node_unref(n);
		n = up;
	}
	if (n != NULL)
		dom_node_unref(n);
	return n != NULL;
}

/** The element with an id in a node's tree, with a reference, or NULL */
static dom_node *element_by_id(dom_node *node, dom_string *id)
{
	struct dom_shadow_root *root = dom_node_containing_shadow_root(node);
	dom_document *doc = NULL;
	dom_element *found = NULL;

	if (root != NULL) {
		dom_node *n = next_below((dom_node *) root,
				dom_node_ref(root));

		while (n != NULL) {
			dom_string *other = tag_of(n) !=
					DOM_HTML_ELEMENT_TYPE__UNKNOWN ?
					attribute(n, "id") : NULL;
			bool same = other != NULL &&
					dom_string_isequal(other, id);

			if (other != NULL)
				dom_string_unref(other);
			if (same)
				break;
			n = next_below((dom_node *) root, n);
		}
		return n;
	}

	if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR ||
			doc == NULL)
		return NULL;
	if (dom_document_get_element_by_id(doc, id, &found) != DOM_NO_ERR)
		found = NULL;
	dom_node_unref(doc);

	return (dom_node *) found;
}

/** The form a control belongs to, with a reference, or NULL */
static dom_node *form_of(dom_node *control)
{
	dom_string *id = attribute(control, "form");
	dom_node *node;

	if (id != NULL) {
		node = element_by_id(control, id);
		dom_string_unref(id);
		if (node != NULL &&
				tag_of(node) != DOM_HTML_ELEMENT_TYPE_FORM) {
			dom_node_unref(node);
			node = NULL;
		}
		return node;
	}

	node = parent_of(control);
	while (node != NULL && tag_of(node) != DOM_HTML_ELEMENT_TYPE_FORM) {
		dom_node *parent = parent_of(node);

		dom_node_unref(node);
		node = parent;
	}
	return node;
}

/** The core's control for a node, if it has made one */
static struct form_control *control_of(html_content *html, dom_node *node)
{
	struct box *box = box_for_node(node);
	struct form *form;
	struct form_control *control;

	if (box != NULL && box->gadget != NULL)
		return box->gadget;

	for (form = html->forms; form != NULL; form = form->prev) {
		for (control = form->controls; control != NULL;
		     control = control->next) {
			if (control->node == node)
				return control;
		}
	}
	return NULL;
}

/* exported interface documented in html/activation.h */
bool html_control_is_disabled(dom_node *node)
{
	dom_string *disabled;

	switch (tag_of(node)) {
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_INPUT:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
		break;
	default:
		return false;
	}

	disabled = attribute(node, "disabled");
	if (disabled != NULL)
		dom_string_unref(disabled);
	return disabled != NULL;
}

/* ── Checkboxes and radio buttons ─────────────────────────────────────── */

static bool is_checked(dom_node *input)
{
	bool checked = false;

	dom_html_input_element_get_checked((dom_html_input_element *) input,
			&checked);
	return checked;
}

static void set_one_checked(html_content *html, dom_node *input, bool checked)
{
	struct form_control *control;

	dom_html_input_element_set_checked((dom_html_input_element *) input,
			checked);
	if (html != NULL)
		html_state_changed(html, input, "checked");

	control = html != NULL ? control_of(html, input) : NULL;
	if (control != NULL) {
		control->selected = checked;
		if (control->box != NULL)
			html__redraw_a_box(html, control->box);
	}
}

/**
 * The checked radio button of a radio button's group, other than itself
 *
 * A group has one name in one form, or in no form (HTML 4.10.5.1.16).
 */
static dom_node *checked_in_group(dom_node *radio)
{
	dom_string *name = attribute(radio, "name");
	dom_node *root, *node, *form;

	if (name == NULL)
		return NULL;
	if (dom_string_byte_length(name) == 0) {
		dom_string_unref(name);
		return NULL;
	}

	form = form_of(radio);
	root = root_of(radio);
	node = next_below(root, dom_node_ref(root));
	while (node != NULL) {
		if (node != radio && tag_of(node) ==
				DOM_HTML_ELEMENT_TYPE_INPUT &&
				attribute_is(node, "type", "radio") &&
				attribute_is(node, "name",
						dom_string_data(name)) &&
				is_checked(node)) {
			dom_node *other = form_of(node);
			bool same = other == form;

			if (other != NULL)
				dom_node_unref(other);
			if (same)
				break;
		}
		node = next_below(root, node);
	}

	dom_node_unref(root);
	if (form != NULL)
		dom_node_unref(form);
	dom_string_unref(name);

	return node;
}

/* exported interface documented in html/activation.h */
void html_input_set_checked(dom_node *input, bool checked)
{
	html_content *html = html_content_of_node(input);

	if (checked && attribute_is(input, "type", "radio")) {
		dom_node *other;

		while ((other = checked_in_group(input)) != NULL) {
			set_one_checked(html, other, false);
			dom_node_unref(other);
		}
	}
	set_one_checked(html, input, checked);
}

/* exported interface documented in html/activation.h */
void html_control_value_changed(dom_node *node)
{
	html_content *html = html_content_of_node(node);
	struct form_control *control;

	control = html != NULL ? control_of(html, node) : NULL;
	if (control == NULL)
		return;

	form_gadget_sync_with_dom(control);
	if (control->box != NULL)
		html__redraw_a_box(html, control->box);
}

/* ── Events ───────────────────────────────────────────────────────────── */

/* exported interface documented in html/activation.h */
void html_fire_input_change(dom_node *node)
{
	dom_node_ref(node);
	fire_generic_dom_event(corestring_dom_input, node, true, false);
	fire_generic_dom_event(corestring_dom_change, node, true, false);
	dom_node_unref(node);
}

/* exported interface documented in html/activation.h */
void html_commit_text(struct form_control *control)
{
	if (control->edited == false)
		return;

	control->edited = false;
	if (control->node != NULL)
		fire_generic_dom_event(corestring_dom_change, control->node,
				true, false);
}

/**
 * Make a mouse event
 *
 * \return the event, for the caller to unref, or NULL
 */
static dom_event *mouse_event(dom_document *doc, dom_string *type, bool bubbles,
		bool cancelable, int detail, int x, int y, dom_node *related)
{
	dom_string *iface;
	dom_event *evt = NULL;
	dom_exception err;

	if (dom_string_create_interned((const uint8_t *) "MouseEvent", 10,
			&iface) != DOM_NO_ERR)
		return NULL;
	err = dom_document_event_create_event(doc, iface, &evt);
	dom_string_unref(iface);
	if (err != DOM_NO_ERR)
		return NULL;

	err = dom_mouse_event_init(evt, type, bubbles, cancelable, NULL,
			detail, x, y, x, y, false, false, false, false, 0,
			related);
	if (err != DOM_NO_ERR) {
		dom_event_unref(evt);
		return NULL;
	}
	return evt;
}

static bool fire_mouse(dom_node *node, dom_string *type, bool bubbles,
		bool cancelable, int detail, int x, int y, dom_node *related)
{
	dom_document *doc = NULL;
	dom_event *evt;
	bool go_on = true;

	if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR ||
			doc == NULL)
		return true;

	evt = mouse_event(doc, type, bubbles, cancelable, detail, x, y,
			related);
	dom_node_unref(doc);
	if (evt != NULL) {
		if (dom_event_target_dispatch_event(node, evt, &go_on) !=
				DOM_NO_ERR)
			go_on = true;
		dom_event_unref(evt);
	}
	return go_on;
}

static void focus_by_pointer(html_content *html, dom_node *node);

/**
 * Fire mouseleave or mouseenter at a node and those above it that the other
 * node is not below
 */
static void fire_crossing(dom_node *node, dom_node *other, dom_string *type,
		int x, int y)
{
	dom_node *n = node != NULL ? dom_node_ref(node) : NULL;

	while (n != NULL && (other == NULL || is_around(n, other) == false)) {
		dom_node_type kind;
		dom_node *parent = above(n);

		if (dom_node_get_node_type(n, &kind) == DOM_NO_ERR &&
				kind == DOM_ELEMENT_NODE)
			fire_mouse(n, type, false, false, 0, x, y, other);
		dom_node_unref(n);
		n = parent;
	}
	if (n != NULL)
		dom_node_unref(n);
}

/** clientX and clientY are within the window */
static void to_client(html_content *html, int *x, int *y)
{
	int sx = 0, sy = 0;

	if (html->bw != NULL && html->bw->window != NULL &&
			guit->window->get_scroll(html->bw->window, &sx, &sy)) {
		*x -= sx;
		*y -= sy;
	}
}

/* exported interface documented in html/activation.h */
void html_pointer_released(html_content *html, dom_node *node, int x, int y)
{
	if (html->pointer_dragged == false)
		return;
	html->pointer_dragged = false;
	to_client(html, &x, &y);
	fire_mouse(node, corestring_dom_mouseup, true, true, 1, x, y, NULL);
}

/* exported interface documented in html/activation.h */
void html_pointer_events(html_content *html, dom_node *node,
		unsigned int mouse, int x, int y, bool within, bool *follow)
{
	dom_node *from = html->pointer_node;

	*follow = true;
	if (node == NULL)
		return;

	to_client(html, &x, &y);

	dom_node_ref(node);
	if (node != from) {
		html->pointer_node = dom_node_ref(node);
		if (from != NULL) {
			fire_mouse(from, corestring_dom_mouseout, true, true,
					0, x, y, node);
			fire_crossing(from, node, corestring_dom_mouseleave,
					x, y);
		}
		fire_mouse(node, corestring_dom_mouseover, true, true, 0,
				x, y, from);
		fire_crossing(node, from, corestring_dom_mouseenter, x, y);
		if (from != NULL)
			dom_node_unref(from);
	}
	if (within) {
		dom_node_unref(node);
		return;
	}
	if (x != html->pointer_x || y != html->pointer_y) {
		html->pointer_x = x;
		html->pointer_y = y;
		fire_mouse(node, corestring_dom_mousemove, true, true, 0,
				x, y, NULL);
	}

	if (mouse & BROWSER_MOUSE_PRESS_1) {
		html->selection_refused = fire_mouse(node,
				corestring_dom_mousedown, true, true, 1, x, y,
				NULL) == false;
		if (html->selection_refused == false)
			focus_by_pointer(html, node);
	}

	if (mouse & BROWSER_MOUSE_DRAG_1)
		html->pointer_dragged = true;	/* so no click will come */

	if (mouse & BROWSER_MOUSE_CLICK_1) {
		dom_document *doc = NULL;
		dom_event *evt = NULL;

		fire_mouse(node, corestring_dom_mouseup, true, true, 1,
				x, y, NULL);

		if (html_control_is_disabled(node)) {
			*follow = false;
		} else if (dom_node_get_owner_document(node, &doc) ==
				DOM_NO_ERR && doc != NULL) {
			evt = mouse_event(doc, corestring_dom_click, true,
					true, 1, x, y, NULL);
			dom_node_unref(doc);
		}
		if (evt != NULL) {
			*follow = html_click(node, evt, false);
			dom_event_unref(evt);
		}
	}
	dom_node_unref(node);
}

/* ── Focus ────────────────────────────────────────────────────────────── */

static bool has_attribute(dom_node *node, const char *name)
{
	dom_string *value = attribute(node, name);

	if (value != NULL)
		dom_string_unref(value);
	return value != NULL;
}

/* exported interface documented in html/activation.h */
bool html_is_focusable(dom_node *node)
{
	dom_node_type type;

	if (dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE ||
			html_control_is_disabled(node))
		return false;

	switch (tag_of(node)) {
	case DOM_HTML_ELEMENT_TYPE_INPUT:
		return attribute_is(node, "type", "hidden") == false;
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_IFRAME:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
		return true;
	case DOM_HTML_ELEMENT_TYPE_A:
	case DOM_HTML_ELEMENT_TYPE_AREA:
		if (has_attribute(node, "href"))
			return true;
		break;
	default:
		break;
	}
	return has_attribute(node, "tabindex") ||
			attribute_is(node, "contenteditable", "true") ||
			attribute_is(node, "contenteditable", "");
}

/* exported interface documented in html/activation.h */
dom_node *html_focused(html_content *html)
{
	if (html->focus_node != NULL && html_node_is_in_document(html,
			html->focus_node) == false) {
		/* It was taken away, which fires nothing (HTML 2.1.4) */
		dom_node_unref(html->focus_node);
		html->focus_node = NULL;
	}
	return html->focus_node;
}

/* exported interface documented in html/activation.h */
struct textarea *html_text_of(dom_node *node)
{
	html_content *html = html_content_of_node(node);
	struct form_control *control = html != NULL ? control_of(html, node) :
			NULL;

	if (control == NULL || control->box == NULL ||
			(control->type != GADGET_TEXTAREA &&
			control->type != GADGET_TEXTBOX &&
			control->type != GADGET_PASSWORD))
		return NULL;
	return control->data.text.ta;
}

static void fire_focus(html_content *html, dom_node *node, const char *type,
		bool bubbles, dom_node *related)
{
	dom_string *iface, *name;
	dom_event *evt = NULL;
	bool go_on;

	if (dom_string_create_interned((const uint8_t *) type, strlen(type),
			&name) != DOM_NO_ERR)
		return;
	if (dom_string_create_interned((const uint8_t *) "UIEvent", 7,
			&iface) == DOM_NO_ERR) {
		if (dom_document_event_create_event(html->document, iface,
				&evt) != DOM_NO_ERR)
			evt = NULL;
		dom_string_unref(iface);
	}
	if (evt != NULL && dom_ui_event_init(evt, name, bubbles, false, NULL,
			0) == DOM_NO_ERR) {
		dom_event_set_related(evt, (dom_event_target *) related);
		dom_event_target_dispatch_event(node, evt, &go_on);
	}
	if (evt != NULL)
		dom_event_unref(evt);
	dom_string_unref(name);
}

/** Put the caret where the focus is, at the end of the text */
static void show_caret(html_content *html, dom_node *node)
{
	struct textarea *ta = node != NULL ? html_text_of(node) : NULL;
	const bool moving = html->focus_moving;

	html->focus_moving = true;
	if (html->focus_type == HTML_FOCUS_TEXTAREA &&
			html->focus_owner.textarea->gadget != NULL &&
			html->focus_owner.textarea->gadget->node != node) {
		struct textarea *left =
			html->focus_owner.textarea->gadget->data.text.ta;
		union html_focus_owner self = { .self = true };

		if (left != NULL) {
			textarea_clear_selection(left);
			textarea_set_caret(left, -1);
		}
		html_set_focus(html, HTML_FOCUS_SELF, self, true, 0, 0, 0,
				NULL);
	}
	if (ta != NULL && html->focus_type != HTML_FOCUS_TEXTAREA)
		textarea_set_range(ta, INT_MAX, INT_MAX);
	html->focus_moving = moving;
}

/* exported interface documented in html/activation.h */
void html_focus_show(html_content *html)
{
	if (html->focus_type == HTML_FOCUS_SELF && html_focused(html) != NULL)
		show_caret(html, html->focus_node);
}

/* exported interface documented in html/activation.h */
dom_node *html_focus_in_document_of(dom_node *node)
{
	html_content *html = html_content_of_node(node);

	return html != NULL ? html->focus_node : NULL;
}

/* exported interface documented in html/activation.h */
void html_autofocus(html_content *html)
{
	dom_node *root = (dom_node *) html->document;
	dom_node *node;

	if (html->focus_node != NULL)
		return;
	node = next_below(root, dom_node_ref(root));
	/* Only an element can be asked for an attribute */
	while (node != NULL && (html_is_focusable(node) == false ||
			has_attribute(node, "autofocus") == false))
		node = next_below(root, node);
	if (node != NULL) {
		html_focus_to(html, node);
		dom_node_unref(node);
	}
}

/* exported interface documented in html/activation.h */
void html_focus_to(html_content *html, dom_node *node)
{
	dom_node *old = html_focused(html);
	struct form_control *control;

	if (node == old)
		return;

	if (old != NULL)
		dom_node_ref(old);
	if (node != NULL)
		dom_node_ref(node);
	if (html->focus_node != NULL)
		dom_node_unref(html->focus_node);
	html->focus_node = node != NULL ? dom_node_ref(node) : NULL;
	if (old != NULL)
		html_state_changed(html, old, "focus");
	if (node != NULL)
		html_state_changed(html, node, "focus");
	show_caret(html, node);

	if (old != NULL) {
		control = control_of(html, old);
		if (control != NULL)
			html_commit_text(control);
		fire_focus(html, old, "blur", false, node);
		fire_focus(html, old, "focusout", true, node);
	}
	/* A handler can have moved it on */
	if (node != NULL && html->focus_node == node)
		fire_focus(html, node, "focus", false, old);
	if (node != NULL && html->focus_node == node)
		fire_focus(html, node, "focusin", true, old);

	if (old != NULL)
		dom_node_unref(old);
	if (node != NULL)
		dom_node_unref(node);
}

/** Move the focus to what the pointer was pressed on, or to nothing */
static void focus_by_pointer(html_content *html, dom_node *node)
{
	dom_node *n = dom_node_ref(node);

	while (n != NULL && html_is_focusable(n) == false) {
		dom_node *parent = above(n);

		dom_node_unref(n);
		n = parent;
	}
	html_focus_to(html, n);
	if (n != NULL)
		dom_node_unref(n);
}

/* exported interface documented in html/activation.h */
bool html_key_activates(html_content *html, uint32_t key)
{
	dom_node *node = html_focused(html);
	const bool enter = key == NS_KEY_NL || key == NS_KEY_CR;
	bool does;

	if (node == NULL || (!enter && key != ' '))
		return false;

	switch (tag_of(node)) {
	case DOM_HTML_ELEMENT_TYPE_A:
	case DOM_HTML_ELEMENT_TYPE_AREA:
		does = enter;
		break;
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
		does = true;
		break;
	case DOM_HTML_ELEMENT_TYPE_INPUT:
		does = attribute_is(node, "type", "checkbox") ||
				attribute_is(node, "type", "radio") ?
				!enter : attribute_is(node, "type", "submit") ||
				attribute_is(node, "type", "button") ||
				attribute_is(node, "type", "reset") ||
				attribute_is(node, "type", "image");
		break;
	default:
		does = false;
		break;
	}
	if (does) {
		dom_node_ref(node);
		html_synthetic_click(node);
		dom_node_unref(node);
	}
	return does;
}

/**
 * The window of a page: the one it is shown in, or while it still loads (and
 * its script runs) the one it loads in, which html_open has not given it yet
 */
static struct browser_window *window_of(html_content *html)
{
	struct browser_window *bw = NULL;
	union content_msg_data msg;

	if (html->bw != NULL)
		return html->bw;
	msg.window = &bw;
	content_broadcast(&html->base, CONTENT_MSG_GETWINDOW, &msg);
	return bw;
}

/* ── Forms ────────────────────────────────────────────────────────────── */

/* exported interface documented in html/activation.h */
void html_submit(dom_node *node, dom_node *submitter, bool ask)
{
	html_content *html = html_content_of_node(node);
	struct form *forms, *form, *prev;
	struct form_control button;
	struct browser_window *bw, *target;
	dom_hubbub_encoding_source source;
	const char *encoding;
	dom_string *override;
	nsurl *action = NULL;
	nserror res;

	if (ask && fire_generic_dom_event(corestring_dom_submit, node,
			true, true) == false)
		return;

	if (html == NULL || (bw = window_of(html)) == NULL)
		return;
	encoding = html->encoding;
	if (encoding == NULL && html->parser != NULL)
		/* it is still parsed */
		encoding = dom_hubbub_parser_get_encoding(html->parser,
				&source);

	/* Read the form as it is now: script may have made or changed it.
	 * One that is not in the document is not found (HTML 4.10.21.3). */
	forms = html_forms_get_forms(encoding,
			(dom_html_document *) html->document);
	for (form = forms; form != NULL && form->node != node;
	     form = form->prev)
		;

	if (form != NULL) {
		override = submitter != NULL ?
				attribute(submitter, "formaction") : NULL;
		if (override != NULL) {
			res = nsurl_join(html->base_url,
					dom_string_data(override), &action);
			dom_string_unref(override);
		} else if (form->action == NULL || form->action[0] == '\0') {
			action = nsurl_ref(content_get_url(&html->base));
			res = NSERROR_OK;
		} else {
			res = nsurl_join(html->base_url, form->action, &action);
		}

		if (res == NSERROR_OK) {
			free(form->action);
			form->action = strdup(nsurl_access(action));
			nsurl_unref(action);

			memset(&button, 0, sizeof(button));
			button.node = submitter;
			target = browser_window_find_target(bw,
					form->target, 0);
			if (form->action != NULL && target != NULL)
				res = form_submit(content_get_url(&html->base),
						target, form,
						submitter != NULL ?
						&button : NULL);
		}
		if (res != NSERROR_OK)
			NSLOG(netsurf, INFO, "form not submitted: %d", res);
	}

	for (form = forms; form != NULL; form = prev) {
		prev = form->prev;
		form_free(form);
	}
}

/* exported interface documented in html/activation.h */
void html_reset(dom_node *form)
{
	dom_node *root, *node;

	if (fire_generic_dom_event(corestring_dom_reset, form, true, true) ==
			false)
		return;

	root = root_of(form);
	node = next_below(root, dom_node_ref(root));
	while (node != NULL) {
		dom_html_element_type tag = tag_of(node);
		dom_node *owner = NULL;

		if (tag == DOM_HTML_ELEMENT_TYPE_INPUT ||
				tag == DOM_HTML_ELEMENT_TYPE_TEXTAREA)
			owner = form_of(node);

		if (owner == form && tag == DOM_HTML_ELEMENT_TYPE_INPUT) {
			bool checked;

			dom_html_input_element_reset(
					(dom_html_input_element *) node);
			checked = is_checked(node);
			if (checked || attribute_is(node, "type", "checkbox") ||
					attribute_is(node, "type", "radio")) {
				html_input_set_checked(node, checked);
				dom_html_input_element_reset(
					(dom_html_input_element *) node);
			}
			html_control_value_changed(node);
		} else if (owner == form &&
				tag == DOM_HTML_ELEMENT_TYPE_TEXTAREA) {
			dom_string *value = NULL;

			dom_html_text_area_element_get_default_value(
					(dom_html_text_area_element *) node,
					&value);
			dom_html_text_area_element_set_value(
					(dom_html_text_area_element *) node,
					value);
			if (value != NULL)
				dom_string_unref(value);
			html_control_value_changed(node);
		}
		if (owner != NULL)
			dom_node_unref(owner);
		node = next_below(root, node);
	}
	dom_node_unref(root);
}

/* ── Clicks ───────────────────────────────────────────────────────────── */

/** The nearest element from a node up that a click does something to */
static dom_node *activated_by(dom_node *node)
{
	dom_node *n = dom_node_ref(node);

	while (n != NULL) {
		dom_node *parent;
		dom_string *href;

		switch (tag_of(n)) {
		case DOM_HTML_ELEMENT_TYPE_INPUT:
		case DOM_HTML_ELEMENT_TYPE_BUTTON:
		case DOM_HTML_ELEMENT_TYPE_SELECT:
		case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
		case DOM_HTML_ELEMENT_TYPE_LABEL:
			return n;
		case DOM_HTML_ELEMENT_TYPE_A:
		case DOM_HTML_ELEMENT_TYPE_AREA:
			href = attribute(n, "href");
			if (href != NULL) {
				dom_string_unref(href);
				return n;
			}
			break;
		default:
			break;
		}

		parent = above(n);
		dom_node_unref(n);
		n = parent;
	}
	return NULL;
}

/** The control a label is for, with a reference, or NULL */
static dom_node *labelled_by(dom_node *label)
{
	dom_string *id = attribute(label, "for");
	dom_node *node;

	if (id != NULL) {
		node = element_by_id(label, id);
		dom_string_unref(id);
		return node;
	}

	node = next_below(label, dom_node_ref(label));
	while (node != NULL) {
		switch (tag_of(node)) {
		case DOM_HTML_ELEMENT_TYPE_INPUT:
		case DOM_HTML_ELEMENT_TYPE_BUTTON:
		case DOM_HTML_ELEMENT_TYPE_SELECT:
		case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
			return node;
		default:
			break;
		}
		node = next_below(label, node);
	}
	return NULL;
}

/* exported interface documented in html/activation.h */
nsurl *html_link_at(dom_node *node)
{
	html_content *html = html_content_of_node(node);
	dom_node *link = activated_by(node);
	dom_string *href = link != NULL ? attribute(link, "href") : NULL;
	nsurl *url = NULL;

	if (html != NULL && href != NULL && nsurl_join(html->base_url,
			dom_string_data(href), &url) != NSERROR_OK)
		url = NULL;
	if (href != NULL)
		dom_string_unref(href);
	if (link != NULL)
		dom_node_unref(link);
	return url;
}

static void follow(dom_node *link)
{
	html_content *html = html_content_of_node(link);
	dom_string *href = attribute(link, "href");
	dom_string *target = attribute(link, "target");
	struct browser_window *bw;
	lwc_string *scheme;
	nsurl *url;
	bool js;

	if (html != NULL && (bw = window_of(html)) != NULL && href != NULL &&
			nsurl_join(html->base_url, dom_string_data(href),
					&url) == NSERROR_OK) {
		scheme = nsurl_get_component(url, NSURL_SCHEME);
		js = scheme == corestring_lwc_javascript;
		if (scheme != NULL)
			lwc_string_unref(scheme);

		if (js) {
			lwc_string *path = nsurl_get_component(url, NSURL_PATH);

			if (path != NULL) {
				html_exec(&html->base, lwc_string_data(path),
						lwc_string_length(path));
				lwc_string_unref(path);
			}
		} else {
			bw = browser_window_find_target(bw,
					target != NULL ?
					dom_string_data(target) :
					html->base_target, 0);
			if (bw != NULL)
				browser_window_navigate(bw, url,
						content_get_url(&html->base),
						BW_NAVIGATE_HISTORY,
						NULL, NULL, NULL);
		}
		nsurl_unref(url);
	}

	if (href != NULL)
		dom_string_unref(href);
	if (target != NULL)
		dom_string_unref(target);
}

/* exported interface documented in html/activation.h */
bool html_click(dom_node *node, dom_event *evt, bool follow_link)
{
	dom_node *active = activated_by(node);
	dom_html_element_type tag = tag_of(active);
	dom_node *was_checked = NULL;
	dom_string *type = NULL;
	bool checkbox = false, radio = false, before = false;
	bool go_on = true;
	const char *kind = "";

	if (active != NULL && html_control_is_disabled(active)) {
		dom_node_unref(active);
		active = NULL;
		tag = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
	}

	if (tag == DOM_HTML_ELEMENT_TYPE_INPUT ||
			tag == DOM_HTML_ELEMENT_TYPE_BUTTON) {
		type = attribute(active, "type");
		kind = type != NULL ? dom_string_data(type) : "";
		if (tag == DOM_HTML_ELEMENT_TYPE_INPUT) {
			checkbox = strcasecmp(kind, "checkbox") == 0;
			radio = strcasecmp(kind, "radio") == 0;
		} else if (strcasecmp(kind, "button") != 0 &&
				strcasecmp(kind, "reset") != 0) {
			kind = "submit"; /* a button's default */
		}
	}

	/* The state changes before the event, so that its handlers see the new
	 * one, and back if they prevent it (HTML 4.10.5.1.15 and .16) */
	if (checkbox || radio) {
		before = is_checked(active);
		if (radio)
			was_checked = checked_in_group(active);
		html_input_set_checked(active, radio || before == false);
	}

	if (dom_event_target_dispatch_event(node, evt, &go_on) != DOM_NO_ERR)
		go_on = true;

	if (checkbox || radio) {
		if (go_on == false) {
			html_input_set_checked(active, before);
			if (was_checked != NULL)
				html_input_set_checked(was_checked, true);
		} else if (is_checked(active) != before) {
			html_fire_input_change(active);
		}
	} else if (go_on && active != NULL) {
		dom_node *other = NULL;

		if (strcasecmp(kind, "submit") == 0 ||
				(tag == DOM_HTML_ELEMENT_TYPE_INPUT &&
				strcasecmp(kind, "image") == 0)) {
			other = form_of(active);
			if (other != NULL)
				html_submit(other, active, true);
		} else if (strcasecmp(kind, "reset") == 0) {
			other = form_of(active);
			if (other != NULL)
				html_reset(other);
		} else if (tag == DOM_HTML_ELEMENT_TYPE_LABEL) {
			other = labelled_by(active);
			if (other != NULL &&
					html_control_is_disabled(other) ==
					false)
				html_synthetic_click(other);
		} else if (follow_link && (tag == DOM_HTML_ELEMENT_TYPE_A ||
				tag == DOM_HTML_ELEMENT_TYPE_AREA)) {
			follow(active);
		}
		if (other != NULL)
			dom_node_unref(other);
	}

	if (was_checked != NULL)
		dom_node_unref(was_checked);
	if (type != NULL)
		dom_string_unref(type);
	if (active != NULL)
		dom_node_unref(active);

	return go_on;
}

/* exported interface documented in html/activation.h */
bool html_synthetic_click(dom_node *node)
{
	dom_document *doc = NULL;
	dom_event *evt;
	bool go_on = true;

	if (dom_node_get_owner_document(node, &doc) != DOM_NO_ERR ||
			doc == NULL)
		return true;

	evt = mouse_event(doc, corestring_dom_click, true, true, 0, 0, 0,
			NULL);
	dom_node_unref(doc);
	if (evt != NULL) {
		dom_event_set_is_trusted(evt, false);
		go_on = html_click(node, evt, true);
		dom_event_unref(evt);
	}
	return go_on;
}
