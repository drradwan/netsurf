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

#ifndef NETSURF_CSS_SELECT_H_
#define NETSURF_CSS_SELECT_H_

#include <stdint.h>

#include <dom/dom.h>

#include <libcss/libcss.h>

struct content;
struct nsurl;

/**
 * Selection context
 */
typedef struct nscss_select_ctx
{
	css_select_ctx *ctx;
	bool quirks;
	struct nsurl *base_url;
	lwc_string *universal;
	const css_computed_style *root_style;
	const css_computed_style *parent_style;
	css_custom_properties *parent_custom;	/**< Not owned */
	dom_node *focus;	/**< The focused element, or NULL */
	const dom_node *scope;	/**< What :scope is in a query */
} nscss_select_ctx;

css_stylesheet *nscss_create_inline_style(const uint8_t *data, size_t len,
		const char *charset, const char *url, bool allow_quirks);

/** Read a stylesheet that imports none, or NULL */
css_stylesheet *nscss_create_sheet(const char *text, size_t len,
		const char *url, bool allow_quirks);

css_select_results *nscss_get_style(nscss_select_ctx *ctx, dom_node *n,
		const css_media *media,
		const css_unit_ctx *unit_len_ctx,
		const css_stylesheet *inline_style);

/**
 * Compose what was selected for an element last with other inherited styles
 *
 * \return the styles, or NULL if nothing is kept or on failure
 */
css_select_results *nscss_compose_again(nscss_select_ctx *ctx, dom_node *n,
		const css_unit_ctx *unit_len_ctx);

/** Whether the sheets of a selection context have rules for an element */
bool nscss_styles_node(nscss_select_ctx *ctx, dom_node *n,
		const css_media *media, const css_unit_ctx *unit_len_ctx);

/** Whether an element :has() one of some selectors now */
bool nscss_node_has(nscss_select_ctx *ctx, dom_node *n,
		const css_selector_list *list);

/** Drop what libcss keeps on an element, which no longer holds */
void nscss_forget_node(dom_node *n);

css_computed_style *nscss_get_blank_style(nscss_select_ctx *ctx,
		const css_unit_ctx *unit_len_ctx,
		const css_computed_style *parent);

/** A parsed selector list, for matching elements outside style selection */
typedef struct nscss_query nscss_query;

/**
 * Parse a selector list into a query
 *
 * \param selectors  the selector list
 * \param len        its length in bytes
 * \param query_out  updated with the query on success
 * \return CSS_OK, CSS_INVALID if the list does not parse, or an
 *         appropriate error.
 */
css_error nscss_query_create(const char *selectors, size_t len,
		nscss_query **query_out);

/**
 * Tell whether an element matches a query
 *
 * \param query  the query
 * \param node   the element
 * \param scope  the node :scope is, a document for its root element
 * \param match  updated with the answer on success
 * \return CSS_OK or an appropriate error.
 */
css_error nscss_query_match(nscss_query *query, dom_node *node,
		const dom_node *scope, bool *match);

void nscss_query_destroy(nscss_query *query);


css_error named_ancestor_node(void *pw, void *node,
		const css_qname *qname, void **ancestor);

css_error node_is_visited(void *pw, void *node, bool *match);

#endif
