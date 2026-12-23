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
 * Keeping the boxes of a document that changes, see rebuild.h
 */

#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <nsutils/time.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsoption.h"
#include "utils/talloc.h"
#include "utils/utils.h"
#include "utils/stage.h"
#include "netsurf/misc.h"
#include "content/content_protected.h"
#include "css/select.h"
#include "css/utils.h"
#include "netsurf/browser_window.h"
#include "desktop/browser_private.h"
#include "desktop/gui_internal.h"
#include "desktop/scrollbar.h"
#include "desktop/selection.h"
#include "desktop/textarea.h"

#include "javascript/js.h"

#include "html/html.h"
#include "html/page_selection.h"
#include "html/private.h"
#include "html/activation.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/box_inspect.h"
#include "html/css.h"
#include "html/form_internal.h"
#include "html/layout.h"
#include "html/object.h"
#include "html/rebuild.h"
#include "desktop/frames.h"

/** What has to be made again for an element that changed */
enum change {
	CHANGED_STYLE    = 1 << 0,	/**< Its box, if its style differs */
	CHANGED_BOX      = 1 << 1,
	CHANGED_CONTENTS = 1 << 2,	/**< The boxes of its children */
	CHANGED_CUSTOM   = 1 << 3	/**< Its custom properties, by which
					 * the style of those below differs */
};

/** What an element's :has() was */
struct has_answer {
	css_selector_list *list;	/**< With a reference */
	bool match;
};

/** An element whose size @container rules asked for */
struct size_container {
	dom_node *node;			/**< Without a reference */
	html_content *c;		/**< NULL once that is gone */
	bool known;			/**< It is one, and laid out, with */
	css_fixed width, height;	/**< this content box, in CSS px */
	bool by_itself;			/**< For its own pseudo-elements */
	struct size_container *next, **at; /**< In the list of the content */
};

/** What an element keeps from one build of the boxes to the next */
struct node_style {
	css_select_results *styles;	/**< NULL until styled */
	css_select_results *parent;	/**< What they were composed with */
	css_custom_properties *inherited; /**< What they were selected with */
	uint32_t generation;		/**< Of the stylesheets */
	bool outdated;			/**< To be selected again */
	bool outdated_below;		/**< And so for all below it */
	bool counted_before;		/**< A rule counted what is before it */
	bool counted_after;		/**< A rule counted what follows it */
	bool asked_last;		/**< A rule looked if any does */
	bool asked_last_of_type;	/**< Or any of its name */
	bool asked_empty;		/**< A rule looked if it is empty */
	bool to_ask;			/**< Listed in to_ask */
	unsigned char changes;		/**< Of enum change, while listed */
	unsigned int answer_count;
	struct has_answer *answers;	/**< Not kept if to be asked again */
	struct size_container *container; /**< NULL if nothing asked */
	bool asked_itself;		/**< While its style was selected */
};

static void forget_answers(struct node_style *ns)
{
	while (ns->answer_count > 0)
		css_selector_list_unref(ns->answers[--ns->answer_count].list);
	free(ns->answers);
	ns->answers = NULL;
}

/** Those of rules that went, which nothing asks for any more */
static void forget_dead_answers(struct node_style *ns)
{
	unsigned int i, n = 0;

	for (i = 0; i < ns->answer_count; i++) {
		if (css_selector_list_is_gone(ns->answers[i].list))
			css_selector_list_unref(ns->answers[i].list);
		else
			ns->answers[n++] = ns->answers[i];
	}
	ns->answer_count = n;
}

static void forget_container(struct size_container *k)
{
	if (k == NULL)
		return;
	if (k->c != NULL) {
		*k->at = k->next;
		if (k->next != NULL)
			k->next->at = k->at;
	}
	free(k);
}

static void node_style_handler(dom_node_operation operation, dom_string *key,
		void *data, struct dom_node *src, struct dom_node *dst)
{
	struct node_style *ns = data;

	if (operation != DOM_NODE_DELETED || ns == NULL)
		return;
	if (ns->styles != NULL)
		css_select_results_destroy(ns->styles);
	if (ns->parent != NULL)
		css_select_results_destroy(ns->parent);
	css_custom_properties_unref(ns->inherited);
	forget_answers(ns);
	forget_container(ns->container);
	free(ns);
}

static struct node_style *node_style(dom_node *n, bool create)
{
	struct node_style *ns = NULL;
	void *old;

	if (dom_node_get_user_data(n, corestring_dom___ns_key_node_style,
			&ns) != DOM_NO_ERR)
		return NULL;
	if (ns != NULL || create == false)
		return ns;

	ns = calloc(1, sizeof(*ns));
	if (ns != NULL && dom_node_set_user_data(n,
			corestring_dom___ns_key_node_style, ns,
			node_style_handler, &old) != DOM_NO_ERR) {
		free(ns);
		ns = NULL;
	}
	return ns;
}

static bool is_element(dom_node *n)
{
	dom_node_type type;

	return dom_node_get_node_type(n, &type) == DOM_NO_ERR &&
			type == DOM_ELEMENT_NODE;
}

/** The next sibling, taking over the reference to n */
static dom_node *step_next(dom_node *n)
{
	dom_node *next = NULL;

	dom_node_get_next_sibling(n, &next);
	dom_node_unref(n);
	return next;
}

/** The parent, taking over the reference to n */
static dom_node *step_up(dom_node *n)
{
	dom_node *parent = NULL;

	dom_node_get_parent_node(n, &parent);
	dom_node_unref(n);
	return parent;
}

/** The parent in the flat tree, taking over the reference to n */
static dom_node *step_up_flat(dom_node *n)
{
	dom_node *parent = dom_node_flat_parent(n);

	dom_node_unref(n);
	return parent;
}

/* ── Rules by tree ────────────────────────────────────────────────────── */

/**
 * The rules for what is in a shadow root: those of the browser and the user,
 * and of the sheets in it, but not of the sheets around it (CSS Scoping 3)
 */
struct tree_styles {
	html_content *c;		/**< NULL once that is gone */
	css_select_ctx *select_ctx;	/**< NULL to be made again */
	uint32_t shared;		/**< c->share_serial, as of the last
					 * time that like elements were
					 * forgotten */
	struct tree_styles *next, **at;	/**< In the list of the content */
};

static void tree_styles_handler(dom_node_operation operation, dom_string *key,
		void *data, struct dom_node *src, struct dom_node *dst)
{
	struct tree_styles *t = data;

	if (operation != DOM_NODE_DELETED || t == NULL)
		return;
	if (t->select_ctx != NULL)
		css_select_ctx_destroy(t->select_ctx);
	if (t->c != NULL) {
		*t->at = t->next;
		if (t->next != NULL)
			t->next->at = t->at;
	}
	free(t);
}

static struct tree_styles *tree_styles_of(html_content *c,
		struct dom_shadow_root *root, bool create)
{
	struct tree_styles *t = NULL;
	void *old;

	if (dom_node_get_user_data(root, corestring_dom___ns_key_node_style,
			&t) != DOM_NO_ERR)
		return NULL;
	if (t != NULL && t->c == c)
		return t;
	if (t != NULL || create == false)
		return NULL;	/* or of a page that is gone */

	t = calloc(1, sizeof(*t));
	if (t == NULL)
		return NULL;
	if (dom_node_set_user_data(root, corestring_dom___ns_key_node_style, t,
			tree_styles_handler, &old) != DOM_NO_ERR) {
		free(t);
		return NULL;
	}
	t->c = c;
	t->at = &c->shadow_styles;
	t->next = c->shadow_styles;
	if (t->next != NULL)
		t->next->at = &t->next;
	c->shadow_styles = t;
	return t;
}

/* exported interface documented in html/rebuild.h */
void html_shadow_styles_free(html_content *c)
{
	while (c->shadow_styles != NULL) {
		struct tree_styles *t = c->shadow_styles;

		c->shadow_styles = t->next;
		t->c = NULL;
		if (t->select_ctx != NULL)
			css_select_ctx_destroy(t->select_ctx);
		t->select_ctx = NULL;
	}
}

/** The rules that the elements of a node's tree are styled by */
static css_select_ctx *select_ctx_of(html_content *c, dom_node *n,
		uint32_t **shared)
{
	struct dom_shadow_root *root = dom_node_containing_shadow_root(n);
	struct tree_styles *t = root != NULL ? tree_styles_of(c, root, true) :
			NULL;

	if (t != NULL && t->select_ctx == NULL &&
			html_css_new_selection_context(c, root,
					&t->select_ctx) != NSERROR_OK)
		t->select_ctx = NULL;
	if (t == NULL || t->select_ctx == NULL) {
		if (shared != NULL)
			*shared = &c->shared_by_document;
		return c->select_ctx;
	}
	if (shared != NULL)
		*shared = &t->shared;
	return t->select_ctx;
}

/* ── Styles ───────────────────────────────────────────────────────────── */

/** Interned styles are the same if they are at the same place */
/* exported interface documented in html/rebuild.h */
css_select_ctx *html_shadow_select_ctx(dom_node *host)
{
	struct dom_shadow_root *root = dom_node_shadow_root(host);
	html_content *c = root != NULL ? html_content_of_node(host) : NULL;
	css_select_ctx *ctx = c != NULL ? select_ctx_of(c, (dom_node *) root,
			NULL) : NULL;

	return c == NULL || ctx == c->select_ctx ? NULL : ctx;
}

/* ── Containers (Containment 3) ───────────────────────────────────────── */

/* Safety limit: how often the styles are made again for the sizes that came out.
 * One container in another takes one more turn, pages nest a handful; it is
 * reached, and logged, only if a size and a style contradict each other. Fails
 * if smaller: those furthest in have styles for a size they had before. */
#define CONTAINER_TURNS 32

/** The container properties of an element */
static uint8_t container_type(const css_select_results *styles,
		lwc_string **names)
{
	const css_computed_style *style = styles != NULL ?
			styles->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL;

	*names = NULL;
	if (style == NULL)
		return CSS_CONTAINER_TYPE_NORMAL;
	if (css_computed_container_name(style, names) !=
			CSS_CONTAINER_NAME_SET)
		*names = NULL;
	return css_computed_container_type(style);
}

/** Whether what is in an element asks other containers by these styles */
static bool other_container(const css_select_results *a,
		const css_select_results *b)
{
	lwc_string *a_names, *b_names;
	uint8_t a_type = container_type(a, &a_names);
	uint8_t b_type = container_type(b, &b_names);

	return a_type != b_type || a_names != b_names ||
			/* its style is what em is */
			a_type != CSS_CONTAINER_TYPE_NORMAL;
}

static bool has_name(lwc_string *names, lwc_string *name)
{
	const char *at, *end, *text = lwc_string_data(name);
	size_t len = lwc_string_length(name);

	if (names == NULL)
		return false;
	at = lwc_string_data(names);
	end = at + lwc_string_length(names);
	while (at < end) {
		const char *space = memchr(at, ' ', end - at);

		if (space == NULL)
			space = end;
		if ((size_t) (space - at) == len && memcmp(at, text, len) == 0)
			return true;
		at = space + 1;
	}
	return false;
}

/* exported interface documented in html/rebuild.h */
bool html_find_container(dom_node *n, bool itself, lwc_string *name,
		uint32_t axes, css_container *container)
{
	html_content *c = html_content_of_node(n);
	struct node_style *ns;
	struct size_container *k;

	if (c == NULL)
		return false;
	if (itself && (ns = node_style(n, false)) != NULL)
		ns->asked_itself = true;
	n = itself ? dom_node_ref(n) : dom_node_flat_parent(n);
	for (; n != NULL; n = step_up_flat(n)) {
		lwc_string *names;
		uint8_t type;

		ns = is_element(n) ? node_style(n, false) : NULL;
		if (ns == NULL)
			continue;
		type = container_type(ns->styles, &names);
		if ((name == NULL || has_name(names, name)) && (axes == 0 ||
				type == CSS_CONTAINER_TYPE_SIZE ||
				(type == CSS_CONTAINER_TYPE_INLINE_SIZE &&
				(axes & CSS_CONTAINER_BLOCK) == 0)))
			break;
	}
	if (n == NULL)
		return false;

	container->style = ns->styles != NULL ?
			ns->styles->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL;
	k = ns->container;
	if (axes != 0 && (k == NULL || k->c != c)) {
		forget_container(k);
		k = ns->container = calloc(1, sizeof(*k));
		if (k != NULL) {
			k->node = n;
			k->c = c;
			k->at = &c->containers;
			k->next = c->containers;
			if (k->next != NULL)
				k->next->at = &k->next;
			c->containers = k;
		}
	}
	if (axes != 0 && k != NULL) {
		k->by_itself |= itself;
		container->known = k->known;
		container->width = k->width;
		container->height = k->height;
	}
	dom_node_unref(n);
	return true;
}

/* exported interface documented in html/rebuild.h */
void html_containers_free(html_content *c)
{
	while (c->containers != NULL) {
		struct size_container *k = c->containers;

		c->containers = k->next;
		k->c = NULL;
	}
}

static bool same_styles(const css_select_results *a,
		const css_select_results *b)
{
	return a == b || (a != NULL && b != NULL && memcmp(a->styles,
			b->styles, sizeof(a->styles)) == 0);
}

static void outdate(dom_node *n, bool below)
{
	struct node_style *ns = node_style(n, false);

	if (ns == NULL)
		return;	/* yet to be styled */
	ns->outdated = true;
	ns->outdated_below |= below;
	/* Siblings must not copy a style that no longer holds */
	nscss_forget_node(n);
}

static void outdate_children(dom_node *n)
{
	dom_node *child = NULL, *flat, *next;

	dom_node_get_first_child(n, &child);
	flat = dom_node_flat_first_child(n);
	if (flat == child && flat != NULL)
		dom_node_unref(flat);
	else
		/* what a host has in its shadow root, or a slot was given */
		while (flat != NULL) {
			outdate(flat, true);
			next = dom_node_flat_next_sibling(flat);
			dom_node_unref(flat);
			flat = next;
		}
	while (child != NULL) {
		outdate(child, true);
		child = step_next(child);
	}
}

/** How many styles were selected or composed since this was told, for the log */
static unsigned int styled;

/** Select the styles of an element, or compose those selected before */
static css_select_results *make_style(html_content *c, dom_node *n,
		css_select_results *parent, bool select)
{
	STAGE(STYLE);
	dom_string *s = NULL;
	css_stylesheet *inline_style = NULL;
	css_select_results *styles;
	nscss_select_ctx ctx;
	uint32_t *shared;

	styled++;
	ctx.ctx = select_ctx_of(c, n, &shared);
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.root_style = c->unit_len_ctx.root_style;
	ctx.focus = c->focus_node;
	ctx.parent_style = parent != NULL ?
			parent->styles[CSS_PSEUDO_ELEMENT_NONE] : NULL;
	ctx.parent_custom = parent != NULL ? parent->custom : NULL;

	if (select == false) {
		styles = nscss_compose_again(&ctx, n, &c->unit_len_ctx);
		if (styles != NULL)
			return styles;
	}

	if (nsoption_bool(author_level_css) && dom_element_get_attribute(n,
			corestring_dom_style, &s) != DOM_NO_ERR)
		return NULL;

	if (s != NULL) {
		inline_style = nscss_create_inline_style(
				(const uint8_t *) dom_string_data(s),
				dom_string_byte_length(s),
				c->encoding,
				nsurl_access(c->base_url),
				c->quirks != DOM_DOCUMENT_QUIRKS_MODE_NONE);
		dom_string_unref(s);
		if (inline_style == NULL)
			return NULL;
	}

	if (c->styles_shared == false) {
		/* Something changed since the last time */
		c->share_serial++;
		c->styles_shared = true;
	}
	if (*shared != c->share_serial) {
		css_select_ctx_forget_shared(ctx.ctx);
		*shared = c->share_serial;
	}
	nscss_forget_node(n);
	styles = nscss_get_style(&ctx, n, &c->media, &c->unit_len_ctx,
			inline_style);
	if (inline_style != NULL)
		css_stylesheet_destroy(inline_style);
	return styles;
}

static void note_change(html_content *c, dom_node *element, enum change change);
static void outdate_children(dom_node *n);
static bool is_followed(html_content *c);

/* exported interface documented in html/rebuild.h */
css_select_results *html_style_of(html_content *c, dom_node *n,
		css_select_results *parent)
{
	struct node_style *ns = node_style(n, true);
	css_custom_properties *inherited = parent != NULL ? parent->custom :
			NULL;
	css_select_results *styles;
	bool current, inherits_other;

	if (ns == NULL)
		return NULL;

	current = ns->styles != NULL && ns->outdated == false &&
			ns->generation == c->style_generation;
	inherits_other = ns->styles != NULL && ns->inherited != inherited;
	if (current && inherits_other == false &&
			same_styles(ns->parent, parent))
		return css_select_results_ref(ns->styles);

	if (ns->generation != c->style_generation && ns->to_ask == false)
		forget_answers(ns);	/* all below is styled again too */
	ns->asked_itself = false;
	styles = make_style(c, n, parent, current == false);
	if (styles == NULL)
		return NULL;
	if (ns->asked_itself && other_container(ns->styles, styles) &&
			same_styles(ns->styles, styles) == false) {
		/* Its pseudo-elements asked it by what it was before */
		css_select_results *old = ns->styles;

		ns->styles = styles;
		nscss_forget_node(n);
		styles = make_style(c, n, parent, true);
		if (styles == NULL)
			styles = css_select_results_ref(ns->styles);
		css_select_results_destroy(ns->styles);
		ns->styles = old;
	}
	if (other_container(ns->styles, styles) &&
			same_styles(ns->styles, styles) == false) {
		c->styles_shared = false;
		outdate_children(n);
	}

	if (ns->outdated_below)
		outdate_children(n);
	ns->outdated = ns->outdated_below = false;
	ns->generation = c->style_generation;
	if (ns->parent != NULL)
		css_select_results_destroy(ns->parent);
	ns->parent = parent != NULL ? css_select_results_ref(parent) : NULL;
	css_custom_properties_unref(ns->inherited);
	ns->inherited = css_custom_properties_ref(inherited);

	if (same_styles(ns->styles, styles) == false && c->reflowing == false &&
			(ns->changes != 0 || inherits_other)) {
		/* Script asks while the box is still by the old style; what is
		 * not listed itself is below or beside something that is, but
		 * not if only custom properties changed above it */
		note_change(c, n, CHANGED_BOX);
	}
	if (ns->styles != NULL && ns->styles->custom != styles->custom &&
			c->reflowing == false)
		note_change(c, n, CHANGED_CUSTOM);
	if (same_styles(ns->styles, styles)) {
		/* The same object, so that it is seen to be the same */
		css_custom_properties *custom = ns->styles->custom;

		ns->styles->custom = styles->custom;
		styles->custom = custom;
		css_select_results_destroy(styles);
	} else {
		if (ns->styles != NULL)
			css_select_results_destroy(ns->styles);
		ns->styles = styles;
		if (parent == NULL) {
			/* All lengths in rem depend on it */
			ns->generation = ++c->style_generation;
		}
	}
	if (parent == NULL)
		c->unit_len_ctx.root_style =
				ns->styles->styles[CSS_PSEUDO_ELEMENT_NONE];

	return css_select_results_ref(ns->styles);
}

/* exported interface documented in html/rebuild.h */
css_select_results *html_kept_style(dom_node *n)
{
	struct node_style *ns = is_element(n) ? node_style(n, false) : NULL;

	return ns != NULL ? ns->styles : NULL;
}

/* exported interface documented in html/rebuild.h */
bool html_element_is_defined(dom_node *element)
{
	html_content *c = html_content_of_node(element);

	return c != NULL && c->jsthread != NULL &&
			js_element_is_defined(c->jsthread, element);
}

/* exported interface documented in html/rebuild.h */
void html_shadow_attached(dom_node *host)
{
	html_content *c = html_content_of_node(host);

	/* what it shows now is in the root */
	if (c != NULL && is_followed(c))
		note_change(c, host, CHANGED_CONTENTS);
}

/* exported interface documented in html/rebuild.h */
void html_note_counted_after(dom_node *n)
{
	struct node_style *ns = node_style(n, true);

	if (ns != NULL)
		ns->counted_after = true;
}

/* exported interface documented in html/rebuild.h */
void html_note_counted_before(dom_node *n)
{
	struct node_style *ns = node_style(n, true);

	if (ns != NULL)
		ns->counted_before = true;
}

/* exported interface documented in html/rebuild.h */
void html_note_asked_last(dom_node *n, bool same_name)
{
	struct node_style *ns = node_style(n, true);

	if (ns != NULL && same_name)
		ns->asked_last_of_type = true;
	else if (ns != NULL)
		ns->asked_last = true;
}

/* exported interface documented in html/rebuild.h */
void html_note_asked_empty(dom_node *n)
{
	struct node_style *ns = node_style(n, true);

	if (ns != NULL)
		ns->asked_empty = true;
}

/* exported interface documented in html/rebuild.h */
bool html_kept_answer(dom_node *n, const css_selector_list *list, bool *match)
{
	struct node_style *ns = node_style(n, false);
	unsigned int i;

	if (ns == NULL || ns->to_ask)
		return false;
	for (i = 0; i < ns->answer_count; i++) {
		if (ns->answers[i].list == list) {
			*match = ns->answers[i].match;
			return true;
		}
	}
	return false;
}

/* exported interface documented in html/rebuild.h */
void html_note_answer(dom_node *n, css_selector_list *list, bool match)
{
	struct node_style *ns = node_style(n, true);
	html_content *c = html_content_of_node(n);
	css_select_ctx *inner;
	struct has_answer *more;
	unsigned int i;

	if (ns == NULL || c == NULL)
		return;
	c->has_answers = true;
	inner = html_shadow_select_ctx(n);
	if (inner != NULL) {
		bool any = false, beside = false;

		css_select_ctx_relative(inner, &any, &beside);
		c->hosts_asked |= any;
		c->beside_hosts |= any && beside;
	}
	for (i = 0; i < ns->answer_count; i++) {
		if (ns->answers[i].list == list)
			return;	/* it is to be asked: then this is seen */
	}
	forget_dead_answers(ns);
	more = realloc(ns->answers, (ns->answer_count + 1) * sizeof(*more));
	if (more == NULL)
		return;
	ns->answers = more;
	more[ns->answer_count].list = css_selector_list_ref(list);
	more[ns->answer_count++].match = match;
}

/* ── Changes ──────────────────────────────────────────────────────────── */

/** Whether changes matter now: there are boxes, and we are not making them */
static bool is_followed(html_content *c)
{
	return c->select_ctx != NULL && c->reflowing == false;
}

/* exported interface documented in html/rebuild.h */
bool html_follows_changes(html_content *c)
{
	c->styles_shared = false;
	return is_followed(c);
}

static void note_change(html_content *c, dom_node *element, enum change change)
{
	struct node_style *ns = node_style(element, false);

	/* Never styled: it is not shown, or is told of with what it is in */
	if (ns == NULL || (ns->changes & change) == change)
		return;

	if (ns->changes == 0) {
		if (c->changed_count == c->changed_size) {
			unsigned int size = c->changed_size * 2 + 16;
			dom_node **changed = realloc(c->changed,
					size * sizeof(*changed));

			if (changed == NULL) {
				c->remake_boxes = true;
				html_dom_changed(c);
				return;
			}
			c->changed = changed;
			c->changed_size = size;
		}
		c->changed[c->changed_count++] = dom_node_ref(element);
	}
	ns->changes |= change;
	html_dom_changed(c);
}

/* exported interface documented in html/rebuild.h */
void html_box_outdated(html_content *c, dom_node *element)
{
	if (is_followed(c)) {
		outdate(element, false);	/* its size can be a source's */
		note_change(c, element, CHANGED_BOX);
	}
}

/** The :has() of an element may be another now, if it was asked for */
static void ask_again(html_content *c, dom_node *n)
{
	struct node_style *ns = is_element(n) ? node_style(n, false) : NULL;

	if (ns == NULL || ns->answer_count == 0 || ns->to_ask)
		return;
	if (c->to_ask_count == c->to_ask_size) {
		unsigned int size = c->to_ask_size * 2 + 16;
		dom_node **more = realloc(c->to_ask, size * sizeof(*more));

		if (more == NULL) {
			c->style_generation++;
			c->remake_boxes = true;
			html_dom_changed(c);
			return;
		}
		c->to_ask = more;
		c->to_ask_size = size;
	}
	c->to_ask[c->to_ask_count++] = dom_node_ref(n);
	ns->to_ask = true;
	html_dom_changed(c);
}

/** Whether rules look into an element, or also beside it, from above */
static bool looked_at_by_has(html_content *c, dom_node *n, bool *beside)
{
	bool any = false;

	*beside = false;
	if (c->has_answers == false)
		return false;
	css_select_ctx_relative(select_ctx_of(c, n, NULL), &any, beside);
	/* which sheets ask it is not known here: a host above has its own */
	*beside |= c->beside_hosts;
	return any || c->hosts_asked;
}

/** A node changed: ask those above it, and those before these, again */
static void ask_above(html_content *c, dom_node *n)
{
	bool beside;

	if (looked_at_by_has(c, n, &beside) == false)
		return;
	n = dom_node_ref(n);
	while (n != NULL) {
		dom_node *before = NULL;

		ask_again(c, n);
		if (beside)
			dom_node_get_previous_sibling(n, &before);
		while (before != NULL) {
			dom_node *previous = NULL;

			ask_again(c, before);
			dom_node_get_previous_sibling(before, &previous);
			dom_node_unref(before);
			before = previous;
		}
		n = step_up(n);
	}
}

/** Ask those below a node too, and beside it and below these */
static void ask_around(html_content *c, dom_node *n)
{
	dom_node *top = step_up(dom_node_ref(n)), *next;

	if (top == NULL)
		return;
	for (next = top; next != NULL; next = dom_node_next_included(next,
			top))
		ask_again(c, next);
	dom_node_unref(top);
}

/** A child came or went */
static void ask_above_child(html_content *c, dom_node *parent)
{
	dom_node *child = NULL;
	bool beside;

	if (looked_at_by_has(c, parent, &beside) == false)
		return;
	if (beside)
		dom_node_get_first_child(parent, &child);
	while (child != NULL) {
		ask_again(c, child);
		child = step_next(child);
	}
	ask_above(c, parent);
}

/** Where a name on an element that got or lost it matters to its own style and
 * those below and after it; what looks at it by :has() is noted */
static uint32_t scope_of(html_content *c, dom_node *n,
		css_select_name_type type, const char *name, size_t len)
{
	uint32_t scope = 0;
	css_select_ctx *inner;
	lwc_string *str;

	if (lwc_intern_string(name, len, &str) != lwc_error_ok)
		return CSS_SCOPE_SELF | CSS_SCOPE_DESCENDANTS |
				CSS_SCOPE_SIBLINGS;
	if (css_select_ctx_name_scope(select_ctx_of(c, n, NULL),
					type, str, &scope) != CSS_OK)
		scope = CSS_SCOPE_SELF | CSS_SCOPE_DESCENDANTS |
				CSS_SCOPE_SIBLINGS | CSS_SCOPE_RELATIVE;
	if ((scope & CSS_SCOPE_RELATIVE) != 0 || c->hosts_asked)
		ask_above(c, n);
	if ((scope & CSS_SCOPE_RELATIVE_BELOW) != 0)
		ask_around(c, n);
	scope &= CSS_SCOPE_SELF | CSS_SCOPE_DESCENDANTS | CSS_SCOPE_SIBLINGS;

	/* the rules of its shadow root, by :host() */
	inner = html_shadow_select_ctx(n);
	if (inner != NULL) {
		uint32_t within = 0;

		css_select_ctx_name_scope(inner, type, str, &within);
		if ((within & CSS_SCOPE_HOST) != 0)
			scope |= CSS_SCOPE_SELF;
		if ((within & CSS_SCOPE_HOST_TREE) != 0) {
			outdate_children((dom_node *) dom_node_shadow_root(n));
			note_change(c, n, CHANGED_CONTENTS);
		}
	}
	lwc_string_unref(str);
	return scope;
}

/** Note that the boxes in a node are to be made again; those in a shadow root
 * are its host's */
static void note_contents(html_content *c, dom_node *n)
{
	struct dom_shadow_root *root = dom_node_as_shadow_root(n);

	if (root != NULL)
		n = dom_shadow_root_host(root);
	if (n != NULL && is_element(n))
		note_change(c, n, CHANGED_CONTENTS);
}

/**
 * Note that the nodes in the slots of a tree may be others
 *
 * \param n  A node in the tree
 */
static void note_slots(html_content *c, dom_node *n)
{
	struct dom_shadow_root *root = dom_node_containing_shadow_root(n);

	if (root != NULL)
		note_contents(c, (dom_node *) root);
}

/** Outdate all styles in a shadow root, whose rules are others now */
static void outdate_tree(html_content *c, struct dom_shadow_root *root)
{
	struct tree_styles *t = tree_styles_of(c, root, false);

	if (t != NULL && t->select_ctx != NULL) {
		css_select_ctx_destroy(t->select_ctx);
		t->select_ctx = NULL;
	}
	c->styles_shared = false;
	if (is_followed(c)) {
		outdate_children((dom_node *) root);
		note_contents(c, (dom_node *) root);
		/* :host, which has gone or come */
		outdate(dom_shadow_root_host(root), false);
		note_change(c, dom_shadow_root_host(root), CHANGED_STYLE);
	}
}

/** Outdate the styles in scope of something of an element that changed */
static void outdate_scope(html_content *c, dom_node *element, uint32_t scope,
		enum change change)
{
	outdate(element, (scope & CSS_SCOPE_DESCENDANTS) != 0);

	if (scope & CSS_SCOPE_SIBLINGS) {
		dom_node *sibling = step_next(dom_node_ref(element));
		dom_node *parent;

		while (sibling != NULL) {
			if (is_element(sibling))
				outdate(sibling, true);
			sibling = step_next(sibling);
		}
		parent = step_up(dom_node_ref(element));
		if (parent != NULL) {
			note_contents(c, parent);
			dom_node_unref(parent);
		}
	}
	note_change(c, element, (scope & CSS_SCOPE_DESCENDANTS) != 0 ?
			CHANGED_BOX : change);
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r';
}

static bool has_word(const char *words, size_t words_len, const char *word,
		size_t len)
{
	size_t i = 0, start;

	while (i < words_len) {
		while (i < words_len && is_space(words[i]))
			i++;
		start = i;
		while (i < words_len && is_space(words[i]) == false)
			i++;
		if (i - start == len && len > 0 &&
				memcmp(words + start, word, len) == 0)
			return true;
	}
	return false;
}

/** The scope of the classes in one list that are not in the other */
static uint32_t scope_of_classes(html_content *c, dom_node *n, dom_string *in,
		dom_string *not_in)
{
	const char *words = in != NULL ? dom_string_data(in) : "";
	const char *others = not_in != NULL ? dom_string_data(not_in) : "";
	size_t len = in != NULL ? dom_string_byte_length(in) : 0;
	size_t others_len = not_in != NULL ? dom_string_byte_length(not_in) : 0;
	size_t i = 0, start;
	uint32_t scope = 0;

	while (i < len) {
		while (i < len && is_space(words[i]))
			i++;
		start = i;
		while (i < len && is_space(words[i]) == false)
			i++;
		if (i > start && has_word(others, others_len, words + start,
				i - start) == false)
			scope |= scope_of(c, n, CSS_NAME_CLASS, words + start,
					i - start);
	}
	return scope;
}

/** The pseudo classes that read an attribute */
static uint32_t scope_of_pseudo(html_content *c, dom_node *n,
		const char *attribute)
{
	static const struct {
		const char *attribute;
		const char *pseudo;
	} reads[] = {
		{ "disabled", "disabled" }, { "disabled", "enabled" },
		{ "type", "disabled" }, { "type", "enabled" },
		{ "checked", "checked" }, { "selected", "checked" },
		{ "type", "checked" },
		{ "href", "link" }, { "href", "visited" }
	};
	uint32_t scope = 0;
	size_t i;

	for (i = 0; i < NOF_ELEMENTS(reads); i++) {
		if (strcasecmp(attribute, reads[i].attribute) == 0)
			scope |= scope_of(c, n, CSS_NAME_PSEUDO_CLASS,
					reads[i].pseudo,
					strlen(reads[i].pseudo));
	}
	if (strcasecmp(attribute, "lang") == 0 ||
			strcasecmp(attribute, "xml:lang") == 0) {
		/* what is below inherits the language */
		if (scope_of(c, n, CSS_NAME_PSEUDO_CLASS, "lang", 4) != 0)
			scope |= CSS_SCOPE_DESCENDANTS | CSS_SCOPE_SIBLINGS;
	}
	return scope;
}

/** Whether the attributes of an element are hints for the style of others */
static bool hints_below(dom_node *element)
{
	dom_html_element_type type;

	if (dom_html_element_get_tag_type(element, &type) != DOM_NO_ERR)
		return false;
	return type == DOM_HTML_ELEMENT_TYPE_BODY ||
			type == DOM_HTML_ELEMENT_TYPE_TABLE;
}

/* exported interface documented in html/rebuild.h */
void html_attribute_changed(html_content *c, dom_node *element,
		dom_string *name, dom_string *prev, dom_string *next)
{
	const char *attribute;
	enum change change = CHANGED_BOX;
	uint32_t scope;
	bool beside;

	c->styles_shared = false;
	if (is_followed(c) == false)
		return;
	if (name != NULL && strcmp(dom_string_data(name), "slot") == 0) {
		dom_node *parent = step_up(dom_node_ref(element));

		if (parent != NULL && dom_node_shadow_root(parent) != NULL)
			note_contents(c, parent);
		if (parent != NULL)
			dom_node_unref(parent);
	} else if (name != NULL && strcmp(dom_string_data(name), "name") == 0 &&
			dom_html_is_slot(element)) {
		note_slots(c, element);
	}
	if (node_style(element, false) == NULL &&
			looked_at_by_has(c, element, &beside) == false)
		return;
	if (name == NULL) {
		ask_above(c, element);
		outdate_scope(c, element, CSS_SCOPE_DESCENDANTS |
				CSS_SCOPE_SIBLINGS, CHANGED_BOX);
		return;
	}

	attribute = dom_string_data(name);
	scope = scope_of(c, element, CSS_NAME_ATTRIBUTE, attribute,
			dom_string_byte_length(name));

	if (strcasecmp(attribute, "class") == 0) {
		scope |= scope_of_classes(c, element, prev, next) |
				scope_of_classes(c, element, next, prev);
		if (scope == 0)
			return;
		change = CHANGED_STYLE;
	} else if (strcasecmp(attribute, "style") == 0) {
		change = CHANGED_STYLE;
	} else if (strcasecmp(attribute, "id") == 0) {
		if (prev != NULL)
			scope |= scope_of(c, element, CSS_NAME_ID,
					dom_string_data(prev),
					dom_string_byte_length(prev));
		if (next != NULL)
			scope |= scope_of(c, element, CSS_NAME_ID,
					dom_string_data(next),
					dom_string_byte_length(next));
	} else if (strncasecmp(attribute, "data-", 5) == 0 ||
			strncasecmp(attribute, "aria-", 5) == 0 ||
			strncasecmp(attribute, "on", 2) == 0 ||
			strcasecmp(attribute, "role") == 0 ||
			strcasecmp(attribute, "tabindex") == 0) {
		/* Only a selector can make these show */
		if (scope == 0)
			return;
		change = CHANGED_STYLE;
	} else {
		scope |= scope_of_pseudo(c, element, attribute);
		if (hints_below(element))
			scope |= CSS_SCOPE_DESCENDANTS;
	}
	outdate_scope(c, element, scope, change);
}

/* exported interface documented in html/rebuild.h */
void html_state_changed(html_content *c, dom_node *element, const char *pseudo)
{
	uint32_t scope;

	c->styles_shared = false;
	if (is_followed(c) == false)
		return;
	scope = scope_of(c, element, CSS_NAME_PSEUDO_CLASS, pseudo,
			strlen(pseudo));
	if (scope != 0)
		outdate_scope(c, element, scope, CHANGED_STYLE);
}

/** Whether two elements are of the same type, as :last-of-type compares */
static bool same_name(dom_node *a, dom_node *b)
{
	dom_string *of_a = NULL, *of_b = NULL;
	bool same;

	dom_node_get_node_name(a, &of_a);
	dom_node_get_node_name(b, &of_b);
	same = of_a != NULL && of_b != NULL &&
			dom_string_caseless_isequal(of_a, of_b);
	if (of_a != NULL)
		dom_string_unref(of_a);
	if (of_b != NULL)
		dom_string_unref(of_b);
	return same;
}

/** What is in an element changed: its boxes, and :empty */
static void contents_changed(html_content *c, dom_node *parent)
{
	struct node_style *ns;
	bool beside;

	if (dom_html_is_slot(parent))
		note_slots(c, parent);	/* it may have been empty */
	if (dom_node_as_shadow_root(parent) != NULL) {
		note_contents(c, parent);
		return;
	}
	if (looked_at_by_has(c, parent, &beside))
		scope_of(c, parent, CSS_NAME_PSEUDO_CLASS, "empty", 5);
	ns = node_style(parent, false);
	if (ns == NULL)
		return;
	if (ns->asked_empty)
		outdate_scope(c, parent, CSS_SCOPE_DESCENDANTS |
				scope_of(c, parent, CSS_NAME_PSEUDO_CLASS,
				"empty", 5),
				CHANGED_BOX);
	else
		note_change(c, parent, CHANGED_CONTENTS);
}

/* exported interface documented in html/rebuild.h */
void html_child_changed(html_content *c, dom_node *parent, dom_node *child,
		bool inserted)
{
	static const char * const counts_after[] = {
		"last-child", "only-child", "nth-last-child",
		"last-of-type", "only-of-type", "nth-last-of-type"
	};
	bool order_matters = true, beside = false;
	bool nearest = true, nearest_of_type = true;
	dom_node *n;
	size_t i;

	c->styles_shared = false;
	if (is_followed(c) == false)
		return;
	if (is_element(parent) == false &&
			dom_node_as_shadow_root(parent) == NULL) {
		if (parent != (dom_node *) c->document)
			return;	/* a fragment */
		/* another root element */
		c->remake_boxes = true;
		html_dom_changed(c);
		return;
	}
	if (is_element(child)) {
		ask_above_child(c, parent);
		if (inserted)
			outdate(child, true);
		if (dom_node_containing_shadow_root(parent) != NULL) {
			dom_node *slot = child;

			while (slot != NULL && dom_html_is_slot(slot) == false)
				slot = dom_node_next_included(slot, child);
			if (slot != NULL)
				note_slots(c, parent);
		}
		if (is_element(parent) && node_style(parent, false) == NULL)
			return;

		css_select_ctx_order_matters(select_ctx_of(c, parent, NULL),
				&order_matters);
		for (i = 0; i < NOF_ELEMENTS(counts_after); i++) {
			if (scope_of(c, parent, CSS_NAME_PSEUDO_CLASS, counts_after[i],
					strlen(counts_after[i])) &
					CSS_SCOPE_SIBLINGS)
				beside = true;
		}

		dom_node_get_previous_sibling(child, &n);
		while (n != NULL) {
			struct node_style *ns = node_style(n, false);
			dom_node *previous = NULL;
			bool counts = is_element(n);
			bool counts_of_type = counts && nearest_of_type &&
					same_name(n, child);

			/* What is the last can only be another where nothing
			 * else is between it and the child */
			if (ns != NULL && (ns->counted_after ||
					(ns->asked_last && counts && nearest) ||
					(ns->asked_last_of_type &&
					counts_of_type))) {
				outdate(n, true);
				if (beside)
					order_matters = true;
			}
			if (counts)
				nearest = false;
			if (counts_of_type)
				nearest_of_type = false;
			dom_node_get_previous_sibling(n, &previous);
			dom_node_unref(n);
			n = previous;
		}
		if (beside && order_matters) {
			/* e.g. ":nth-last-child(2) + p" before the child */
			outdate_children(parent);
		} else {
			n = step_next(dom_node_ref(child));
			while (n != NULL) {
				struct node_style *ns = is_element(n) ?
						node_style(n, false) : NULL;

				/* A rule of its own shadow root can ask too,
				 * which those of this tree know nothing of */
				if (ns != NULL && (order_matters ||
						ns->counted_before)) {
					outdate(n, true);
					if (order_matters == false)
						note_change(c, n, CHANGED_STYLE);
				}
				n = step_next(n);
			}
		}
	}
	contents_changed(c, parent);
}

/* exported interface documented in html/rebuild.h */
void html_text_changed(html_content *c, dom_node *text)
{
	dom_node *parent;

	c->styles_shared = false;
	if (is_followed(c) == false)
		return;
	parent = step_up(dom_node_ref(text));
	if (parent != NULL) {
		if (is_element(parent) ||
				dom_node_as_shadow_root(parent) != NULL)
			contents_changed(c, parent);
		dom_node_unref(parent);
	}
}

/**
 * Select by the stylesheets there are now
 *
 * This is done at once, since the old context refers to a sheet that goes, and
 * does not know the names of one that came.
 */
static bool renew_select_ctx(html_content *c)
{
	STAGE(STYLE);
	css_select_ctx *select_ctx;
	nserror error = html_css_new_selection_context(c, NULL,
			&select_ctx);

	if (error != NSERROR_OK) {
		NSLOG(netsurf, WARNING, "no CSS context: %d", error);
		return false;
	}
	if (c->select_ctx != NULL)
		css_select_ctx_destroy(c->select_ctx);
	c->select_ctx = select_ctx;
	return true;
}

/** Outdate the styles a sheet has a say in, of an element and those below */
static void outdate_styled_by(html_content *c, nscss_select_ctx *sheet,
		dom_node *element)
{
	struct node_style *ns = node_style(element, false);
	dom_node *child = NULL;

	if (ns == NULL || ns->styles == NULL)
		return;	/* yet to be styled, as is all below it */

	if (ns->outdated_below)
		return;
	if (ns->outdated == false && nscss_styles_node(sheet, element,
			&c->media, &c->unit_len_ctx)) {
		outdate(element, false);
		note_change(c, element, CHANGED_STYLE);
	}
	/* The root element is shown whatever its display is */
	if (ns_computed_display_static(ns->styles->styles[
			CSS_PSEUDO_ELEMENT_NONE]) == CSS_DISPLAY_NONE &&
			box_for_node(element) == NULL) {
		/* Not to look at what nobody sees; but at the element itself
		 * again, since the next rule may show it */
		outdate_children(element);
		return;
	}

	dom_node_get_first_child(element, &child);
	while (child != NULL) {
		if (is_element(child))
			outdate_styled_by(c, sheet, child);
		child = step_next(child);
	}
}

/** Outdate the styles of the elements a sheet has rules for */
static void outdate_all_styled_by(html_content *c, const css_stylesheet *sheet)
{
	nscss_select_ctx ctx;
	dom_node *root = NULL;

	memset(&ctx, 0, sizeof(ctx));
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.focus = c->focus_node;
	if (css_select_ctx_create(&ctx.ctx) != CSS_OK)
		return;
	dom_document_get_document_element(c->document, &root);
	if (root != NULL && css_select_ctx_append_sheet(ctx.ctx, sheet,
			CSS_ORIGIN_AUTHOR, "screen") == CSS_OK)
		outdate_styled_by(c, &ctx, root);
	if (root != NULL)
		dom_node_unref(root);
	css_select_ctx_destroy(ctx.ctx);
}

/* exported interface documented in html/rebuild.h */
void html_sheet_changed(html_content *c, struct dom_shadow_root *root,
		const css_stylesheet *gone, const css_stylesheet *came)
{
	if (root != NULL) {
		outdate_tree(c, root);
		return;
	}
	if (is_followed(c) == false || (gone == NULL && came == NULL))
		return;
	if (gone != NULL)
		outdate_all_styled_by(c, gone);
	if (came != NULL)
		outdate_all_styled_by(c, came);
	renew_select_ctx(c);
}

/* exported interface documented in html/rebuild.h */
void html_rule_changed(html_content *c, struct dom_shadow_root *root,
		const char *text)
{
	size_t len = strlen(text);
	char *more;
	bool any;

	if (root != NULL) {
		outdate_tree(c, root);
		return;
	}
	if (is_followed(c) == false)
		return;
	/* The names in the selectors, which it finds when first asked, must be
	 * those from before the change: by them a class that goes until the
	 * rules are looked at is known to have mattered */
	css_select_ctx_order_matters(c->select_ctx, &any);
	more = realloc(c->changed_rules, c->changed_rules_len + len + 1);
	if (more == NULL) {
		c->style_generation++;
		c->remake_boxes = true;
	} else {
		memcpy(more + c->changed_rules_len, text, len + 1);
		c->changed_rules = more;
		c->changed_rules_len += len;
	}
	html_dom_changed(c);
}

/**
 * Look at the rules that came and went since the last time
 *
 * That is done for all of them at once, since pages that write their styles by
 * script insert rules by the hundred.
 */
static void look_at_changed_rules(html_content *c)
{
	STAGE(STYLE);
	char *text = c->changed_rules;
	css_stylesheet *sheet;

	html_css_read_styles(c);
	if (text == NULL || is_followed(c) == false)
		return;
	sheet = nscss_create_sheet(text, c->changed_rules_len,
			nsurl_access(c->base_url), false);
	c->changed_rules = NULL;
	c->changed_rules_len = 0;
	free(text);
	if (sheet != NULL) {
		outdate_all_styled_by(c, sheet);
		css_stylesheet_destroy(sheet);
	}
	/* The names in the selectors are others now */
	renew_select_ctx(c);
}

/** Ask the elements whose :has() may be another now */
static void ask_has_again(html_content *c)
{
	STAGE(STYLE);
	nscss_select_ctx ctx;

	if (c->to_ask_count == 0 || is_followed(c) == false)
		return;
	memset(&ctx, 0, sizeof(ctx));
	ctx.base_url = c->base_url;
	ctx.universal = c->universal;
	ctx.quirks = (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL);
	ctx.focus = c->focus_node;

	while (c->to_ask_count > 0) {
		dom_node *n = c->to_ask[--c->to_ask_count];
		struct node_style *ns = node_style(n, false);
		bool differs = false;
		unsigned int i;

		ns->to_ask = false;
		forget_dead_answers(ns);
		ctx.ctx = select_ctx_of(c, n, NULL);
		for (i = 0; i < ns->answer_count; i++) {
			struct has_answer *answer = &ns->answers[i];
			bool match = nscss_node_has(&ctx, n, answer->list);

			differs |= match != answer->match;
			answer->match = match;
		}
		if (differs)
			outdate_scope(c, n, scope_of(c, n,
					CSS_NAME_PSEUDO_CLASS, "has", 3),
					CHANGED_STYLE);
		dom_node_unref(n);
	}
}

/* exported interface documented in html/rebuild.h */
css_select_results *html_current_style(html_content *c, dom_node *element)
{
	css_select_results *parent_style = NULL, *style;
	dom_node *parent = NULL;

	if (c->reflowing || (c->select_ctx == NULL &&
			renew_select_ctx(c) == false))
		return NULL;
	/* The size of a container decides on styles: CSSOM View 4 */
	if (c->containers != NULL && c->settling == false)
		html_update_layout(c);
	if (c->style_generation == 0) {
		/* Nothing was ever styled */
		c->style_generation++;
		html_get_dimensions(c);
	}
	look_at_changed_rules(c);
	ask_has_again(c);

	parent = dom_node_flat_parent(element);
	if (parent == NULL)
		return NULL;	/* not in the document, or in no slot */
	if (parent != (dom_node *) c->document) {
		parent_style = is_element(parent) ? html_current_style(c,
				parent) : NULL;
		if (parent_style == NULL) {
			dom_node_unref(parent);
			return NULL;
		}
	}
	dom_node_unref(parent);

	style = html_style_of(c, element, parent_style);
	if (parent_style != NULL)
		css_select_results_destroy(parent_style);
	return style;
}

/* ── Which boxes to make again ────────────────────────────────────────── */

static bool is_hidden(const struct node_style *ns)
{
	return ns != NULL && ns->styles != NULL && ns->outdated == false &&
			ns_computed_display_static(ns->styles->styles[
				CSS_PSEUDO_ELEMENT_NONE]) == CSS_DISPLAY_NONE;
}

/** Whether the contents of a box can be made again without the box */
static bool is_container(const struct box *box)
{
	switch (box->type) {
	case BOX_BLOCK:
	case BOX_INLINE_BLOCK:
	case BOX_TABLE_CELL:
	case BOX_FLEX:
	case BOX_INLINE_FLEX:
		return (box->flags & (IS_REPLACED | IFRAME)) == 0 &&
				(box->flags & CONVERT_CHILDREN) != 0 &&
				box->gadget == NULL && box->object == NULL;
	default:
		return false;
	}
}

enum found { FOUND_BOX, FOUND_ROOT, NOT_SHOWN };

/**
 * Find the nearest box whose contents can be made again, at or above a node
 *
 * \param box  Updated with the box for FOUND_BOX
 * \return FOUND_ROOT if all boxes must be made again, NOT_SHOWN if none
 */
static enum found find_container(html_content *c, dom_node *start,
		struct box **box)
{
	dom_node *n = dom_node_ref(start);

	*box = NULL;
	while (n != NULL && n != (dom_node *) c->document) {
		struct box *b = box_for_node(n);
		struct node_style *ns = node_style(n, false);

		if (b == NULL && is_hidden(ns)) {
			dom_node_unref(n);
			return NOT_SHOWN;
		}
		if (*box == NULL && b != NULL && is_container(b) &&
				ns != NULL && ns->outdated == false)
			*box = b;
		n = step_up_flat(n);
	}
	if (n == NULL)
		return NOT_SHOWN;	/* not in the document */
	dom_node_unref(n);
	return *box != NULL ? FOUND_BOX : FOUND_ROOT;
}

/** Whether a style changed, for an element of which no more than that may */
static bool style_differs(html_content *c, dom_node *element)
{
	struct node_style *ns = node_style(element, false);
	dom_node *n = step_up_flat(dom_node_ref(element));
	css_select_results *parent = NULL, *before, *after;
	struct box *box;

	if (n != NULL && n != (dom_node *) c->document) {
		box = box_for_node(n);
		if (box == NULL || box->styles == NULL) {
			dom_node_unref(n);
			return true;	/* found out when it is looked for */
		}
		parent = box->styles;
	}
	while (n != NULL && n != (dom_node *) c->document) {
		struct node_style *above = node_style(n, false);

		if (above == NULL || above->outdated) {
			dom_node_unref(n);
			return true;
		}
		n = step_up_flat(n);
	}
	if (n == NULL)
		return false;
	dom_node_unref(n);

	before = ns->styles;
	after = html_style_of(c, element, parent);
	if (after == NULL)
		return true;
	css_select_results_destroy(after);
	return after != before;
}

/**
 * Style the children of an element whose custom properties changed
 *
 * html_style_of() notes those whose box differs, and those whose own custom
 * properties do, which come after it in the list.
 */
static void style_children(html_content *c, dom_node *element)
{
	css_select_results *parent = css_select_results_ref(
			node_style(element, false)->styles);
	dom_node *child = dom_node_flat_first_child(element), *next;

	while (child != NULL) {
		struct node_style *ns = is_element(child) ?
				node_style(child, false) : NULL;

		if (ns != NULL && ns->styles != NULL) {
			css_select_results *old = css_select_results_ref(
					ns->styles), *styles;
			bool below = ns->outdated_below;

			styles = html_style_of(c, child, parent);
			if (same_styles(old, styles) == false)
				note_change(c, child, CHANGED_BOX);
			else if (below)
				/* it is as it was, what is in it may not be */
				note_change(c, child, CHANGED_CUSTOM);
			if (styles != NULL)
				css_select_results_destroy(styles);
			css_select_results_destroy(old);
		}
		next = dom_node_flat_next_sibling(child);
		dom_node_unref(child);
		child = next;
	}
	css_select_results_destroy(parent);
}

/**
 * Find the boxes whose contents must be made again for the noted changes
 *
 * \param boxes  Updated with the boxes, none of them within another, each
 *               flagged REMAKE
 * \param count  Updated with their number
 * \return false if all boxes must be made again
 */
static bool find_containers(html_content *c, struct box ***boxes,
		unsigned int *count)
{
	STAGE(STYLE);
	struct box **found;
	unsigned int i, n = 0, kept = 0;
	bool all = false;

	*boxes = NULL;
	*count = 0;
	if (c->changed_count == 0)
		return true;

	/* The list can grow on the way */
	for (i = 0; i < c->changed_count; i++) {
		dom_node *element = c->changed[i];
		struct node_style *ns = node_style(element, false);

		if ((ns->changes & (CHANGED_BOX | CHANGED_CONTENTS)) == 0 &&
				(ns->changes & CHANGED_STYLE)) {
			bool differs = style_differs(c, element);

			ns->changes &= CHANGED_CUSTOM;
			if (differs)
				ns->changes |= CHANGED_BOX;
		}
		if (ns->changes == CHANGED_CUSTOM) {
			/* Noted again if it changes again */
			ns->changes = 0;
			if (ns->styles != NULL)
				style_children(c, element);
		}
	}
	found = malloc(2 * c->changed_count * sizeof(*found));
	if (found == NULL)
		return false;

	for (i = 0; i < c->changed_count && all == false; i++) {
		dom_node *element = c->changed[i];
		struct node_style *ns = node_style(element, false);
		enum found what = NOT_SHOWN;

		if (ns->changes & CHANGED_BOX) {
			dom_node *above = step_up_flat(dom_node_ref(element));

			if (above != NULL) {
				what = find_container(c, above, &found[n]);
				dom_node_unref(above);
			}
		} else if (ns->changes & CHANGED_CONTENTS) {
			what = find_container(c, element, &found[n]);
		}
		if (what == FOUND_ROOT)
			all = true;
		else if (what == FOUND_BOX && (found[n]->flags & REMAKE) == 0)
			found[n++]->flags |= REMAKE;
	}

	/* Those within others are made again with them */
	for (i = 0; i < n; i++) {
		struct box *above = found[i]->parent;

		while (above != NULL && (above->flags & REMAKE) == 0)
			above = above->parent;
		if (above == NULL)
			found[kept++] = found[i];
		else
			found[i]->flags |= REMAKE_WITHIN;
	}
	for (i = 0; i < n; i++) {
		if (all || (found[i]->flags & REMAKE_WITHIN))
			found[i]->flags &= ~(REMAKE | REMAKE_WITHIN);
	}

	if (all) {
		free(found);
		return false;
	}
	*boxes = found;
	*count = kept;
	return true;
}

static void forget_changes(html_content *c)
{
	while (c->changed_count > 0) {
		dom_node *n = c->changed[--c->changed_count];

		node_style(n, false)->changes = 0;
		dom_node_unref(n);
	}
}

/* ── Boxes that go ────────────────────────────────────────────────────── */

/** Something of a box that goes which the new box of its node takes over */
struct box_heirloom {
	dom_node *node;
	int scroll_x, scroll_y;
	unsigned int bars;
	struct box_heirloom *next;
};

/** Have nothing refer to a box and what is in it any more */
static void forget_box(html_content *c, struct box *box)
{
	struct box *child;

	if (box->node != NULL && (box->flags & CLONE) == 0) {
		int x = box->scroll_x != NULL ?
				scrollbar_get_offset(box->scroll_x) :
				box->scroll_to_x;
		int y = box->scroll_y != NULL ?
				scrollbar_get_offset(box->scroll_y) :
				box->scroll_to_y;
		unsigned int bars = box->flags & (BAR_RIGHT | BAR_BOTTOM);

		if (box_for_node(box->node) == box) {
			void *old;

			dom_node_set_user_data(box->node,
				corestring_dom___ns_key_box_node_data,
				NULL, NULL, &old);
		}
		if (x != 0 || y != 0 || bars != 0) {
			struct box_heirloom *h = calloc(1, sizeof(*h));

			if (h != NULL) {
				h->node = dom_node_ref(box->node);
				h->scroll_x = x;
				h->scroll_y = y;
				h->bars = bars;
				h->next = c->heirlooms;
				c->heirlooms = h;
			}
		}
	}
	/* the frame's window stays with its element: a new box of the
	 * element shows it (box_iframe()) */
	if (box->iframe != NULL)
		browser_window_iframe_hide(box);
	if (box->gadget != NULL && box->gadget->box == box)
		box->gadget->box = NULL;

	if (box->list_marker != NULL)
		forget_box(c, box->list_marker);
	for (child = box->children; child != NULL; child = child->next)
		forget_box(c, child);
}

/** Hand the new boxes what those before them left */
static void hand_down(html_content *c)
{
	while (c->heirlooms != NULL) {
		struct box_heirloom *h = c->heirlooms;
		struct box *box = box_for_node(h->node);

		c->heirlooms = h->next;
		if (box != NULL) {
			box->scroll_to_x = h->scroll_x;
			box->scroll_to_y = h->scroll_y;
			box->flags |= h->bars;
		}
		dom_node_unref(h->node);
		free(h);
	}
}

/** Free the boxes that were replaced (scheduled callback) */
static void free_replaced(void *pw)
{
	html_content *c = pw;

	guit->misc->schedule(-1, free_replaced, c);
	if (c->replaced_boxes != NULL)
		talloc_free(c->replaced_boxes);
	c->replaced_boxes = NULL;
	while (c->replaced_textareas_count > 0)
		textarea_destroy(c->replaced_textareas[
				--c->replaced_textareas_count]);
}

/**
 * Free boxes as soon as nothing up the call stack can hold one
 *
 * Script can ask for a layout from within an event that began with a box.
 */
static void free_later(html_content *c, int *boxes)
{
	if (boxes == NULL)
		return;
	if (c->replaced_boxes == NULL)
		c->replaced_boxes = talloc_zero(0, int);
	if (c->replaced_boxes != NULL)
		talloc_steal(c->replaced_boxes, boxes);
	guit->misc->schedule(0, free_replaced, c);
}

/* exported interface documented in html/private.h */
void html_free_textarea_later(html_content *c, struct textarea *ta)
{
	struct textarea **replaced = realloc(c->replaced_textareas,
			(c->replaced_textareas_count + 1) * sizeof(*replaced));

	if (replaced == NULL)
		return;
	replaced[c->replaced_textareas_count++] = ta;
	c->replaced_textareas = replaced;
	guit->misc->schedule(0, free_replaced, c);
}

/* exported interface documented in html/rebuild.h */
void html_rebuild_free(html_content *c)
{
	forget_changes(c);
	free(c->changed);
	c->changed = NULL;
	free(c->changed_rules);
	c->changed_rules = NULL;
	while (c->to_ask_count > 0) {
		dom_node *n = c->to_ask[--c->to_ask_count];

		node_style(n, false)->to_ask = false;
		dom_node_unref(n);
	}
	free(c->to_ask);
	c->to_ask = NULL;
	c->to_ask_size = 0;
	free_replaced(c);
	free(c->replaced_textareas);
	c->replaced_textareas = NULL;
}

/* ── Making them ──────────────────────────────────────────────────────── */

/** Make all boxes again */
static nserror make_all(html_content *c)
{
	int *before = c->bctx;
	dom_node *root;
	nserror error;

	if (dom_document_get_document_element(c->document, &root) !=
			DOM_NO_ERR || root == NULL)
		return NSERROR_DOM;

	html_object_retire_objects(c, false);
	if (c->layout != NULL)
		forget_box(c, c->layout);
	c->layout = NULL;
	c->bctx = NULL;
	error = box_make_tree(root, c);
	dom_node_unref(root);
	free_later(c, before);
	return error;
}

/** Make the contents of some boxes again */
static nserror make_contents(html_content *c, struct box **boxes,
		unsigned int count)
{
	nserror error = NSERROR_OK;
	unsigned int i;

	html_object_retire_objects(c, true);
	for (i = 0; i < count; i++) {
		struct box *child, *above;
		int *before = boxes[i]->inner;

		for (child = boxes[i]->children; child != NULL;
		     child = child->next)
			forget_box(c, child);
		boxes[i]->children = boxes[i]->last = NULL;
		boxes[i]->float_children = NULL;
		boxes[i]->inner = NULL;
		boxes[i]->flags &= ~REMAKE;
		if (error == NSERROR_OK)
			error = box_make_contents(boxes[i], c);
		free_later(c, before);

		/* What layout learnt from the old contents */
		for (above = boxes[i]; above != NULL; above = above->parent) {
			above->max_width = UNKNOWN_MAX_WIDTH;
			above->flags &= ~(HAS_HEIGHT | MAKE_HEIGHT);
		}
	}
	return error;
}

/* ── A check for development ──────────────────────────────────────────── */

/** Write down what decides how a box looks */
static void describe_box(FILE *f, const struct box *b, int depth)
{
	const struct box *child;
	const void *styles[CSS_PSEUDO_ELEMENT_COUNT] = { NULL };
	dom_string *name = NULL;

	if (b->styles != NULL)
		memcpy(styles, b->styles->styles, sizeof(styles));
	if (b->node != NULL)
		dom_node_get_node_name(b->node, &name);
	fprintf(f, "%*s%d %s %d,%d %dx%d style %p %p %p text %.*s\n", depth, "",
			b->type, name != NULL ? dom_string_data(name) : "",
			b->x, b->y, b->width, b->height, (void *) b->style,
			styles[CSS_PSEUDO_ELEMENT_BEFORE],
			styles[CSS_PSEUDO_ELEMENT_AFTER],
			b->text != NULL ? (int) b->length : 0,
			b->text != NULL ? b->text : "");
	if (name != NULL)
		dom_string_unref(name);
	if (b->list_marker != NULL)
		describe_box(f, b->list_marker, depth + 1);
	for (child = b->children; child != NULL; child = child->next)
		describe_box(f, child, depth + 1);
}

static char *describe_layout(html_content *c)
{
	char *text = NULL;
	size_t len;
	FILE *f = open_memstream(&text, &len);

	if (f == NULL)
		return NULL;
	describe_box(f, c->layout, 0);
	fclose(f);
	return text;
}

/**
 * Forget what the layout before left in the boxes
 *
 * That is the size of what is in them, which scrollbars they need, and that
 * a text was cut at the ends of lines.
 */
static void forget_layout(struct box *box)
{
	struct box *child;

	box->descendant_x0 = box->descendant_y0 = 0;
	box->descendant_x1 = box->descendant_y1 = 0;
	if (box->flags & (BAR_RIGHT | BAR_BOTTOM)) {
		struct box *above;

		box->flags &= ~(BAR_RIGHT | BAR_BOTTOM);
		for (above = box; above != NULL; above = above->parent)
			above->max_width = UNKNOWN_MAX_WIDTH;
	}
	for (child = box->children; child != NULL; child = child->next) {
		while (child->next != NULL && (child->next->flags & CLONE)) {
			struct box *rest = child->next;

			child->length = rest->text + rest->length -
					child->text;
			child->space = rest->space;
			child->width = UNKNOWN_WIDTH;
			child->flags &= ~MEASURED;
			child->next = rest->next;
			if (rest->next != NULL)
				rest->next->prev = child;
			else
				box->last = child;
		}
		if (child->flags & HYPHENATED) {
			child->flags &= ~(HYPHENATED | MEASURED);
			child->width = UNKNOWN_WIDTH;
		}
		forget_layout(child);
	}
}

/** Lay out as the first time */
static void lay_out_afresh(html_content *c)
{
	forget_layout(c->layout);
	layout_document(c, c->base.available_width, c->base.available_height);
}

/** With CHECK_REBUILD set, compare the boxes with those made from nothing */
static void check_rebuild(html_content *c)
{
	char *had, *want;
	size_t i, line = 0;

	lay_out_afresh(c);
	had = describe_layout(c);
	c->style_generation++;
	make_all(c);
	hand_down(c);
	html_object_show_kept(c);
	lay_out_afresh(c);
	selection_reinit(c->sel);	/* they are other boxes */
	html_selection_laid_out(c);
	want = describe_layout(c);
	if (had != NULL && want != NULL) {
		for (i = 0; had[i] == want[i] && had[i] != '\0'; i++) {
			if (had[i] == '\n')
				line = i + 1;
		}
		if (had[i] != want[i])
			NSLOG(netsurf, ERROR, "REBUILD DIFFERS: %.*s; "
					"from nothing: %.*s",
					(int) strcspn(had + line, "\n"),
					had + line,
					(int) strcspn(want + line, "\n"),
					want + line);
		else
			NSLOG(netsurf, INFO, "REBUILD SAME");
	}
	free(had);
	free(want);
}

/* exported interface documented in html/rebuild.h */
bool html_containers_resized(html_content *c)
{
	struct size_container *k;
	bool any = false;

	/* Until they are laid out the boxes have no size */
	if (c->layout_wanted || c->layout == NULL)
		return false;

	for (k = c->containers; k != NULL; k = k->next) {
		struct node_style *ns = node_style(k->node, false);
		struct box *box = box_for_node(k->node);
		css_fixed width = 0, height = 0;
		lwc_string *names;
		uint8_t type = container_type(ns->styles, &names);
		/* Those that have no principal box, one in a line or of a
		 * table have no size (Containment 3, 3.1) */
		bool known = type != CSS_CONTAINER_TYPE_NORMAL &&
				box != NULL && box->type != BOX_INLINE &&
				box_can_be_contained(box) &&
				box->width >= 0 && box->height >= 0;

		if (known) {
			width = css_unit_device2css_px(INTTOFIX(box->width),
					c->unit_len_ctx.device_dpi);
			if (type == CSS_CONTAINER_TYPE_SIZE)
				height = css_unit_device2css_px(
						INTTOFIX(box->height),
						c->unit_len_ctx.device_dpi);
		}
		if (known == k->known && width == k->width &&
				height == k->height)
			continue;
		k->known = known;
		k->width = width;
		k->height = height;
		any = true;
		c->styles_shared = false;
		if (k->by_itself) {
			outdate(k->node, false);
			note_change(c, k->node, CHANGED_STYLE);
		}
		outdate_children(k->node);
		note_change(c, k->node, CHANGED_CUSTOM);
	}
	return any;
}

/** Bring the boxes up to date (scheduled callback) */
static void html_rebuild(void *pw)
{
	html_content *c = pw;

	if (c->dom_changed)
		html_js_reflow(c);
}

/* exported function documented in html/private.h */
void html_dom_changed(html_content *c)
{
	/* The first boxes are yet to be made, or are being made */
	if (is_followed(c) == false)
		return;

	c->dom_changed = true;
	if (c->base.status == CONTENT_STATUS_READY ||
			c->base.status == CONTENT_STATUS_DONE)
		guit->misc->schedule(0, html_rebuild, c);
}

/* exported interface documented in html/rebuild.h */
void html_cancel_rebuild(html_content *c)
{
	guit->misc->schedule(-1, html_rebuild, c);
}

/** Make the boxes again for what changed */
static nserror reflow(html_content *c)
{
	static int check = -1;
	bool shown = c->base.status == CONTENT_STATUS_READY ||
			c->base.status == CONTENT_STATUS_DONE;
	struct form_control *focused = NULL;
	int caret_start = 0, caret_end = 0;
	struct box **boxes = NULL;
	unsigned int count = 0;
	uint64_t start, made, laid_out;
	bool all;
	nserror error;

	if (c->reflowing || (shown == false &&
			c->base.status != CONTENT_STATUS_LOADING))
		return NSERROR_OK;

	nsu_getmonotonic_ms(&start);
	guit->misc->schedule(-1, html_rebuild, c);

	look_at_changed_rules(c);
	ask_has_again(c);
	if (c->select_ctx == NULL) {
		if (renew_select_ctx(c) == false)
			return NSERROR_CSS_BASE;
		c->style_generation++;
	}
	if (c->layout == NULL)
		c->remake_boxes = true;
	if (html_get_dimensions(c)) {
		c->style_generation++;
		c->remake_boxes = true;
	}

	all = c->layout == NULL || c->remake_boxes ||
			find_containers(c, &boxes, &count) == false;
	c->dom_changed = false;
	c->remake_boxes = false;
	if (all == false && count == 0) {
		forget_changes(c);
		free(boxes);
		return NSERROR_OK;
	}

	/* These refer to boxes that are about to go */
	if (c->focus_type == HTML_FOCUS_TEXTAREA) {
		focused = c->focus_owner.textarea->gadget;
		if (focused->data.text.ta == NULL || textarea_get_range(
				focused->data.text.ta, &caret_start,
				&caret_end) == false)
			caret_start = caret_end = INT_MAX;
	} else if (c->focus_type == HTML_FOCUS_CONTENT) {
		c->focus_type = HTML_FOCUS_SELF;
		c->focus_owner.self = true;
	}
	/* What is selected in the page itself is found again when it is laid
	 * out, and the user goes on selecting */
	if (c->selection_type != HTML_SELECTION_NONE &&
			c->selection_type != HTML_SELECTION_SELF) {
		c->selection_type = HTML_SELECTION_NONE;
		c->selection_owner.none = true;
	}
	if (c->drag_type != HTML_DRAG_NONE &&
			c->drag_type != HTML_DRAG_SELECTION) {
		c->drag_type = HTML_DRAG_NONE;
		c->drag_owner.no_owner = true;
	}

	/* Making the boxes reads controls back into the document, which is no
	 * change to it. */
	c->reflowing = true;
	error = all ? make_all(c) : make_contents(c, boxes, count);
	hand_down(c);
	c->reflowing = false;
	forget_changes(c);
	free(boxes);
	if (error != NSERROR_OK || c->layout == NULL) {
		NSLOG(netsurf, WARNING, "making the boxes failed: %d", error);
		return error != NSERROR_OK ? error : NSERROR_BOX_CONVERT;
	}
	html_object_show_kept(c);
	nsu_getmonotonic_ms(&made);

	if (shown == false) {
		c->layout_wanted = true;
	} else if (c->base.locked) {
		/* within a layout, for the size that a container got */
		html_lay_out(c, c->base.available_width,
				c->base.available_height);
	} else if (c->had_initial_layout) {
		content__reformat(&c->base, false, c->base.available_width,
				c->base.available_height);
		if (check < 0)
			check = getenv("CHECK_REBUILD") != NULL;
		if (check && all == false)
			check_rebuild(c);
	}
	nsu_getmonotonic_ms(&laid_out);
	/* iframes that came, went or got a new src, once laid out */
	if (c->bw != NULL)
		browser_window_sync_iframes(c->bw);
	NSLOG(netsurf, INFO,
			"rebuilt %s%u: boxes %d ms, layout %d ms, styled %u",
			all ? "all " : "", all ? 1 : count, (int) (made - start),
			(int) (laid_out - made), styled);
	styled = 0;

	if (c->visible_select_menu != NULL &&
			c->visible_select_menu->box == NULL)
		c->visible_select_menu = NULL;	/* its control is gone */

	c->focus_moving = true;
	if (focused != NULL) {
		if (focused->box != NULL && focused->data.text.ta != NULL) {
			c->focus_owner.textarea = focused->box;
			textarea_set_range(focused->data.text.ta,
					caret_start, caret_end);
		} else {
			c->focus_type = HTML_FOCUS_SELF;
			c->focus_owner.self = true;
		}
	}
	c->focus_moving = false;

	if (shown) {
		html_focus_show(c);
		/* The objects that were awaited may be gone */
		if (c->base.locked)
			html_fire_load_soon(c);
		else
			html_proceed_to_done(c);
	}
	return NSERROR_OK;
}
/* exported function documented in html/private.h */
nserror html_js_reflow(html_content *c)
{
	nserror error;
	int turn;

	if (c->settling)
		return reflow(c);	/* by a layout below */
	c->settling = true;
	error = reflow(c);
	for (turn = 0; error == NSERROR_OK && html_containers_resized(c);
	     turn++) {
		if (turn == CONTAINER_TURNS) {
			NSLOG(netsurf, WARNING,
					"containers do not settle in %d turns",
					turn);
			break;
		}
		error = reflow(c);
	}
	c->settling = false;
	return error;
}

