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
 * Computed values of an element for script, see computed.h
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/content.h"
#include "content/content_protected.h"
#include "css/utils.h"

#include "html/private.h"
#include "html/box.h"
#include "html/box_construct.h"
#include "html/computed.h"
#include "html/geometry.h"
#include "html/transform.h"
#include "html/rebuild.h"

static char *pixels(int n)
{
	char text[16];

	snprintf(text, sizeof(text), "%dpx", n);
	return strdup(text);
}

/** Whether a value is a length, which layout does not change */
static bool is_length(const char *value)
{
	size_t len = value != NULL ? strlen(value) : 0;

	return len > 2 && strcmp(value + len - 2, "px") == 0 &&
			strchr(value, '(') == NULL;
}

/**
 * How far a positioned box is from the edges of what it is positioned in
 *
 * \param value  The computed value
 * \return the used value, or NULL if it is the computed one
 */
static char *used_inset(html_content *c, dom_node *element,
		const css_computed_style *style, uint32_t property,
		const char *value)
{
	struct html_metrics m, in;
	struct box *box;
	dom_node *parent;
	int width, height;

	if (is_length(value))
		return NULL;
	switch (css_computed_position(style)) {
	case CSS_POSITION_RELATIVE:
		/* "auto" is as much as the other side is, the other way */
		return value != NULL && strcmp(value, "auto") == 0 ?
				pixels(0) : NULL;
	case CSS_POSITION_ABSOLUTE:
	case CSS_POSITION_FIXED:
		break;
	default:
		return NULL;
	}

	html_element_metrics(c, element, &m);
	parent = html_offset_parent(c, element);
	if (parent != NULL) {
		html_element_metrics(c, parent, &in);
		dom_node_unref(parent);
		width = in.client_width;
		height = in.client_height;
	} else {
		html_window_size(c, &width, &height);
	}
	box = box_for_node(element);
	if (box == NULL)
		return NULL;
	switch (property) {
	case CSS_PROP_TOP:
		return pixels(m.offset_top - box->margin[TOP]);
	case CSS_PROP_LEFT:
		return pixels(m.offset_left - box->margin[LEFT]);
	case CSS_PROP_RIGHT:
		return pixels(width - m.offset_left - m.offset_width -
				box->margin[RIGHT]);
	default:
		return pixels(height - m.offset_top - m.offset_height -
				box->margin[BOTTOM]);
	}
}

/** The used value of what layout decides, or NULL if it has no say */
static char *used_value(html_content *c, dom_node *element,
		const css_computed_style *style, uint32_t property,
		const char *value)
{
	static const uint8_t sides[][4] = {
		{ CSS_PROP_MARGIN_TOP, CSS_PROP_MARGIN_RIGHT,
			CSS_PROP_MARGIN_BOTTOM, CSS_PROP_MARGIN_LEFT },
		{ CSS_PROP_PADDING_TOP, CSS_PROP_PADDING_RIGHT,
			CSS_PROP_PADDING_BOTTOM, CSS_PROP_PADDING_LEFT }
	};
	int left, top, width, height;
	struct box *box;
	size_t i, k;

	switch (property) {
	case CSS_PROP_WIDTH:
	case CSS_PROP_HEIGHT:
		if (html_update_layout(c) == false)
			return NULL;
		box = box_for_node(element);
		if (box == NULL || (box->type == BOX_INLINE && box->object ==
				NULL && box->gadget == NULL &&
				(box->flags & (IS_REPLACED | REPLACE_DIM)) ==
				0))
			return NULL;
		html_element_content_size(c, element, &left, &top, &width,
				&height);
		if (css_computed_box_sizing(style) ==
				CSS_BOX_SIZING_BORDER_BOX) {
			width += box->padding[LEFT] + box->padding[RIGHT] +
					box->border[LEFT].width +
					box->border[RIGHT].width;
			height += box->padding[TOP] + box->padding[BOTTOM] +
					box->border[TOP].width +
					box->border[BOTTOM].width;
		}
		return pixels(property == CSS_PROP_WIDTH ? width : height);
	case CSS_PROP_TRANSFORM:
	case CSS_PROP_TRANSFORM_ORIGIN:
		if (value != NULL && strcmp(value, "none") == 0)
			return NULL;
		if (html_update_layout(c) == false)
			return NULL;
		box = box_for_node(element);
		return property == CSS_PROP_TRANSFORM ? box_transform_text(
				&c->unit_len_ctx, style, box) :
				box_transform_origin_text(&c->unit_len_ctx,
				style, box);
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
		return used_inset(c, element, style, property, value);
	default:
		break;
	}

	for (i = 0; i < 2; i++) {
		for (k = 0; k < 4; k++) {
			if (sides[i][k] != property)
				continue;
			if (is_length(value) || html_update_layout(c) == false)
				return NULL;
			box = box_for_node(element);
			if (box == NULL)
				return NULL;
			return pixels(i == 0 ? box->margin[k] :
					box->padding[k]);
		}
	}
	return NULL;
}

static char *computed_longhand(html_content *c, dom_node *element,
		css_pseudo_element pseudo, uint32_t property,
		const css_select_results *styles)
{
	const css_computed_style *style = styles->styles[pseudo];
	char *value, *used;

	if (property == CSS_PROP_CONTENT && pseudo != CSS_PSEUDO_ELEMENT_NONE &&
			style == NULL)
		return strdup("none");
	/* A pseudo-element without rules has what it would inherit */
	if (style == NULL)
		style = styles->styles[CSS_PSEUDO_ELEMENT_NONE];

	value = css_computed_value_text(style, property, &c->unit_len_ctx);
	if (pseudo != CSS_PSEUDO_ELEMENT_NONE)
		return value;
	used = used_value(c, element, style, property, value);
	if (used != NULL) {
		free(value);
		return used;
	}
	return value;
}

/* exported interface documented in html/computed.h */
char *html_computed_custom(html_content *c, dom_node *element,
		const char *name)
{
	css_select_results *styles;
	char *text;

	html_update_frame_size(c);
	styles = html_current_style(c, element);
	if (styles == NULL)
		return NULL;
	text = css_custom_property_text(styles->custom, name, strlen(name));
	css_select_results_destroy(styles);
	return text;
}

/* exported interface documented in html/computed.h */
char *html_computed_value(html_content *c, dom_node *element,
		css_pseudo_element pseudo, uint32_t property)
{
	css_select_results *styles;
	const uint8_t *longhands = NULL;
	char *values[16] = { NULL }, *text;
	uint32_t i, n;

	html_update_frame_size(c);
	styles = html_current_style(c, element);
	if (styles == NULL)
		return NULL;
	n = css_property_longhands(property, &longhands);
	for (i = 0; i < n; i++)
		values[i] = computed_longhand(c, element, pseudo, longhands[i],
				styles);
	css_select_results_destroy(styles);
	if (n == 0)
		return NULL;

	text = css_shorthand_text(property, (const char * const *) values);
	for (i = 0; i < n; i++)
		free(values[i]);
	return text;
}
