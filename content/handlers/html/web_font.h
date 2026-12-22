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
 * The web fonts of a document (CSS @font-face)
 *
 * A stylesheet only declares its faces. The file of one is fetched once text
 * takes a character from it; pages declare a hundred and use two.
 */

#ifndef NETSURF_HTML_WEB_FONT_H
#define NETSURF_HTML_WEB_FONT_H

#include <libcss/libcss.h>

struct html_content;
struct nsurl;

/**
 * Declare the faces of a stylesheet that the document has now
 *
 * \param sheet_url  what its addresses are relative to
 */
void html_web_fonts_declare(struct html_content *html, struct nsurl *sheet_url,
		const css_stylesheet *sheet);

/** Stop what is fetched: text keeps what it has */
void html_web_fonts_stop(struct html_content *html);

/** Forget them all, and stop what is fetched */
void html_web_fonts_free(struct html_content *html);

#endif
