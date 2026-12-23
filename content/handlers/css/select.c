/*
 * Copyright 2009 John-Mark Bell <jmb@netsurf-browser.org>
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

#include <assert.h>
#include <string.h>
#include <strings.h>

#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "netsurf/plot_style.h"
#include "netsurf/url_db.h"
#include "desktop/system_colour.h"

#include "css/internal.h"
#include "css/hints.h"
#include "css/select.h"
#include "html/rebuild.h"
#include "html/activation.h"

static css_error node_name(void *pw, void *node, css_qname *qname);
static css_error node_classes(void *pw, void *node,
		lwc_string ***classes, uint32_t *n_classes);
static css_error node_id(void *pw, void *node, lwc_string **id);
static css_error named_parent_node(void *pw, void *node,
		const css_qname *qname, void **parent);
static css_error named_sibling_node(void *pw, void *node,
		const css_qname *qname, void **sibling);
static css_error named_generic_sibling_node(void *pw, void *node,
		const css_qname *qname, void **sibling);
static css_error parent_node(void *pw, void *node, void **parent);
static css_error sibling_node(void *pw, void *node, void **sibling);
static css_error node_has_name(void *pw, void *node,
		const css_qname *qname, bool *match);
static css_error node_has_class(void *pw, void *node,
		lwc_string *name, bool *match);
static css_error node_has_id(void *pw, void *node,
		lwc_string *name, bool *match);
static css_error node_has_attribute(void *pw, void *node,
		const css_qname *qname, bool *match);
static css_error node_has_attribute_equal(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_has_attribute_dashmatch(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_has_attribute_includes(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_has_attribute_prefix(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_has_attribute_suffix(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_has_attribute_substring(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match);
static css_error node_is_root(void *pw, void *node, bool *match);
static css_error node_count_siblings(void *pw, void *node,
		bool same_name, bool after, int32_t *count);
static css_error node_is_empty(void *pw, void *node, bool *match);
static css_error style_counts_siblings(void *pw, void *node,
		bool same_name, bool after, int32_t *count);
static css_error style_asks_empty(void *pw, void *node, bool *match);
static css_error node_is_last(void *pw, void *node, bool same_name,
		bool *match);
static css_error style_asks_last(void *pw, void *node, bool same_name,
		bool *match);
static css_error node_is_link(void *pw, void *node, bool *match);
static css_error node_is_hover(void *pw, void *node, bool *match);
static css_error node_is_active(void *pw, void *node, bool *match);
static css_error node_is_focus(void *pw, void *node, bool *match);
static css_error node_is_defined(void *pw, void *node, bool *match);
static css_error first_child_node(void *pw, void *node, void **child);
static css_error next_sibling_node(void *pw, void *node, void **sibling);
static css_error node_shadow_host(void *pw, void *node, void **host);
static css_error node_shadow_sheets(void *pw, void *node,
		css_select_ctx **sheets);
static css_error style_kept_answer(void *pw, void *node,
		const css_selector_list *list, bool *kept, bool *match);
static css_error style_has_answer(void *pw, void *node,
		css_selector_list *list, bool match);
static css_error style_container(void *pw, void *node, bool itself,
		lwc_string *name, uint32_t axes, bool *found,
		css_container *container);
static css_error node_is_enabled(void *pw, void *node, bool *match);
static css_error node_is_disabled(void *pw, void *node, bool *match);
static css_error node_is_checked(void *pw, void *node, bool *match);
static css_error node_is_target(void *pw, void *node, bool *match);
static css_error node_is_lang(void *pw, void *node,
		lwc_string *lang, bool *match);
static css_error ua_default_for_property(void *pw, uint32_t property,
		css_hint *hint);
static css_error set_libcss_node_data(void *pw, void *node,
		void *libcss_node_data);
static css_error get_libcss_node_data(void *pw, void *node,
		void **libcss_node_data);

/**
 * Selection callback table for libcss
 */
static css_select_handler selection_handler = {
	CSS_SELECT_HANDLER_VERSION_1,

	node_name,
	node_classes,
	node_id,
	named_ancestor_node,
	named_parent_node,
	named_sibling_node,
	named_generic_sibling_node,
	parent_node,
	sibling_node,
	node_has_name,
	node_has_class,
	node_has_id,
	node_has_attribute,
	node_has_attribute_equal,
	node_has_attribute_dashmatch,
	node_has_attribute_includes,
	node_has_attribute_prefix,
	node_has_attribute_suffix,
	node_has_attribute_substring,
	node_is_root,
	style_counts_siblings,
	style_asks_empty,
	node_is_link,
	node_is_visited,
	node_is_hover,
	node_is_active,
	node_is_focus,
	node_is_enabled,
	node_is_disabled,
	node_is_checked,
	node_is_target,
	node_is_lang,
	node_presentational_hint,
	ua_default_for_property,
	set_libcss_node_data,
	get_libcss_node_data,
	NULL,
	node_is_defined,
	first_child_node,
	next_sibling_node,
	node_shadow_host,
	node_shadow_sheets,
	style_kept_answer,
	style_has_answer,
	style_container,
	style_asks_last,
};

/** Leave an address as it is written: a declaration is kept as text, to be read
 * again where its base is known */
static css_error leave_url(void *pw, const char *base, lwc_string *rel,
		lwc_string **abs)
{
	*abs = lwc_string_ref(rel);
	return CSS_OK;
}

/**
 * Create an inline style
 *
 * \param data          Source data
 * \param len           Length of data in bytes
 * \param charset       Charset of data, or NULL if unknown
 * \param url           Base URL of document containing data, or NULL to leave
 *                      its addresses as they are
 * \param allow_quirks  True to permit CSS parsing quirks
 * \return Pointer to stylesheet, or NULL on failure.
 */
css_stylesheet *nscss_create_inline_style(const uint8_t *data, size_t len,
		const char *charset, const char *url, bool allow_quirks)
{
	css_stylesheet_params params;
	css_stylesheet *sheet;
	css_error error;

	params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
	params.level = CSS_LEVEL_DEFAULT;
	params.charset = charset;
	params.url = url != NULL ? url : "about:blank";
	params.title = NULL;
	params.allow_quirks = allow_quirks;
	params.inline_style = true;
	params.resolve = url != NULL ? nscss_resolve_url : leave_url;
	params.resolve_pw = NULL;
	params.import = NULL;
	params.import_pw = NULL;
	params.color = ns_system_colour;
	params.color_pw = NULL;
	params.font = NULL;
	params.font_pw = NULL;

	error = css_stylesheet_create(&params, &sheet);
	if (error != CSS_OK) {
		NSLOG(netsurf, INFO, "Failed creating sheet: %d", error);
		return NULL;
	}

	error = css_stylesheet_append_data(sheet, data, len);
	if (error != CSS_OK && error != CSS_NEEDDATA) {
		NSLOG(netsurf, INFO, "failed appending data: %d", error);
		css_stylesheet_destroy(sheet);
		return NULL;
	}

	error = css_stylesheet_data_done(sheet);
	if (error != CSS_OK) {
		NSLOG(netsurf, INFO, "failed completing parse: %d", error);
		css_stylesheet_destroy(sheet);
		return NULL;
	}

	return sheet;
}

/* exported interface documented in content/handlers/css/select.h */
css_stylesheet *nscss_create_sheet(const char *text, size_t len,
		const char *url, bool allow_quirks)
{
	css_stylesheet_params params;
	css_stylesheet *sheet;
	css_error error;

	memset(&params, 0, sizeof(params));
	params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
	params.level = CSS_LEVEL_DEFAULT;
	params.charset = "UTF-8";
	params.url = url;
	params.allow_quirks = allow_quirks;
	params.resolve = nscss_resolve_url;
	params.color = ns_system_colour;

	if (css_stylesheet_create(&params, &sheet) != CSS_OK)
		return NULL;
	error = css_stylesheet_append_data(sheet, (const uint8_t *) text, len);
	if (error == CSS_OK || error == CSS_NEEDDATA)
		error = css_stylesheet_data_done(sheet);
	if (error != CSS_OK) {
		NSLOG(netsurf, INFO, "failed reading a sheet: %d", error);
		css_stylesheet_destroy(sheet);
		return NULL;
	}
	return sheet;
}

/* Handler for libcss_node_data, stored as libdom node user data */
static void nscss_dom_user_data_handler(dom_node_operation operation,
		dom_string *key, void *data, struct dom_node *src,
		struct dom_node *dst)
{
	css_error error;

	if (dom_string_isequal(corestring_dom___ns_key_libcss_node_data,
			key) == false || data == NULL) {
		return;
	}

	switch (operation) {
	case DOM_NODE_CLONED:
		error = css_libcss_node_data_handler(&selection_handler,
				CSS_NODE_CLONED,
				NULL, src, dst, data);
		if (error != CSS_OK)
			NSLOG(netsurf, INFO,
			      "Failed to clone libcss_node_data.");
		break;

	case DOM_NODE_RENAMED:
		error = css_libcss_node_data_handler(&selection_handler,
				CSS_NODE_MODIFIED,
				NULL, src, NULL, data);
		if (error != CSS_OK)
			NSLOG(netsurf, INFO,
			      "Failed to update libcss_node_data.");
		break;

	case DOM_NODE_IMPORTED:
	case DOM_NODE_ADOPTED:
	case DOM_NODE_DELETED:
		error = css_libcss_node_data_handler(&selection_handler,
				CSS_NODE_DELETED,
				NULL, src, NULL, data);
		if (error != CSS_OK)
			NSLOG(netsurf, INFO,
			      "Failed to delete libcss_node_data.");
		break;

	default:
		NSLOG(netsurf, INFO, "User data operation not handled.");
		assert(0);
	}
}

/** A selector list as the one rule of its own sheet */
struct nscss_query {
	css_stylesheet *sheet;
	nscss_select_ctx ctx;
};

/**
 * Tell whether text can only be the selector part of a rule
 *
 * The query is parsed as "<text>{...}", so text that closes or opens a
 * block, ends a statement or starts an at-rule would be read as more than
 * a selector.
 */
static bool nscss_query_is_selector_text(const char *text, size_t len)
{
	bool blank = true;
	char quote = 0;
	size_t i;

	for (i = 0; i < len; i++) {
		char c = text[i];

		if (c == '\\') {
			if (++i == len)
				return false;
			blank = false;
		} else if (quote != 0) {
			if (c == quote)
				quote = 0;
		} else if (c == '"' || c == '\'') {
			quote = c;
		} else if (c == '{' || c == '}' || c == ';' || c == '@') {
			return false;
		} else if (c != ' ' && c != '\t' && c != '\n' &&
				c != '\r' && c != '\f') {
			blank = false;
		}
	}

	return blank == false && quote == 0;
}

/* exported interface documented in content/handlers/css/select.h */
void nscss_query_destroy(nscss_query *query)
{
	if (query == NULL)
		return;

	if (query->ctx.ctx != NULL)
		css_select_ctx_destroy(query->ctx.ctx);
	if (query->sheet != NULL)
		css_stylesheet_destroy(query->sheet);
	if (query->ctx.universal != NULL)
		lwc_string_unref(query->ctx.universal);
	free(query);
}

/* exported interface documented in content/handlers/css/select.h */
css_error nscss_query_create(const char *selectors, size_t len,
		nscss_query **query_out)
{
	/* with the space: libcss takes "p >{" for "p{" */
	static const char block[] = " {color:#000}";
	css_stylesheet_params params;
	nscss_query *query;
	css_error error;
	uint32_t count;

	if (!nscss_query_is_selector_text(selectors, len))
		return CSS_INVALID;

	query = calloc(1, sizeof(*query));
	if (query == NULL)
		return CSS_NOMEM;

	memset(&params, 0, sizeof(params));
	params.params_version = CSS_STYLESHEET_PARAMS_VERSION_1;
	params.level = CSS_LEVEL_DEFAULT;
	params.charset = "UTF-8";
	params.url = "about:blank";
	params.resolve = nscss_resolve_url;
	params.color = ns_system_colour;

	error = css_stylesheet_create(&params, &query->sheet);
	if (error != CSS_OK)
		goto failed;

	error = css_stylesheet_append_data(query->sheet,
			(const uint8_t *) selectors, len);
	if (error != CSS_OK && error != CSS_NEEDDATA)
		goto failed;

	error = css_stylesheet_append_data(query->sheet,
			(const uint8_t *) block, sizeof(block) - 1);
	if (error != CSS_OK && error != CSS_NEEDDATA)
		goto failed;

	error = css_stylesheet_data_done(query->sheet);
	if (error != CSS_OK)
		goto failed;

	error = css_stylesheet_count_rules(query->sheet, &count);
	if (error != CSS_OK)
		goto failed;
	if (count != 1) {
		error = CSS_INVALID;
		goto failed;
	}

	error = css_select_ctx_create(&query->ctx.ctx);
	if (error != CSS_OK)
		goto failed;

	error = css_select_ctx_append_sheet(query->ctx.ctx, query->sheet,
			CSS_ORIGIN_AUTHOR, NULL);
	if (error != CSS_OK)
		goto failed;

	if (lwc_intern_string("*", 1, &query->ctx.universal) != lwc_error_ok) {
		error = CSS_NOMEM;
		goto failed;
	}

	*query_out = query;
	return CSS_OK;

failed:
	nscss_query_destroy(query);
	return error;
}

/* Script must not learn from :visited where the user has been */
static css_error query_node_is_visited(void *pw, void *node, bool *match)
{
	*match = false;
	return CSS_OK;
}

static css_error query_node_is_scope(void *pw, void *node, bool *match)
{
	const nscss_select_ctx *ctx = pw;
	dom_node_type type;

	*match = ctx->scope == node;
	/* a document's :scope is its root element (Selectors 4, 3.3) */
	if (*match == false && ctx->scope != NULL &&
			dom_node_get_node_type(ctx->scope, &type) ==
			DOM_NO_ERR && type == DOM_DOCUMENT_NODE)
		return node_is_root(pw, node, match);
	return CSS_OK;
}

/* exported interface documented in content/handlers/css/select.h */
css_error nscss_query_match(nscss_query *query, dom_node *node,
		const dom_node *scope, bool *match)
{
	/* The sheet has no media query and no length in a media query, so
	 * nothing of these is read beyond the media type. */
	static const css_media media = { .type = CSS_MEDIA_SCREEN };
	static const css_unit_ctx unit_ctx;
	css_select_handler query_handler = selection_handler;

	query_handler.node_is_visited = query_node_is_visited;
	query_handler.node_count_siblings = node_count_siblings;
	query_handler.node_is_empty = node_is_empty;
	query_handler.node_is_last = node_is_last;
	query_handler.node_is_scope = query_node_is_scope;
	query_handler.node_shadow_host = NULL;
	query_handler.node_kept_answer = NULL;
	query_handler.node_has_answer = NULL;
	query_handler.node_container = NULL;
	query->ctx.scope = scope;
	query->ctx.focus = html_focus_in_document_of(node);

	return css_select_matches(query->ctx.ctx, node, &unit_ctx, &media,
			&query_handler, &query->ctx, match);
}

/**
 * Complete the styles selected for a node with those it inherits
 *
 * \return the styles, or NULL on failure, when they are destroyed
 */
static css_select_results *nscss_compose(nscss_select_ctx *ctx,
		css_select_results *styles, const css_unit_ctx *unit_len_ctx)
{
	css_computed_style *composed;
	int pseudo_element;
	css_error error;

	/* If there's a parent style, compose with partial to obtain
	 * complete computed style for element */
	if (ctx->parent_style != NULL) {
		/* Complete the computed style, by composing with the parent
		 * element's style */
		error = css_computed_style_compose(ctx->parent_style,
				styles->styles[CSS_PSEUDO_ELEMENT_NONE],
				unit_len_ctx, &composed);
		if (error != CSS_OK) {
			css_select_results_destroy(styles);
			return NULL;
		}

		/* Replace select_results style with composed style */
		css_computed_style_destroy(
				styles->styles[CSS_PSEUDO_ELEMENT_NONE]);
		styles->styles[CSS_PSEUDO_ELEMENT_NONE] = composed;
	}

	for (pseudo_element = CSS_PSEUDO_ELEMENT_NONE + 1;
			pseudo_element < CSS_PSEUDO_ELEMENT_COUNT;
			pseudo_element++) {

		if (pseudo_element == CSS_PSEUDO_ELEMENT_FIRST_LETTER ||
				pseudo_element == CSS_PSEUDO_ELEMENT_FIRST_LINE)
			/* TODO: Handle first-line and first-letter pseudo
			 *       element computed style completion */
			continue;

		if (styles->styles[pseudo_element] == NULL)
			/* There were no rules concerning this pseudo element */
			continue;

		/* Complete the pseudo element's computed style, by composing
		 * with the base element's style */
		error = css_computed_style_compose(
				styles->styles[CSS_PSEUDO_ELEMENT_NONE],
				styles->styles[pseudo_element],
				unit_len_ctx, &composed);
		if (error != CSS_OK) {
			/* TODO: perhaps this shouldn't be quite so
			 * catastrophic? */
			css_select_results_destroy(styles);
			return NULL;
		}

		/* Replace select_results style with composed style */
		css_computed_style_destroy(styles->styles[pseudo_element]);
		styles->styles[pseudo_element] = composed;
	}

	return styles;
}

/**
 * Get style selection results for an element
 * \param ctx             CSS selection context
 * \param n               Element to select for
 * \param media           Permitted media types
 * \param unit_unit_len_ctx    Unit length conversion context
 * \param inline_style    Inline style associated with element, or NULL
 * \return Pointer to selection results (containing computed styles),
 *         or NULL on failure
 */
css_select_results *nscss_get_style(nscss_select_ctx *ctx, dom_node *n,
		const css_media *media,
		const css_unit_ctx *unit_len_ctx,
		const css_stylesheet *inline_style)
{
	css_select_results *styles;
	css_error error;

	/* Select style for node */
	error = css_select_style(ctx->ctx, n, unit_len_ctx, media, inline_style,
			ctx->parent_custom, &selection_handler, ctx, &styles);

	if (error != CSS_OK || styles == NULL) {
		/* Failed selecting partial style -- bail out */
		return NULL;
	}

	return nscss_compose(ctx, styles, unit_len_ctx);
}

/* exported interface documented in content/handlers/css/select.h */
css_select_results *nscss_compose_again(nscss_select_ctx *ctx, dom_node *n,
		const css_unit_ctx *unit_len_ctx)
{
	css_select_results *styles;
	void *data;

	if (get_libcss_node_data(ctx, n, &data) != CSS_OK ||
			css_select_results_from_node_data(data,
			ctx->parent_custom, &styles) != CSS_OK || styles == NULL)
		return NULL;

	return nscss_compose(ctx, styles, unit_len_ctx);
}

/* exported interface documented in content/handlers/css/select.h */
bool nscss_styles_node(nscss_select_ctx *ctx, dom_node *n,
		const css_media *media, const css_unit_ctx *unit_len_ctx)
{
	css_select_handler handler = selection_handler;
	bool styles = true;

	/* The sheet is one of rules that changed, and goes */
	handler.node_kept_answer = NULL;
	handler.node_has_answer = NULL;
	css_select_styles_node(ctx->ctx, n, unit_len_ctx, media,
			&handler, ctx, &styles);
	return styles;
}

/* exported interface documented in content/handlers/css/select.h */
bool nscss_node_has(nscss_select_ctx *ctx, dom_node *n,
		const css_selector_list *list)
{
	bool has = false;

	css_select_has(ctx->ctx, n, list, &selection_handler, ctx, &has);
	return has;
}

/* exported interface documented in content/handlers/css/select.h */
void nscss_forget_node(dom_node *n)
{
	void *data;

	if (get_libcss_node_data(NULL, n, &data) != CSS_OK || data == NULL)
		return;
	/* this destroys it and has the node drop it */
	css_libcss_node_data_handler(&selection_handler, CSS_NODE_MODIFIED,
			NULL, n, NULL, data);
}

/**
 * Get a blank style
 *
 * \param ctx           CSS selection context
 * \param unit_unit_len_ctx  Unit length conversion context
 * \param parent        Parent style to cascade inherited properties from
 * \return Pointer to blank style, or NULL on failure
 */
css_computed_style *nscss_get_blank_style(nscss_select_ctx *ctx,
		const css_unit_ctx *unit_len_ctx,
		const css_computed_style *parent)
{
	css_computed_style *partial, *composed;
	css_error error;

	error = css_select_default_style(ctx->ctx,
			&selection_handler, ctx, &partial);
	if (error != CSS_OK) {
		return NULL;
	}

	/* TODO: Do we really need to compose?  Initial style shouldn't
	 * have any inherited properties. */
	error = css_computed_style_compose(parent, partial,
			unit_len_ctx, &composed);
	css_computed_style_destroy(partial);
	if (error != CSS_OK) {
		css_computed_style_destroy(composed);
		return NULL;
	}

	return composed;
}

/******************************************************************************
 * Style selection callbacks                                                  *
 ******************************************************************************/

/**
 * Callback to retrieve a node's name.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Pointer to location to receive node name
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 */
css_error node_name(void *pw, void *node, css_qname *qname)
{
	dom_node *n = node;
	dom_string *name;
	dom_exception err;

	err = dom_node_get_node_name(n, &name);
	if (err != DOM_NO_ERR)
		return CSS_NOMEM;

	qname->ns = NULL;

	err = dom_string_intern(name, &qname->name);
	if (err != DOM_NO_ERR) {
		dom_string_unref(name);
		return CSS_NOMEM;
	}

	dom_string_unref(name);

	return CSS_OK;
}

/**
 * Callback to retrieve a node's classes.
 *
 * \param pw         HTML document
 * \param node       DOM node
 * \param classes    Pointer to location to receive class name array
 * \param n_classes  Pointer to location to receive length of class name array
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \note The returned array will be destroyed by libcss. Therefore, it must
 *       be allocated using the same allocator as used by libcss during style
 *       selection.
 */
css_error node_classes(void *pw, void *node,
		lwc_string ***classes, uint32_t *n_classes)
{
	dom_node *n = node;
	dom_exception err;

	*classes = NULL;
	*n_classes = 0;

	err = dom_element_get_classes(n, classes, n_classes);
	if (err != DOM_NO_ERR)
		return CSS_NOMEM;

	return CSS_OK;
}

/**
 * Callback to retrieve a node's ID.
 *
 * \param pw    HTML document
 * \param node  DOM node
 * \param id    Pointer to location to receive id value
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 */
css_error node_id(void *pw, void *node, lwc_string **id)
{
	dom_node *n = node;
	dom_string *attr;
	dom_exception err;

	*id = NULL;

	/** \todo Assumes an HTML DOM */
	err = dom_html_element_get_id(n, &attr);
	if (err != DOM_NO_ERR)
		return CSS_NOMEM;

	if (attr != NULL) {
		err = dom_string_intern(attr, id);
		if (err != DOM_NO_ERR) {
			dom_string_unref(attr);
			return CSS_NOMEM;
		}
		dom_string_unref(attr);
	}

	return CSS_OK;
}

/**
 * Callback to find a named ancestor node.
 *
 * \param pw        HTML document
 * \param node      DOM node
 * \param qname     Node name to search for
 * \param ancestor  Pointer to location to receive ancestor
 * \return CSS_OK.
 *
 * \post \a ancestor will contain the result, or NULL if there is no match
 */
css_error named_ancestor_node(void *pw, void *node,
		const css_qname *qname, void **ancestor)
{
	dom_element_named_ancestor_node(node, qname->name,
			(struct dom_element **)ancestor);
	dom_node_unref(*ancestor);

	return CSS_OK;
}

/**
 * Callback to find a named parent node
 *
 * \param pw      HTML document
 * \param node    DOM node
 * \param qname   Node name to search for
 * \param parent  Pointer to location to receive parent
 * \return CSS_OK.
 *
 * \post \a parent will contain the result, or NULL if there is no match
 */
css_error named_parent_node(void *pw, void *node,
		const css_qname *qname, void **parent)
{
	dom_element_named_parent_node(node, qname->name,
			(struct dom_element **)parent);
	dom_node_unref(*parent);

	return CSS_OK;
}

/**
 * Callback to find a named sibling node.
 *
 * \param pw       HTML document
 * \param node     DOM node
 * \param qname    Node name to search for
 * \param sibling  Pointer to location to receive sibling
 * \return CSS_OK.
 *
 * \post \a sibling will contain the result, or NULL if there is no match
 */
css_error named_sibling_node(void *pw, void *node,
		const css_qname *qname, void **sibling)
{
	dom_node *n = node;
	dom_node *prev;
	dom_exception err;

	*sibling = NULL;

	/* Find sibling element */
	err = dom_node_get_previous_sibling(n, &n);
	if (err != DOM_NO_ERR)
		return CSS_OK;

	while (n != NULL) {
		dom_node_type type;

		err = dom_node_get_node_type(n, &type);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		if (type == DOM_ELEMENT_NODE)
			break;

		err = dom_node_get_previous_sibling(n, &prev);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		dom_node_unref(n);
		n = prev;
	}

	if (n != NULL) {
		dom_string *name;

		err = dom_node_get_node_name(n, &name);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		dom_node_unref(n);

		if (dom_string_caseless_lwc_isequal(name, qname->name)) {
			*sibling = n;
		}

		dom_string_unref(name);
	}

	return CSS_OK;
}

/**
 * Callback to find a named generic sibling node.
 *
 * \param pw       HTML document
 * \param node     DOM node
 * \param qname    Node name to search for
 * \param sibling  Pointer to location to receive ancestor
 * \return CSS_OK.
 *
 * \post \a sibling will contain the result, or NULL if there is no match
 */
css_error named_generic_sibling_node(void *pw, void *node,
		const css_qname *qname, void **sibling)
{
	dom_node *n = node;
	dom_node *prev;
	dom_exception err;

	*sibling = NULL;

	err = dom_node_get_previous_sibling(n, &n);
	if (err != DOM_NO_ERR)
		return CSS_OK;

	while (n != NULL) {
		dom_node_type type;
		dom_string *name;

		err = dom_node_get_node_type(n, &type);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		if (type == DOM_ELEMENT_NODE) {
			err = dom_node_get_node_name(n, &name);
			if (err != DOM_NO_ERR) {
				dom_node_unref(n);
				return CSS_OK;
			}

			if (dom_string_caseless_lwc_isequal(name,
					qname->name)) {
				dom_string_unref(name);
				dom_node_unref(n);
				*sibling = n;
				break;
			}
			dom_string_unref(name);
		}

		err = dom_node_get_previous_sibling(n, &prev);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		dom_node_unref(n);
		n = prev;
	}

	return CSS_OK;
}

/**
 * Callback to retrieve the parent of a node.
 *
 * \param pw      HTML document
 * \param node    DOM node
 * \param parent  Pointer to location to receive parent
 * \return CSS_OK.
 *
 * \post \a parent will contain the result, or NULL if there is no match
 */
css_error parent_node(void *pw, void *node, void **parent)
{
	dom_element_parent_node(node, (struct dom_element **)parent);
	dom_node_unref(*parent);

	return CSS_OK;
}

/**
 * Callback to retrieve the preceding sibling of a node.
 *
 * \param pw       HTML document
 * \param node     DOM node
 * \param sibling  Pointer to location to receive sibling
 * \return CSS_OK.
 *
 * \post \a sibling will contain the result, or NULL if there is no match
 */
css_error sibling_node(void *pw, void *node, void **sibling)
{
	dom_node *n = node;
	dom_node *prev;
	dom_exception err;

	*sibling = NULL;

	/* Find sibling element */
	err = dom_node_get_previous_sibling(n, &n);
	if (err != DOM_NO_ERR)
		return CSS_OK;

	while (n != NULL) {
		dom_node_type type;

		err = dom_node_get_node_type(n, &type);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		if (type == DOM_ELEMENT_NODE)
			break;

		err = dom_node_get_previous_sibling(n, &prev);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_OK;
		}

		dom_node_unref(n);
		n = prev;
	}

	if (n != NULL) {
		/** \todo Sort out reference counting */
		dom_node_unref(n);

		*sibling = n;
	}

	return CSS_OK;
}

/**
 * Callback to determine if a node has the given name.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_name(void *pw, void *node,
		const css_qname *qname, bool *match)
{
	nscss_select_ctx *ctx = pw;
	dom_node *n = node;

	if (lwc_string_isequal(qname->name, ctx->universal, match) ==
			lwc_error_ok && *match == false) {
		dom_string *name;
		dom_exception err;

		err = dom_node_get_node_name(n, &name);
		if (err != DOM_NO_ERR)
			return CSS_OK;

		/* Element names are case insensitive in HTML */
		*match = dom_string_caseless_lwc_isequal(name, qname->name);

		dom_string_unref(name);
	}

	return CSS_OK;
}

/**
 * Callback to determine if a node has the given class.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param name   Name to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_class(void *pw, void *node,
		lwc_string *name, bool *match)
{
	dom_node *n = node;
	dom_exception err;

	/** \todo: Ensure that libdom performs case-insensitive
	 * matching in quirks mode */
	err = dom_element_has_class(n, name, match);

	assert(err == DOM_NO_ERR);

	return CSS_OK;
}

/**
 * Callback to determine if a node has the given id.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param name   Name to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_id(void *pw, void *node,
		lwc_string *name, bool *match)
{
	dom_node *n = node;
	dom_string *attr;
	dom_exception err;

	*match = false;

	/** \todo Assumes an HTML DOM */
	err = dom_html_element_get_id(n, &attr);
	if (err != DOM_NO_ERR)
		return CSS_OK;

	if (attr != NULL) {
		*match = dom_string_lwc_isequal(attr, name);

		dom_string_unref(attr);
	}

	return CSS_OK;
}

/**
 * Tell whether an HTML attribute's value is matched ignoring ASCII case
 *
 * All others are case-sensitive. The list is that of the HTML standard,
 * 4.16.2 "Case-sensitivity of selectors".
 */
static bool attribute_value_is_caseless(lwc_string *name)
{
	static const char * const names[] = {
		"accept", "accept-charset", "align", "alink", "axis",
		"bgcolor", "charset", "checked", "clear", "codetype",
		"color", "compact", "declare", "defer", "dir", "direction",
		"disabled", "enctype", "face", "frame", "hreflang",
		"http-equiv", "lang", "language", "link", "media", "method",
		"multiple", "nohref", "noresize", "noshade", "nowrap",
		"readonly", "rel", "rev", "rules", "scope", "scrolling",
		"selected", "shape", "target", "text", "type", "valign",
		"valuetype", "vlink"
	};
	const size_t len = lwc_string_length(name);
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strlen(names[i]) == len && strncasecmp(names[i],
				lwc_string_data(name), len) == 0)
			return true;
	}

	return false;
}

/**
 * Get a name in a selector as the document has it
 *
 * Making it anew each time means to look it up among all strings, which took
 * most of the time of selecting on a page with hundreds of names (YouTube)
 * while names that share a slot replaced each other here.
 *
 * \param name  The name
 * \param out   Updated to it, for the caller to unref
 * \param caseless  Updated to whether the case of its values does not matter,
 *                  if it is an attribute; may be NULL
 * \return DOM_NO_ERR on success, appropriate error otherwise
 */
static dom_exception dom_name(lwc_string *name, dom_string **out,
		bool *caseless)
{
	static struct known_name {
		lwc_string *name;
		dom_string *string;
		bool caseless;
	} *names;
	static unsigned int size, count;	/* size is a power of two */
	struct known_name *known;
	unsigned int i;
	dom_exception err;

	/* Safety limit: beyond it the names of all pages there were are
	 * forgotten. It only has to be more than one page has. */
	if (count == 8192) {
		for (i = 0; i < size; i++) {
			if (names[i].name != NULL) {
				lwc_string_unref(names[i].name);
				dom_string_unref(names[i].string);
			}
		}
		free(names);
		names = NULL;
		size = count = 0;
	}
	if (count * 2 >= size) {
		unsigned int more = size == 0 ? 256 : size * 2;
		struct known_name *bigger = calloc(more, sizeof(*bigger));

		if (bigger == NULL)
			return DOM_NO_MEM_ERR;
		for (i = 0; i < size; i++) {
			unsigned int k;

			if (names[i].name == NULL)
				continue;
			k = lwc_string_hash_value(names[i].name);
			while (bigger[k & (more - 1)].name != NULL)
				k++;
			bigger[k & (more - 1)] = names[i];
		}
		free(names);
		names = bigger;
		size = more;
	}

	i = lwc_string_hash_value(name);
	while (names[i & (size - 1)].name != NULL &&
			names[i & (size - 1)].name != name)
		i++;
	known = &names[i & (size - 1)];
	if (known->name == NULL) {
		err = dom_string_create_interned(
				(const uint8_t *) lwc_string_data(name),
				lwc_string_length(name), &known->string);
		if (err != DOM_NO_ERR)
			return err;
		known->name = lwc_string_ref(name);
		known->caseless = attribute_value_is_caseless(name);
		count++;
	}
	*out = dom_string_ref(known->string);
	if (caseless != NULL)
		*caseless = known->caseless;
	return DOM_NO_ERR;
}

/**
 * Callback to determine if a node has an attribute with the given name.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute(void *pw, void *node,
		const css_qname *qname, bool *match)
{
	dom_node *n = node;
	dom_string *name;
	dom_exception err;

	err = dom_name(qname->name, &name, NULL);
	if (err != DOM_NO_ERR)
		return CSS_NOMEM;

	err = dom_element_has_attribute(n, name, match);
	if (err != DOM_NO_ERR) {
		dom_string_unref(name);
		return CSS_OK;
	}

	dom_string_unref(name);

	return CSS_OK;
}

/** The comparisons an attribute selector can ask for */
enum attribute_test {
	ATTRIBUTE_EQUAL,
	ATTRIBUTE_DASHMATCH,
	ATTRIBUTE_INCLUDES,
	ATTRIBUTE_PREFIX,
	ATTRIBUTE_SUFFIX,
	ATTRIBUTE_SUBSTRING
};

/** Whether c is ASCII whitespace, which separates the words of a value */
static bool is_word_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

/**
 * Compare an attribute of an element with the value in a selector
 *
 * \param node   DOM node
 * \param qname  Name of the attribute
 * \param value  Value in the selector
 * \param test   Comparison to make
 * \param match  Updated with the result
 * \return CSS_OK, or CSS_NOMEM on memory exhaustion.
 */
static css_error attribute_value_match(dom_node *node, const css_qname *qname,
		lwc_string *value, enum attribute_test test, bool *match)
{
	int (*compare)(const char *, const char *, size_t);
	bool caseless;
	const char *want = lwc_string_data(value);
	const size_t wlen = lwc_string_length(value);
	const char *data;
	size_t len, i, start;
	dom_string *name;
	dom_string *atr_val;
	dom_exception err;

	*match = false;

	/* An empty value is equal to itself; it is no word or part
	 * (Selectors 3, 6.3.1 and 6.3.2) */
	if (wlen == 0 && test != ATTRIBUTE_EQUAL &&
			test != ATTRIBUTE_DASHMATCH)
		return CSS_OK;

	err = dom_name(qname->name, &name, &caseless);
	if (err != DOM_NO_ERR)
		return CSS_NOMEM;
	compare = caseless ? strncasecmp : strncmp;

	err = dom_element_get_attribute(node, name, &atr_val);
	dom_string_unref(name);
	if ((err != DOM_NO_ERR) || (atr_val == NULL))
		return CSS_OK;

	data = (const char *) dom_string_data(atr_val);
	len = dom_string_byte_length(atr_val);

	switch (test) {
	case ATTRIBUTE_EQUAL:
		*match = len == wlen && compare(data, want, wlen) == 0;
		break;

	case ATTRIBUTE_DASHMATCH:
		*match = len >= wlen && compare(data, want, wlen) == 0 &&
				(len == wlen || data[wlen] == '-');
		break;

	case ATTRIBUTE_PREFIX:
		*match = len >= wlen && compare(data, want, wlen) == 0;
		break;

	case ATTRIBUTE_SUFFIX:
		*match = len >= wlen &&
				compare(data + len - wlen, want, wlen) == 0;
		break;

	case ATTRIBUTE_SUBSTRING:
		for (i = 0; i + wlen <= len && *match == false; i++)
			*match = compare(data + i, want, wlen) == 0;
		break;

	case ATTRIBUTE_INCLUDES:
		for (i = 0, start = 0; i <= len && *match == false; i++) {
			if (i == len || is_word_space(data[i])) {
				*match = i - start == wlen && compare(
						data + start, want, wlen) == 0;
				start = i + 1;
			}
		}
		break;
	}

	dom_string_unref(atr_val);

	return CSS_OK;
}

/**
 * Callback to determine if a node has an attribute with given name and value.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_equal(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_EQUAL,
			match);
}

/**
 * Callback to determine if a node has an attribute with the given name whose
 * value dashmatches that given.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_dashmatch(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_DASHMATCH,
			match);
}

/**
 * Callback to determine if a node has an attribute with the given name whose
 * value includes that given.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_includes(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_INCLUDES,
			match);
}

/**
 * Callback to determine if a node has an attribute with the given name whose
 * value has the prefix given.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_prefix(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_PREFIX,
			match);
}

/**
 * Callback to determine if a node has an attribute with the given name whose
 * value has the suffix given.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_suffix(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_SUFFIX,
			match);
}

/**
 * Callback to determine if a node has an attribute with the given name whose
 * value contains the substring given.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param qname  Name to match
 * \param value  Value to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK on success,
 *         CSS_NOMEM on memory exhaustion.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_has_attribute_substring(void *pw, void *node,
		const css_qname *qname, lwc_string *value,
		bool *match)
{
	return attribute_value_match(node, qname, value, ATTRIBUTE_SUBSTRING,
			match);
}

/**
 * Callback to determine if a node is the root node of the document.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_root(void *pw, void *node, bool *match)
{
	dom_node *n = node;
	dom_node *parent;
	dom_node_type type;
	dom_exception err;

	err = dom_node_get_parent_node(n, &parent);
	if (err != DOM_NO_ERR) {
		return CSS_NOMEM;
	}

	if (parent != NULL) {
		err = dom_node_get_node_type(parent, &type);

		dom_node_unref(parent);

		if (err != DOM_NO_ERR)
			return CSS_NOMEM;

		if (type != DOM_DOCUMENT_NODE) {
			*match = false;
			return CSS_OK;
		}
	}

	*match = true;

	return CSS_OK;
}

static int
node_count_siblings_check(dom_node *node,
			  bool check_name,
			  dom_string *name)
{
	dom_node_type type;
	int ret = 0;
	dom_exception exc;

	if (node == NULL)
		return 0;

	exc = dom_node_get_node_type(node, &type);
	if ((exc != DOM_NO_ERR) || (type != DOM_ELEMENT_NODE)) {
		return 0;
	}

	if (check_name) {
		dom_string *node_name = NULL;
		exc = dom_node_get_node_name(node, &node_name);

		if ((exc == DOM_NO_ERR) && (node_name != NULL)) {

			if (dom_string_caseless_isequal(name,
							node_name)) {
				ret = 1;
			}
			dom_string_unref(node_name);
		}
	} else {
		ret = 1;
	}

	return ret;
}

/**
 * Callback to count a node's siblings.
 *
 * \param pw         HTML document
 * \param n          DOM node
 * \param same_name  Only count siblings with the same name, or all
 * \param after      Count anteceding instead of preceding siblings
 * \param count      Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a count will contain the number of siblings
 */
css_error node_count_siblings(void *pw, void *n, bool same_name,
		bool after, int32_t *count)
{
	int32_t cnt = 0;
	dom_exception exc;
	dom_string *node_name = NULL;

	if (same_name) {
		dom_node *node = n;
		exc = dom_node_get_node_name(node, &node_name);
		if ((exc != DOM_NO_ERR) || (node_name == NULL)) {
			return CSS_NOMEM;
		}
	}

	if (after) {
		dom_node *node = dom_node_ref(n);
		dom_node *next;

		do {
			exc = dom_node_get_next_sibling(node, &next);
			if ((exc != DOM_NO_ERR))
				break;

			dom_node_unref(node);
			node = next;

			cnt += node_count_siblings_check(node, same_name, node_name);
		} while (node != NULL);
	} else {
		dom_node *node = dom_node_ref(n);
		dom_node *next;

		do {
			exc = dom_node_get_previous_sibling(node, &next);
			if ((exc != DOM_NO_ERR))
				break;

			dom_node_unref(node);
			node = next;

			cnt += node_count_siblings_check(node, same_name, node_name);

		} while (node != NULL);
	}

	if (node_name != NULL) {
		dom_string_unref(node_name);
	}

	*count = cnt;
	return CSS_OK;
}

/** Whether no element, or none of the same name, comes after a node */
static css_error node_is_last(void *pw, void *n, bool same_name, bool *match)
{
	dom_node *node = dom_node_ref(n), *next;
	dom_string *name = NULL;

	if (same_name && (dom_node_get_node_name(node, &name) != DOM_NO_ERR ||
			name == NULL)) {
		dom_node_unref(node);
		return CSS_NOMEM;
	}
	*match = true;
	while (node != NULL && *match) {
		next = NULL;
		dom_node_get_next_sibling(node, &next);
		dom_node_unref(node);
		node = next;
		if (node_count_siblings_check(node, same_name, name) != 0)
			*match = false;
	}
	if (node != NULL)
		dom_node_unref(node);
	if (name != NULL)
		dom_string_unref(name);
	return CSS_OK;
}

/** The first element from a node on, whose reference is given up: the tree
 * holds it */
static void *element_from(dom_node *n)
{
	dom_node_type type;

	while (n != NULL && (dom_node_get_node_type(n, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE)) {
		dom_node *next = NULL;

		dom_node_get_next_sibling(n, &next);
		dom_node_unref(n);
		n = next;
	}
	if (n != NULL)
		dom_node_unref(n);
	return n;
}

static css_error first_child_node(void *pw, void *node, void **child)
{
	dom_node *n = NULL;

	dom_node_get_first_child(node, &n);
	*child = element_from(n);
	return CSS_OK;
}

static css_error next_sibling_node(void *pw, void *node, void **sibling)
{
	dom_node *n = NULL;

	dom_node_get_next_sibling(node, &n);
	*sibling = element_from(n);
	return CSS_OK;
}

static css_error node_shadow_host(void *pw, void *node, void **host)
{
	dom_node *parent = NULL;
	struct dom_shadow_root *root;

	*host = NULL;
	dom_node_get_parent_node(node, &parent);
	if (parent == NULL)
		return CSS_OK;
	root = dom_node_as_shadow_root(parent);
	if (root != NULL)
		*host = dom_shadow_root_host(root);
	dom_node_unref(parent);
	return CSS_OK;
}

static css_error node_shadow_sheets(void *pw, void *node,
		css_select_ctx **sheets)
{
	*sheets = html_shadow_select_ctx(node);
	return CSS_OK;
}

static css_error style_container(void *pw, void *node, bool itself,
		lwc_string *name, uint32_t axes, bool *found,
		css_container *container)
{
	*found = html_find_container(node, itself, name, axes, container);
	return CSS_OK;
}

static css_error style_kept_answer(void *pw, void *node,
		const css_selector_list *list, bool *kept, bool *match)
{
	*kept = html_kept_answer(node, list, match);
	return CSS_OK;
}

static css_error style_has_answer(void *pw, void *node,
		css_selector_list *list, bool match)
{
	html_note_answer(node, list, match);
	return CSS_OK;
}

/** node_count_siblings for a style, which is outdated when they change */
static css_error style_counts_siblings(void *pw, void *node,
		bool same_name, bool after, int32_t *count)
{
	if (after)
		html_note_counted_after(node);
	else
		html_note_counted_before(node);
	return node_count_siblings(pw, node, same_name, after, count);
}

/** node_is_last for a style, which is outdated when that changes */
static css_error style_asks_last(void *pw, void *node, bool same_name,
		bool *match)
{
	html_note_asked_last(node, same_name);
	return node_is_last(pw, node, same_name, match);
}

/** node_is_empty for a style, which is outdated when the node fills */
static css_error style_asks_empty(void *pw, void *node, bool *match)
{
	html_note_asked_empty(node);
	return node_is_empty(pw, node, match);
}

/**
 * Callback to determine if a node is empty.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node is empty and false otherwise.
 */
css_error node_is_empty(void *pw, void *node, bool *match)
{
	dom_node *n = node, *next;
	dom_exception err;

	*match = true;

	err = dom_node_get_first_child(n, &n);
	if (err != DOM_NO_ERR) {
		return CSS_BADPARM;
	}

	while (n != NULL) {
		dom_node_type ntype;
		err = dom_node_get_node_type(n, &ntype);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_BADPARM;
		}

		if (ntype == DOM_TEXT_NODE || ntype == DOM_CDATA_SECTION_NODE) {
			uint32_t length = 0;

			/* A node without data does not count */
			err = dom_characterdata_get_length(
					(dom_characterdata *) n, &length);
			*match = err == DOM_NO_ERR && length == 0;
		} else if (ntype == DOM_ELEMENT_NODE) {
			*match = false;
		}

		if (*match == false) {
			dom_node_unref(n);
			break;
		}

		err = dom_node_get_next_sibling(n, &next);
		if (err != DOM_NO_ERR) {
			dom_node_unref(n);
			return CSS_BADPARM;
		}
		dom_node_unref(n);
		n = next;
	}

	return CSS_OK;
}

/**
 * Callback to determine if a node is a linking element.
 *
 * \param pw     HTML document
 * \param n      DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_link(void *pw, void *n, bool *match)
{
	dom_node *node = n;
	dom_exception exc;
	dom_string *node_name = NULL;

	exc = dom_node_get_node_name(node, &node_name);
	if ((exc != DOM_NO_ERR) || (node_name == NULL)) {
		return CSS_NOMEM;
	}

	if (dom_string_caseless_lwc_isequal(node_name, corestring_lwc_a)) {
		bool has_href;
		exc = dom_element_has_attribute(node, corestring_dom_href,
				&has_href);
		if ((exc == DOM_NO_ERR) && (has_href)) {
			*match = true;
		} else {
			*match = false;
		}
	} else {
		*match = false;
	}
	dom_string_unref(node_name);

	return CSS_OK;
}

/**
 * Callback to determine if a node is a linking element whose target has been
 * visited.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_visited(void *pw, void *node, bool *match)
{
	nscss_select_ctx *ctx = pw;
	nsurl *url;
	nserror error;
	const struct url_data *data;

	dom_exception exc;
	dom_node *n = node;
	dom_string *s = NULL;

	*match = false;

	exc = dom_node_get_node_name(n, &s);
	if ((exc != DOM_NO_ERR) || (s == NULL)) {
		return CSS_NOMEM;
	}

	if (!dom_string_caseless_lwc_isequal(s, corestring_lwc_a)) {
		/* Can't be visited; not ancher element */
		dom_string_unref(s);
		return CSS_OK;
	}

	/* Finished with node name string */
	dom_string_unref(s);
	s = NULL;

	exc = dom_element_get_attribute(n, corestring_dom_href, &s);
	if ((exc != DOM_NO_ERR) || (s == NULL)) {
		/* Can't be visited; not got a URL */
		return CSS_OK;
	}

	/* Make href absolute */
	/* TODO: this duplicates what we do for box->href
	 *       should we put the absolute URL on the dom node? */
	error = nsurl_join(ctx->base_url, dom_string_data(s), &url);

	/* Finished with href string */
	dom_string_unref(s);

	if (error != NSERROR_OK) {
		/* Couldn't make nsurl object */
		return CSS_NOMEM;
	}

	data = urldb_get_url_data(url);

	/* Visited if in the db and has
	 * non-zero visit count */
	if (data != NULL && data->visits > 0)
		*match = true;

	nsurl_unref(url);

	return CSS_OK;
}

/**
 * Callback to determine if a node is currently being hovered over.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_hover(void *pw, void *node, bool *match)
{
	/** \todo Support hovering */

	*match = false;

	return CSS_OK;
}

/**
 * Callback to determine if a node is currently activated.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_active(void *pw, void *node, bool *match)
{
	/** \todo Support active nodes */

	*match = false;

	return CSS_OK;
}

/**
 * Callback to determine if a node has the input focus.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_focus(void *pw, void *node, bool *match)
{
	const nscss_select_ctx *ctx = pw;

	*match = ctx->focus == node;

	return CSS_OK;
}

/** Callback to determine if a node is defined: only a custom element, whose
 * name has a hyphen, may not be yet */
css_error node_is_defined(void *pw, void *node, bool *match)
{
	dom_string *name = NULL;

	*match = true;
	if (dom_node_get_node_name(node, &name) != DOM_NO_ERR || name == NULL)
		return CSS_OK;
	if (strchr(dom_string_data(name), '-') != NULL)
		*match = html_element_is_defined(node);
	dom_string_unref(name);
	return CSS_OK;
}

static dom_html_element_type element_type(dom_node *node)
{
	dom_html_element_type type;

	if (dom_html_element_get_tag_type(node, &type) != DOM_NO_ERR)
		return DOM_HTML_ELEMENT_TYPE__UNKNOWN;

	return type;
}

static bool has_disabled_attribute(dom_node *node)
{
	dom_string *name;
	bool has = false;

	if (dom_string_create_interned((const uint8_t *) "disabled", 8,
			&name) != DOM_NO_ERR)
		return false;

	if (dom_element_has_attribute(node, name, &has) != DOM_NO_ERR)
		has = false;
	dom_string_unref(name);

	return has;
}

/** Whether node is the first legend among the children of its parent */
static bool is_first_legend(dom_node *node)
{
	dom_node *prev = NULL;
	bool first = element_type(node) == DOM_HTML_ELEMENT_TYPE_LEGEND;

	sibling_node(NULL, node, (void **) &prev);
	while (first && prev != NULL) {
		first = element_type(prev) != DOM_HTML_ELEMENT_TYPE_LEGEND;
		sibling_node(NULL, prev, (void **) &prev);
	}

	return first;
}

/**
 * Tell whether an element that can be disabled is, or is not, disabled
 *
 * HTML 4.16.3: the attribute disables it; so does a disabled optgroup an
 * option, and a disabled fieldset the controls in it other than those in
 * its first legend.
 *
 * \param node      DOM node
 * \param disabled  Whether to match the disabled or the enabled ones
 * \param match     Updated with the result
 * \return CSS_OK.
 */
static css_error form_node_state(dom_node *node, bool disabled, bool *match)
{
	const dom_html_element_type type = element_type(node);
	dom_node *child = node, *parent = NULL;
	bool is_disabled;

	*match = false;

	switch (type) {
	case DOM_HTML_ELEMENT_TYPE_BUTTON:
	case DOM_HTML_ELEMENT_TYPE_INPUT:
	case DOM_HTML_ELEMENT_TYPE_SELECT:
	case DOM_HTML_ELEMENT_TYPE_TEXTAREA:
	case DOM_HTML_ELEMENT_TYPE_OPTGROUP:
	case DOM_HTML_ELEMENT_TYPE_OPTION:
	case DOM_HTML_ELEMENT_TYPE_FIELDSET:
		break;
	default:
		return CSS_OK;
	}

	is_disabled = has_disabled_attribute(node);

	parent_node(NULL, node, (void **) &parent);
	if (type == DOM_HTML_ELEMENT_TYPE_OPTION) {
		is_disabled |= parent != NULL && element_type(parent) ==
				DOM_HTML_ELEMENT_TYPE_OPTGROUP &&
				has_disabled_attribute(parent);
	} else if (type != DOM_HTML_ELEMENT_TYPE_OPTGROUP) {
		while (parent != NULL && is_disabled == false) {
			is_disabled = element_type(parent) ==
					DOM_HTML_ELEMENT_TYPE_FIELDSET &&
					has_disabled_attribute(parent) &&
					is_first_legend(child) == false;
			child = parent;
			parent_node(NULL, child, (void **) &parent);
		}
	}

	*match = is_disabled == disabled;

	return CSS_OK;
}

/**
 * Callback to determine if a node is enabled.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match with contain true if the node is enabled and false otherwise.
 */
css_error node_is_enabled(void *pw, void *node, bool *match)
{
	return form_node_state(node, false, match);
}

/**
 * Callback to determine if a node is disabled.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match with contain true if the node is disabled and false otherwise.
 */
css_error node_is_disabled(void *pw, void *node, bool *match)
{
	return form_node_state(node, true, match);
}

/**
 * Callback to determine if a node is checked.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match with contain true if the node is checked and false otherwise.
 */
css_error node_is_checked(void *pw, void *node, bool *match)
{
	dom_html_element_type type = element_type(node);
	dom_string *input_type = NULL;
	dom_exception err;

	*match = false;

	if (type == DOM_HTML_ELEMENT_TYPE_OPTION) {
		err = dom_html_option_element_get_selected(
				(dom_html_option_element *) node, match);
		return err == DOM_NO_ERR ? CSS_OK : CSS_NOMEM;
	}

	if (type != DOM_HTML_ELEMENT_TYPE_INPUT)
		return CSS_OK;

	err = dom_html_input_element_get_type(
			(dom_html_input_element *) node, &input_type);
	if (err != DOM_NO_ERR || input_type == NULL)
		return CSS_OK;

	if (dom_string_caseless_isequal(input_type, corestring_dom_checkbox) ||
			dom_string_caseless_isequal(input_type,
					corestring_dom_radio)) {
		err = dom_html_input_element_get_checked(
				(dom_html_input_element *) node, match);
	}
	dom_string_unref(input_type);

	return err == DOM_NO_ERR ? CSS_OK : CSS_NOMEM;
}

/**
 * Callback to determine if a node is the target of the document URL.
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match with contain true if the node matches and false otherwise.
 */
css_error node_is_target(void *pw, void *node, bool *match)
{
	/** \todo Support target */

	*match = false;

	return CSS_OK;
}

/**
 * Callback to determine if a node has the given language
 *
 * \param pw     HTML document
 * \param node   DOM node
 * \param lang   Language specifier to match
 * \param match  Pointer to location to receive result
 * \return CSS_OK.
 *
 * \post \a match will contain true if the node matches and false otherwise.
 */
css_error node_is_lang(void *pw, void *node,
		lwc_string *lang, bool *match)
{
	dom_node *n = dom_node_ref(node);
	const size_t len = lwc_string_length(lang);
	dom_string *name;

	*match = false;

	if (dom_string_create_interned((const uint8_t *) "lang", 4, &name) !=
			DOM_NO_ERR) {
		dom_node_unref(n);
		return CSS_NOMEM;
	}

	/* The nearest ancestor-or-self with the attribute decides
	 * (HTML 3.2.6.2); its value matches a range it begins with, up to
	 * a '-' (Selectors 3, 6.6.3) */
	while (n != NULL) {
		dom_node *parent = NULL;
		dom_string *value = NULL;

		if (dom_element_get_attribute(n, name, &value) == DOM_NO_ERR &&
				value != NULL) {
			const char *data = dom_string_data(value);
			size_t vlen = dom_string_byte_length(value);

			*match = len > 0 && vlen >= len &&
					strncasecmp(data, lwc_string_data(lang),
							len) == 0 &&
					(vlen == len || data[len] == '-');
			dom_string_unref(value);
			break;
		}

		dom_element_parent_node((dom_element *) n, (struct dom_element **) &parent);
		if (parent == NULL) {
			struct dom_shadow_root *root =
					dom_node_containing_shadow_root(n);

			/* what is in a shadow tree has its host's language */
			if (root != NULL)
				parent = dom_node_ref(dom_shadow_root_host(
						root));
		}
		dom_node_unref(n);
		n = parent;
	}

	if (n != NULL)
		dom_node_unref(n);
	dom_string_unref(name);

	return CSS_OK;
}

/**
 * Callback to retrieve the User-Agent defaults for a CSS property.
 *
 * \param pw        HTML document
 * \param property  Property to retrieve defaults for
 * \param hint      Pointer to hint object to populate
 * \return CSS_OK       on success,
 *         CSS_INVALID  if the property should not have a user-agent default.
 */
css_error ua_default_for_property(void *pw, uint32_t property, css_hint *hint)
{
	if (property == CSS_PROP_COLOR) {
		hint->data.color = 0xff000000;
		hint->status = CSS_COLOR_COLOR;
	} else if (property == CSS_PROP_FONT_FAMILY) {
		hint->data.strings = NULL;
		switch (nsoption_int(font_default)) {
		case PLOT_FONT_FAMILY_SANS_SERIF:
			hint->status = CSS_FONT_FAMILY_SANS_SERIF;
			break;
		case PLOT_FONT_FAMILY_SERIF:
			hint->status = CSS_FONT_FAMILY_SERIF;
			break;
		case PLOT_FONT_FAMILY_MONOSPACE:
			hint->status = CSS_FONT_FAMILY_MONOSPACE;
			break;
		case PLOT_FONT_FAMILY_CURSIVE:
			hint->status = CSS_FONT_FAMILY_CURSIVE;
			break;
		case PLOT_FONT_FAMILY_FANTASY:
			hint->status = CSS_FONT_FAMILY_FANTASY;
			break;
		}
	} else if (property == CSS_PROP_QUOTES) {
		/** \todo Not exactly useful :) */
		hint->data.strings = NULL;
		hint->status = CSS_QUOTES_NONE;
	} else if (property == CSS_PROP_VOICE_FAMILY) {
		/** \todo Fix this when we have voice-family done */
		hint->data.strings = NULL;
		hint->status = 0;
	} else {
		return CSS_INVALID;
	}

	return CSS_OK;
}

css_error set_libcss_node_data(void *pw, void *node, void *libcss_node_data)
{
	dom_node *n = node;
	dom_exception err;
	void *old_node_data;

	/* Set this node's node data */
	err = dom_node_set_user_data(n,
			corestring_dom___ns_key_libcss_node_data,
			libcss_node_data, nscss_dom_user_data_handler,
			(void *) &old_node_data);
	if (err != DOM_NO_ERR) {
		return CSS_NOMEM;
	}

	if (old_node_data != NULL && old_node_data != libcss_node_data &&
			libcss_node_data != NULL) {
		css_libcss_node_data_handler(&selection_handler,
				CSS_NODE_DELETED, NULL, n, NULL, old_node_data);
	}

	return CSS_OK;
}

css_error get_libcss_node_data(void *pw, void *node, void **libcss_node_data)
{
	dom_node *n = node;
	dom_exception err;

	/* Get this node's node data */
	err = dom_node_get_user_data(n,
			corestring_dom___ns_key_libcss_node_data,
			libcss_node_data);
	if (err != DOM_NO_ERR) {
		return CSS_NOMEM;
	}

	return CSS_OK;
}
