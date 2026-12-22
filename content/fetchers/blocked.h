/*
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
 * Not asking other sites for advertising and tracking.
 *
 * What a page wants from a host in a list fails at once, as if the host were
 * not there. What the user opens is never blocked, nor what a site has on its
 * own hosts, unless the list has the path of it.
 */

#ifndef NETSURF_CONTENT_FETCHERS_BLOCKED_H
#define NETSURF_CONTENT_FETCHERS_BLOCKED_H

#include <stdbool.h>

#include "utils/errors.h"

struct nsurl;

/** The scheme whose fetcher only fails */
#define BLOCKED_SCHEME "x-blocked"

/** Register the fetcher for what is blocked. */
nserror fetch_blocked_register(void);

/**
 * Begin to block
 *
 * \param hosts_path  The list, see scripts/make-blocklist.py of nsfbrowser
 * \param sites_path  Where the sites are kept on which nothing is blocked
 */
nserror blocked_init(const char *hosts_path, const char *sites_path);

/**
 * Whether a page does not get something
 *
 * \param url         What it is
 * \param page        The page that wants it, or NULL
 * \param verifiable  Whether the user has asked for it
 */
bool blocked_is_blocked(const struct nsurl *url, const struct nsurl *page,
		bool verifiable);

/** Whether anything can be blocked on pages of the site of a URL */
bool blocked_is_on(const struct nsurl *page);

/** Block on pages of the site of a URL, or do not any more */
nserror blocked_set_on(const struct nsurl *page, bool on);

#endif
