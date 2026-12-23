/*
 * Copyright 2010 Michael Drake <tlsa@netsurf-browser.org>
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
 * Implementation of HTML content DOM event handling.
 */

#include <string.h>
#include <strings.h>

#include "utils/config.h"
#include "utils/utils.h"
#include "utils/corestrings.h"
#include "utils/nsoption.h"
#include "utils/log.h"
#include "utils/ascii.h"
#include "utils/string.h"
#include "utils/nsurl.h"
#include "content/content.h"
#include "javascript/js.h"

#include "netsurf/bitmap.h"

#include "html/html.h"
#include "html/private.h"
#include "html/object.h"
#include "html/css.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/form_internal.h"
#include "html/dom_event.h"
#include "html/range.h"
#include "html/rebuild.h"
#include "html/image_events.h"
#include "html/image_source.h"


/**
 * process a base element being inserted into the DOM
 *
 * \param htmlc The html content containing the DOM
 * \param node The DOM node being inserted
 * \return NSERROR_OK on success else appropriate error code
 */
static bool html_process_inserted_base(html_content *htmlc, dom_node *node)
{
	dom_exception exc; /* returned by libdom functions */
	dom_string *atr_string;

	/* get href attribute if present */
	exc = dom_element_get_attribute(node, corestring_dom_href, &atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		nsurl *url;
		nserror error;

		/* get url from string */
		error = nsurl_create(dom_string_data(atr_string), &url);
		dom_string_unref(atr_string);
		if (error == NSERROR_OK) {
			if (htmlc->base_url != NULL) {
				nsurl_unref(htmlc->base_url);
			}
			htmlc->base_url = url;
		}
	}


	/* get target attribute if present and not already set */
	if (htmlc->base_target != NULL) {
		return true;
	}

	exc = dom_element_get_attribute(node,
					corestring_dom_target,
					&atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		/* Validation rules from the HTML5 spec for the base element:
		 *  The target must be one of _blank, _self, _parent, or
		 *  _top or any identifier which does not begin with an
		 *  underscore
		 */
		if (*dom_string_data(atr_string) != '_' ||
				dom_string_caseless_lwc_isequal(atr_string,
						corestring_lwc__blank) ||
				dom_string_caseless_lwc_isequal(atr_string,
						corestring_lwc__self) ||
				dom_string_caseless_lwc_isequal(atr_string,
						corestring_lwc__parent) ||
				dom_string_caseless_lwc_isequal(atr_string,
						corestring_lwc__top)) {
			htmlc->base_target = strdup(dom_string_data(atr_string));
		}
		dom_string_unref(atr_string);
	}

	return true;
}



/**
 * process a LINK element being inserted into the DOM
 *
 * \note only the http-equiv attribute for refresh is currently considered
 *
 * \param htmlc The html content containing the DOM
 * \param n The DOM node being inserted
 * \return NSERROR_OK on success else appropriate error code
 */
static bool html_process_inserted_link(html_content *c, dom_node *node)
{
	struct content_rfc5988_link link; /* the link added to the content */
	dom_exception exc; /* returned by libdom functions */
	dom_string *atr_string;
	nserror error;

	/* Handle stylesheet loading */
	html_css_process_link(c, (dom_node *)node);

	/* try Generic link handling */

	memset(&link, 0, sizeof(struct content_rfc5988_link));

	/* check that the relation exists - w3c spec says must be present */
	exc = dom_element_get_attribute(node, corestring_dom_rel, &atr_string);
	if ((exc != DOM_NO_ERR) || (atr_string == NULL)) {
		return false;
	}
	/* get a lwc string containing the link relation */
	exc = dom_string_intern(atr_string, &link.rel);
	dom_string_unref(atr_string);
	if (exc != DOM_NO_ERR) {
		return false;
	}

	/* check that the href exists - w3c spec says must be present */
	exc = dom_element_get_attribute(node, corestring_dom_href, &atr_string);
	if ((exc != DOM_NO_ERR) || (atr_string == NULL)) {
		lwc_string_unref(link.rel);
		return false;
	}

	/* get nsurl */
	error = nsurl_join(c->base_url, dom_string_data(atr_string),
			&link.href);
	dom_string_unref(atr_string);
	if (error != NSERROR_OK) {
		lwc_string_unref(link.rel);
		return false;
	}

	/* look for optional properties -- we don't care if internment fails */

	exc = dom_element_get_attribute(node,
			corestring_dom_hreflang, &atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		/* get a lwc string containing the href lang */
		(void)dom_string_intern(atr_string, &link.hreflang);
		dom_string_unref(atr_string);
	}

	exc = dom_element_get_attribute(node,
			corestring_dom_type, &atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		/* get a lwc string containing the type */
		(void)dom_string_intern(atr_string, &link.type);
		dom_string_unref(atr_string);
	}

	exc = dom_element_get_attribute(node,
			corestring_dom_media, &atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		/* get a lwc string containing the media */
		(void)dom_string_intern(atr_string, &link.media);
		dom_string_unref(atr_string);
	}

	exc = dom_element_get_attribute(node,
			corestring_dom_sizes, &atr_string);
	if ((exc == DOM_NO_ERR) && (atr_string != NULL)) {
		/* get a lwc string containing the sizes */
		(void)dom_string_intern(atr_string, &link.sizes);
		dom_string_unref(atr_string);
	}

	/* add to content */
	content__add_rfc5988_link(&c->base, &link);

	lwc_string_unref(link.sizes);
	lwc_string_unref(link.media);
	lwc_string_unref(link.type);
	lwc_string_unref(link.hreflang);

	nsurl_unref(link.href);
	lwc_string_unref(link.rel);

	return true;
}


/* exported interface documented in html/dom_event.h */
bool html_node_is_in_document(html_content *htmlc, dom_node *node)
{
	return htmlc->document != NULL && dom_node_includes(
			(dom_node *) htmlc->document, node);
}


/**
 * process a META element being inserted into the DOM
 *
 * \note only the http-equiv attribute for refresh is currently considered
 *
 * \param htmlc The html content containing the DOM
 * \param n The DOM node being inserted
 * \return NSERROR_OK on success else appropriate error code
 */
static nserror html_process_inserted_meta(html_content *c, dom_node *n)
{
	union content_msg_data msg_data;
	const char *url, *end, *refresh = NULL;
	char *new_url;
	char quote = '\0';
	dom_string *equiv, *content;
	dom_exception exc;
	nsurl *nsurl;
	nserror error = NSERROR_OK;

	if (c->refresh) {
		/* refresh already delt with */
		return NSERROR_OK;
	}

	exc = dom_element_get_attribute(n, corestring_dom_http_equiv, &equiv);
	if (exc != DOM_NO_ERR) {
		return NSERROR_DOM;
	}

	if (equiv == NULL) {
		return NSERROR_OK;
	}

	if (!dom_string_caseless_lwc_isequal(equiv, corestring_lwc_refresh)) {
		dom_string_unref(equiv);
		return NSERROR_OK;
	}

	dom_string_unref(equiv);

	exc = dom_element_get_attribute(n, corestring_dom_content, &content);
	if (exc != DOM_NO_ERR) {
		return NSERROR_DOM;
	}

	if (content == NULL) {
		return NSERROR_OK;
	}

	end = dom_string_data(content) + dom_string_byte_length(content);

	/* content  := *LWS intpart fracpart? *LWS [';' *LWS *1url *LWS]
	 * intpart  := 1*DIGIT
	 * fracpart := 1*('.' | DIGIT)
	 * url      := "url" *LWS '=' *LWS (url-nq | url-sq | url-dq)
	 * url-nq   := *urlchar
	 * url-sq   := "'" *(urlchar | '"') "'"
	 * url-dq   := '"' *(urlchar | "'") '"'
	 * urlchar  := [#x9#x21#x23-#x26#x28-#x7E] | nonascii
	 * nonascii := [#x80-#xD7FF#xE000-#xFFFD#x10000-#x10FFFF]
	 */

	url = dom_string_data(content);

	/* *LWS */
	while (url < end && ascii_is_space(*url)) {
		url++;
	}

	/* intpart */
	if (url == end || (*url < '0' || '9' < *url)) {
		/* Empty content, or invalid timeval */
		dom_string_unref(content);
		return NSERROR_OK;
	}

	msg_data.delay = (int) strtol(url, &new_url, 10);
	/* a very small delay and self-referencing URL can cause a loop
	 * that grinds machines to a halt. To prevent this we set a
	 * minimum refresh delay of 1s. */
	if (msg_data.delay < 1) {
		msg_data.delay = 1;
	}

	url = new_url;

	/* fracpart? (ignored, as delay is integer only) */
	while (url < end && (('0' <= *url && *url <= '9') ||
			*url == '.')) {
		url++;
	}

	/* *LWS */
	while (url < end && ascii_is_space(*url)) {
		url++;
	}

	/* ';' */
	if (url < end && *url == ';')
		url++;

	/* *LWS */
	while (url < end && ascii_is_space(*url)) {
		url++;
	}

	if (url == end) {
		/* Just delay specified, so refresh current page */
		dom_string_unref(content);

		c->base.refresh = nsurl_ref(content_get_url(&c->base));

		content_broadcast(&c->base, CONTENT_MSG_REFRESH, &msg_data);

		return NSERROR_OK;
	}

	/* "url" */
	if (url <= end - 3) {
		if (strncasecmp(url, "url", 3) == 0) {
			url += 3;
		} else {
			/* Unexpected input, ignore this header */
			dom_string_unref(content);
			return NSERROR_OK;
		}
	} else {
		/* Insufficient input, ignore this header */
		dom_string_unref(content);
		return NSERROR_OK;
	}

	/* *LWS */
	while (url < end && ascii_is_space(*url)) {
		url++;
	}

	/* '=' */
	if (url < end) {
		if (*url == '=') {
			url++;
		} else {
			/* Unexpected input, ignore this header */
			dom_string_unref(content);
			return NSERROR_OK;
		}
	} else {
		/* Insufficient input, ignore this header */
		dom_string_unref(content);
		return NSERROR_OK;
	}

	/* *LWS */
	while (url < end && ascii_is_space(*url)) {
		url++;
	}

	/* '"' or "'" */
	if (url < end && (*url == '"' || *url == '\'')) {
		quote = *url;
		url++;
	}

	/* Start of URL */
	refresh = url;

	if (quote != 0) {
		/* url-sq | url-dq */
		while (url < end && *url != quote)
			url++;
	} else {
		/* url-nq */
		while (url < end && !ascii_is_space(*url))
			url++;
	}

	/* '"' or "'" or *LWS (we don't care) */
	if (url > refresh) {
		/* There's a URL */
		new_url = strndup(refresh, url - refresh);
		if (new_url == NULL) {
			dom_string_unref(content);
			return NSERROR_NOMEM;
		}

		error = nsurl_join(c->base_url, new_url, &nsurl);
		if (error == NSERROR_OK) {
			/* broadcast valid refresh url */

			c->base.refresh = nsurl;

			content_broadcast(&c->base,
					  CONTENT_MSG_REFRESH,
					  &msg_data);
			c->refresh = true;
		}

		free(new_url);

	}

	dom_string_unref(content);

	return error;
}


/**
 * Process title element being inserted into the DOM.
 *
 * https://html.spec.whatwg.org/multipage/semantics.html#the-title-element
 *
 * \param htmlc The html content containing the DOM
 * \param node The DOM node being inserted
 * \return NSERROR_OK on success else appropriate error code
 */
static nserror html_process_inserted_title(html_content *htmlc, dom_node *node)
{
	if (htmlc->title == NULL) {
		/* only the first title is considered */
		htmlc->title = dom_node_ref(node);
	}
	return NSERROR_OK;
}


/** process title node */
static bool html_process_title(html_content *c, dom_node *node)
{
	dom_exception exc; /* returned by libdom functions */
	dom_string *title;
	char *title_str;
	bool success;

	exc = dom_node_get_text_content(node, &title);
	if ((exc != DOM_NO_ERR) || (title == NULL)) {
		return false;
	}

	title_str = squash_whitespace(dom_string_data(title));
	dom_string_unref(title);

	if (title_str == NULL) {
		return false;
	}

	success = content__set_title(&c->base, title_str);

	free(title_str);

	return success;
}


/**
 * Deal with input elements being modified by resyncing their gadget
 * if they have one.
 */
static void html_texty_element_update(html_content *htmlc, dom_node *node)
{
	struct box *box = box_for_node(node);
	if (box == NULL) {
		return; /* No Box (yet?) so no gadget to update */
	}
	if (box->gadget == NULL) {
		return; /* No gadget yet (under construction perhaps?) */
	}
	form_gadget_sync_with_dom(box->gadget);
	/* And schedule a redraw for the box */
	html__redraw_a_box(htmlc, box);
}


/**
 * Do what an element does on becoming part of the document
 *
 * An element that script made and has not put there does nothing yet.
 */
static void html_process_inserted(html_content *htmlc, dom_node *node)
{
	dom_html_element_type tag_type;

	if (dom_html_element_get_tag_type(node, &tag_type) != DOM_NO_ERR)
		return;

	switch (tag_type) {
	case DOM_HTML_ELEMENT_TYPE_BASE:
	case DOM_HTML_ELEMENT_TYPE_IFRAME:
	case DOM_HTML_ELEMENT_TYPE_IMG:
	case DOM_HTML_ELEMENT_TYPE_LINK:
	case DOM_HTML_ELEMENT_TYPE_META:
	case DOM_HTML_ELEMENT_TYPE_STYLE:
	case DOM_HTML_ELEMENT_TYPE_SCRIPT:
	case DOM_HTML_ELEMENT_TYPE_TITLE:
		if (html_node_is_in_document(htmlc, node) == false)
			return;
		break;
	default:
		return;
	}

	/* What says something of the document says nothing in a shadow tree */
	if ((tag_type == DOM_HTML_ELEMENT_TYPE_BASE ||
			tag_type == DOM_HTML_ELEMENT_TYPE_META ||
			tag_type == DOM_HTML_ELEMENT_TYPE_TITLE) &&
			dom_node_containing_shadow_root(node) != NULL)
		return;

	switch (tag_type) {
	case DOM_HTML_ELEMENT_TYPE_BASE:
		html_process_inserted_base(htmlc, node);
		break;

	case DOM_HTML_ELEMENT_TYPE_IFRAME:
		/* its window at once, also in a page that loads */
		html_iframe_window(node, true);
		break;

	case DOM_HTML_ELEMENT_TYPE_IMG:
		if (js_is_running())
			html_image_changed(htmlc, node, false);
		else
			html_image_update(htmlc, node);
		break;

	case DOM_HTML_ELEMENT_TYPE_LINK:
		html_process_inserted_link(htmlc, node);
		break;

	case DOM_HTML_ELEMENT_TYPE_META:
		html_process_inserted_meta(htmlc, node);
		break;

	case DOM_HTML_ELEMENT_TYPE_STYLE:
		if (nsoption_bool(author_level_css)) {
			html_css_update_style(htmlc, node);
		}
		break;

	case DOM_HTML_ELEMENT_TYPE_SCRIPT:
		html_script_inserted(htmlc, node);
		break;

	case DOM_HTML_ELEMENT_TYPE_TITLE:
		if (htmlc->title == NULL) {
			html_process_inserted_title(htmlc, node);
			html_process_title(htmlc, node);
		}
		break;

	default:
		break;
	}
}


/** Tell script of a change, if it may observe the document */
static void tell_script(html_content *htmlc, const struct js_mutation *m)
{
	if (htmlc->jsthread != NULL)
		js_document_changed(htmlc->jsthread, m);
}


/** Pass on that a node was put into another or is taken out of it */
/** A child of a picture element came or is going, or a source in one changed */
static void html_picture_child_changed(html_content *htmlc, dom_node *parent,
		dom_node *child)
{
	if (html_element_is_named(parent, "picture") == false)
		return;
	if (html_element_is_named(child, "img"))
		html_image_changed(htmlc, child, true);
	else if (html_element_is_named(child, "source"))
		html_picture_changed(htmlc, parent);
}


static void tell_of_child(html_content *htmlc, struct dom_event *evt,
		bool inserted)
{
	dom_event_target *node = NULL;
	dom_node *parent = NULL;
	dom_node_type type;

	if (dom_event_get_target(evt, &node) != DOM_NO_ERR || node == NULL)
		return;
	/* an attribute is told of as DOMAttrModified too */
	if (dom_node_get_node_type(node, &type) == DOM_NO_ERR &&
			type != DOM_ATTRIBUTE_NODE) {
		dom_mutation_event_get_related_node(evt, &parent);
		if (parent != NULL) {
			struct js_mutation m = {
				.kind = JS_MUTATION_CHILDREN,
				.target = parent,
				.child = (dom_node *) node,
				.added = inserted
			};

			if (inserted)
				html_ranges_child_added(parent, m.child);
			else
				html_ranges_child_going(parent, m.child);
			tell_script(htmlc, &m);
			html_child_changed(htmlc, parent, (dom_node *) node,
					inserted);
			html_picture_child_changed(htmlc, parent,
					(dom_node *) node);
			dom_node_unref(parent);
		}
	}
	dom_node_unref(node);
}


/**
 * callback for DOMNodeInserted end type
 */
static void
dom_default_action_DOMNodeInserted_cb(struct dom_event *evt, void *pw)
{
	dom_event_target *node;
	dom_node_type type;
	dom_exception exc;
	html_content *htmlc = pw;

	tell_of_child(htmlc, evt, true);

	exc = dom_event_get_target(evt, &node);
	if ((exc != DOM_NO_ERR) || (node == NULL)) {
		/* failed to obtain the event target node */
		return;
	}

	exc = dom_node_get_node_type(node, &type);
	if ((exc == DOM_NO_ERR) && (type == DOM_ELEMENT_NODE)) {
		/* an element node has been inserted */
		html_process_inserted(htmlc, (dom_node *)node);

		if (htmlc->enable_scripting) {
			/* ensure javascript context is available */
			if (htmlc->jsthread == NULL) {
				union content_msg_data msg_data;

				msg_data.jsthread = &htmlc->jsthread;
				content_broadcast(&htmlc->base,
						  CONTENT_MSG_GETTHREAD,
						  &msg_data);
				NSLOG(netsurf, INFO,
				      "javascript context: %p (htmlc: %p)",
				      htmlc->jsthread,
				      htmlc);
			}
			if (htmlc->jsthread != NULL) {
				js_handle_new_element(htmlc->jsthread,
						      (dom_element *) node);
			}
		}
	}
	dom_node_unref(node);
}


/**
 * callback for DOMNodeInsertedIntoDocument end type
 *
 * This tells of the elements below one that was inserted, wherever that is.
 */
static void
dom_default_action_DOMNodeInsertedIntoDocument_cb(struct dom_event *evt,
						  void *pw)
{
	html_content *htmlc = pw;
	dom_event_target *node;
	dom_node_type type;
	dom_exception exc;

	exc = dom_event_get_target(evt, &node);
	if ((exc == DOM_NO_ERR) && (node != NULL)) {
		exc = dom_node_get_node_type(node, &type);
		if ((exc == DOM_NO_ERR) && (type == DOM_ELEMENT_NODE)) {
			html_process_inserted(htmlc, (dom_node *)node);
		}
		dom_node_unref(node);
	}
}


/**
 * callback for DOMSubtreeModified end type
 */
static void
dom_default_action_DOMSubtreeModified_cb(struct dom_event *evt, void *pw)
{
	dom_event_target *node;
	dom_node_type type;
	dom_exception exc;
	html_content *htmlc = pw;

	exc = dom_event_get_target(evt, &node);
	if ((exc == DOM_NO_ERR) && (node != NULL)) {
		struct js_mutation m = {
			.kind = JS_MUTATION_DONE, .target = (dom_node *) node
		};

		tell_script(htmlc, &m);
		if (htmlc->title == (dom_node *)node) {
			/* Node is our title node */
			html_process_title(htmlc, (dom_node *)node);
			dom_node_unref(node);
			return;
		}

		exc = dom_node_get_node_type(node, &type);
		if ((exc == DOM_NO_ERR) && (type == DOM_ELEMENT_NODE)) {
			/* an element node has been modified */
			dom_html_element_type tag_type;

			exc = dom_html_element_get_tag_type(node, &tag_type);
			if (exc != DOM_NO_ERR) {
				tag_type = DOM_HTML_ELEMENT_TYPE__UNKNOWN;
			}

			switch (tag_type) {
			case DOM_HTML_ELEMENT_TYPE_STYLE:
				if (nsoption_bool(author_level_css) &&
						html_node_is_in_document(htmlc,
						(dom_node *)node)) {
					html_css_update_style(htmlc,
							(dom_node *)node);
				}
				break;
			case DOM_HTML_ELEMENT_TYPE_LINK:
				if (html_node_is_in_document(htmlc,
						(dom_node *) node))
					html_css_process_link(htmlc,
							(dom_node *) node);
				break;
			case DOM_HTML_ELEMENT_TYPE_IMG:
				/* The parser sets src before it inserts the
				 * element, which then starts the fetch */
				if (htmlc->parse_completed || js_is_running())
					html_image_changed(htmlc,
							(dom_node *)node, false);
				break;
			case DOM_HTML_ELEMENT_TYPE_SCRIPT:
				/* e.g. its src set after it was inserted */
				if (html_node_is_in_document(htmlc,
						(dom_node *)node))
					html_script_inserted(htmlc,
							(dom_node *)node);
				break;
			case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
			case DOM_HTML_ELEMENT_TYPE_INPUT:
				html_texty_element_update(htmlc, (dom_node *)node);
				fallthrough;
			default:
				break;
			}
		}
		dom_node_unref(node);
	}
}


/** Whether an attribute of an img element says which image it has */
static bool is_image_attribute(dom_string *name)
{
	return dom_string_caseless_isequal(name, corestring_dom_src) ||
			dom_string_caseless_isequal(name, corestring_dom_srcset) ||
			dom_string_caseless_isequal(name, corestring_dom_sizes);
}


/** callback for DOMAttrModified end type */
static void
dom_default_action_DOMAttrModified_cb(struct dom_event *evt, void *pw)
{
	dom_event_target *node = NULL;
	dom_string *name = NULL, *prev = NULL, *next = NULL, *ns = NULL;
	dom_node *attr = NULL;
	struct js_mutation m = { .kind = JS_MUTATION_ATTRIBUTE };
	html_content *htmlc = pw;

	if (dom_event_get_target(evt, &node) != DOM_NO_ERR || node == NULL)
		return;
	dom_mutation_event_get_attr_name(evt, &name);
	dom_mutation_event_get_prev_value(evt, &prev);
	dom_mutation_event_get_new_value(evt, &next);

	dom_mutation_event_get_related_node(evt, &attr);
	if (attr != NULL) {
		dom_node_get_namespace(attr, &ns);
		dom_node_unref(attr);
	}

	m.target = (dom_node *) node;
	m.name = name;
	m.ns = ns;
	m.old = prev;
	m.value = next;
	if (name != NULL)
		tell_script(htmlc, &m);
	html_attribute_changed(htmlc, (dom_node *) node, name, prev, next);
	if (name != NULL && js_is_running() && is_image_attribute(name) &&
			html_element_is_named((dom_node *) node, "img"))
		html_image_changed(htmlc, (dom_node *) node, true);
	else if (html_element_is_named((dom_node *) node, "source")) {
		dom_node *picture = html_picture_of((dom_node *) node);

		if (picture != NULL) {
			html_picture_changed(htmlc, picture);
			dom_node_unref(picture);
		}
	}

	if (ns != NULL)
		dom_string_unref(ns);

	if (name != NULL)
		dom_string_unref(name);
	if (prev != NULL)
		dom_string_unref(prev);
	if (next != NULL)
		dom_string_unref(next);
	dom_node_unref(node);
}


/** callback for DOMCharacterDataModified end type */
static void
dom_default_action_DOMCharacterDataModified_cb(struct dom_event *evt, void *pw)
{
	dom_event_target *node = NULL;

	if (dom_event_get_target(evt, &node) == DOM_NO_ERR && node != NULL) {
		struct js_mutation m = {
			.kind = JS_MUTATION_TEXT, .target = (dom_node *) node
		};

		dom_mutation_event_get_prev_value(evt, &m.old);
		html_ranges_data_changing(m.target, m.old);
		tell_script(pw, &m);
		if (m.old != NULL)
			dom_string_unref(m.old);
		html_text_changed(pw, (dom_node *) node);
		dom_node_unref(node);
	}
}


/** callback for DOMNodeRemoved end type */
static void
dom_default_action_DOMNodeRemoved_cb(struct dom_event *evt, void *pw)
{
	dom_event_target *node = NULL;
	dom_node_type type;

	if (dom_event_get_target(evt, &node) == DOM_NO_ERR && node != NULL) {
		if (dom_node_get_node_type(node, &type) == DOM_NO_ERR &&
				type == DOM_ELEMENT_NODE)
			html_css_node_removed(pw, (dom_node *) node);
		dom_node_unref(node);
	}
	tell_of_child(pw, evt, false);
}


/**
 * callback for default action finished
 */
static void
dom_default_action_finished_cb(struct dom_event *evt, void *pw)
{
	html_content *htmlc = pw;
	dom_string *type = NULL;

	if (htmlc->jsthread != NULL)
		js_event_cleanup(htmlc->jsthread, evt);

	if (dom_event_get_type(evt, &type) != DOM_NO_ERR || type == NULL)
		return;
	if (dom_string_isequal(type, corestring_dom_DOMSubtreeModified)) {
		struct js_mutation m = { .kind = JS_MUTATION_OVER };
		dom_event_target *node = NULL;

		/* the last event of a change: script that reacts to it can
		 * change the document from here on */
		dom_event_get_target(evt, &node);
		m.target = (dom_node *) node;
		if (node != NULL) {
			tell_script(htmlc, &m);
			dom_node_unref(node);
		}
	}
	dom_string_unref(type);
}


static bool is_media(dom_node *node)
{
	dom_string *name = NULL;
	bool media;

	if (dom_node_get_node_name(node, &name) != DOM_NO_ERR || name == NULL)
		return false;
	media = strcasecmp(dom_string_data(name), "video") == 0 ||
			strcasecmp(dom_string_data(name), "audio") == 0;
	dom_string_unref(name);
	return media;
}

/* exported interface documented in html/dom_event.h */
bool html_wants_mutation(dom_mutation_what what, struct dom_node *target,
		void *pw)
{
	html_content *htmlc = pw;
	dom_html_element_type tag_type;
	dom_node_type type;

	if (dom_node_get_node_type(target, &type) != DOM_NO_ERR)
		return true;
	if (htmlc->jsthread != NULL && js_observes_changes(htmlc->jsthread))
		return true;
	if (html_ranges_want_mutation(what, target, NULL))
		return true;

	switch (what) {
	case DOM_MUTATION_OF_CHILD:
		/* an attribute is told of as DOMAttrModified too */
		return type == DOM_ELEMENT_NODE ||
				(type != DOM_ATTRIBUTE_NODE &&
				 html_follows_changes(htmlc));

	case DOM_MUTATION_OF_ANCESTOR:
		return type == DOM_ELEMENT_NODE;

	case DOM_MUTATION_OF_ATTRIBUTE:
		/* the src of media loads it, shown or not */
		return html_follows_changes(htmlc) || is_media(target);

	case DOM_MUTATION_OF_TEXT:
		return html_follows_changes(htmlc);

	case DOM_MUTATION_OF_SUBTREE:
		if (target == htmlc->title)
			return true;
		if (type != DOM_ELEMENT_NODE || dom_html_element_get_tag_type(
				target, &tag_type) != DOM_NO_ERR)
			return false;
		/* those in dom_default_action_DOMSubtreeModified_cb() */
		return tag_type == DOM_HTML_ELEMENT_TYPE_STYLE ||
				tag_type == DOM_HTML_ELEMENT_TYPE_LINK ||
				tag_type == DOM_HTML_ELEMENT_TYPE_IMG ||
				tag_type == DOM_HTML_ELEMENT_TYPE_SCRIPT ||
				tag_type == DOM_HTML_ELEMENT_TYPE_TEXTAREA ||
				tag_type == DOM_HTML_ELEMENT_TYPE_INPUT;
	}
	return true;
}


/* exported interface documented in html/dom_event.c */
dom_default_action_callback
html_dom_event_fetcher(dom_string *type,
		  dom_default_action_phase phase,
		  void **pw)
{
	NSLOG(netsurf, DEEPDEBUG,
	      "phase:%d type:%s", phase, dom_string_data(type));

	if (phase == DOM_DEFAULT_ACTION_END) {
		if (dom_string_isequal(type, corestring_dom_DOMNodeInserted)) {
			return dom_default_action_DOMNodeInserted_cb;
		} else if (dom_string_isequal(type, corestring_dom_DOMNodeInsertedIntoDocument)) {
			return dom_default_action_DOMNodeInsertedIntoDocument_cb;
		} else if (dom_string_isequal(type, corestring_dom_DOMSubtreeModified)) {
			return dom_default_action_DOMSubtreeModified_cb;
		} else if (dom_string_isequal(type,
				corestring_dom_DOMAttrModified)) {
			return dom_default_action_DOMAttrModified_cb;
		} else if (dom_string_isequal(type,
				corestring_dom_DOMNodeRemoved)) {
			return dom_default_action_DOMNodeRemoved_cb;
		} else if (dom_string_isequal(type,
				corestring_dom_DOMCharacterDataModified)) {
			return dom_default_action_DOMCharacterDataModified_cb;
		}
	} else if (phase == DOM_DEFAULT_ACTION_FINISHED) {
		return dom_default_action_finished_cb;
	}
	return NULL;
}
