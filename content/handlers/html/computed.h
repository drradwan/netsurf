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
 * Computed values of an element for script, see getComputedStyle (CSSOM 9)
 */

#ifndef NETSURF_HTML_COMPUTED_H
#define NETSURF_HTML_COMPUTED_H

#include <stdbool.h>
#include <stdint.h>
#include <dom/dom.h>
#include <libcss/libcss.h>

struct html_content;

/**
 * The text of a value that script reads
 *
 * Sizes and distances are those of the layout if the element is shown, which
 * is brought up to date only for them.
 *
 * \param pseudo    CSS_PSEUDO_ELEMENT_NONE, or one of the element's
 * \param property  A property or shorthand of libcss
 * \return the text for the caller to free, or NULL if there is none, as for an
 *         element that is not in the document
 */
char *html_computed_value(struct html_content *c, dom_node *element,
		css_pseudo_element pseudo, uint32_t property);

/** The same for a custom property, whose name begins with "--" */
char *html_computed_custom(struct html_content *c, dom_node *element,
		const char *name);

#endif
