/*
 * Copyright 2026 Senfoni Authors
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
 * What the browser is busy with, for a profiler to read.
 *
 * STAGE(LAYOUT) at the top of a function says so until the function returns;
 * what it calls may say something else for itself. It costs two stores.
 */

#ifndef NETSURF_UTILS_STAGE_H_
#define NETSURF_UTILS_STAGE_H_

enum stage {
	STAGE_OTHER,
	STAGE_NETWORK,	/**< transfers, TLS, the cache of sources */
	STAGE_HTML,	/**< parsing HTML into the document */
	STAGE_CSS,	/**< parsing stylesheets */
	STAGE_SCRIPT,	/**< script, and what it calls in the document */
	STAGE_STYLE,	/**< selecting and composing the styles of elements */
	STAGE_BOXES,	/**< making the boxes */
	STAGE_LAYOUT,	/**< laying them out */
	STAGE_IMAGES,	/**< decoding images */
	STAGE_PAINT,	/**< painting into the frame buffer */
	STAGE_SHOW,	/**< the frontend: bringing that to the screen */
	STAGE_LOG,	/**< writing the log */
	STAGE_COUNT
};

/** The stage now */
extern volatile unsigned char stage_now;

/** How many pages have been painted for the first time */
extern unsigned int stage_pages_painted;

static inline unsigned char stage_enter(enum stage stage)
{
	unsigned char before = stage_now;

	stage_now = stage;
	return before;
}

static inline void stage_leave(const unsigned char *before)
{
	stage_now = *before;
}

#if defined(__GNUC__)
#define STAGE_OF(stage) \
	const unsigned char stage_before \
		__attribute__((cleanup(stage_leave), unused)) = \
		stage_enter(stage)
#else
#define STAGE_OF(stage) enum { stage_unknown }
#endif
#define STAGE(s) STAGE_OF(STAGE_##s)

#endif
