/*
 * Copyright 2007 Daniel Silverstone <dsilvers@digital-scurf.org>
 * Copyright 2007 Rob Kendrick <rjek@netsurf-browser.org>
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/config.h"
#include "utils/utsname.h"
#include "desktop/version.h"
#include "utils/log.h"
#include "utils/useragent.h"

static const char *core_user_agent_string = NULL;

#ifndef NETSURF_UA_FORMAT_STRING
#define NETSURF_UA_FORMAT_STRING "Mozilla/5.0 (%s) NetSurf/%d.%d"
#endif

/**
 * Prepare core_user_agent_string with a string suitable for use as a
 * user agent in HTTP requests.
 */
static void
user_agent_build_string(void)
{
        struct utsname un;
        const char *sysname = "Unknown";
        char *ua_string;
        int len;

        if (uname(&un) >= 0) {
                sysname = un.sysname;
                if (strcmp(sysname, "Linux") == 0) {
			/* Force desktop, not mobile */
                        sysname = "X11; Linux";
                }
        }

        len = snprintf(NULL, 0, NETSURF_UA_FORMAT_STRING,
                       sysname,
                       netsurf_version_major,
                       netsurf_version_minor);
        ua_string = malloc(len + 1);
        if (!ua_string) {
                /** \todo this needs handling better */
                return;
        }
        snprintf(ua_string, len + 1,
                 NETSURF_UA_FORMAT_STRING,
                 sysname,
                 netsurf_version_major,
                 netsurf_version_minor);

        core_user_agent_string = ua_string;

        NSLOG(netsurf, INFO, "Built user agent \"%s\"",
              core_user_agent_string);
}

static bool mobile = false;

/* Public API documented in useragent.h */
void
user_agent_set_mobile(bool on)
{
	mobile = on;
}

/* This is a function so that later we can override it trivially */
const char *
user_agent_string(void)
{
	/* What sites look for is "Mobile"; the rest is as the one for a desktop
	 * in scripts/build-nsfbrowser.sh, on the system that has it */
	if (mobile)
		return "Mozilla/5.0 (Android 13; Mobile; rv:115.0) "
				"Gecko/115.0 Firefox/115.0";
        if (core_user_agent_string == NULL)
                user_agent_build_string();
	return core_user_agent_string;
}

static bool test_run = false;

/* Public API documented in useragent.h */
void
user_agent_test_run(bool on)
{
	test_run = on;
}

/** Whether a host is a domain or below it */
static bool
host_is_in(lwc_string *host, const char *domain)
{
	size_t len = lwc_string_length(host), end = strlen(domain);
	const char *name = lwc_string_data(host);

	return len >= end &&
			strncasecmp(name + len - end, domain, end) == 0 &&
			(len == end || name[len - end - 1] == '.');
}

/* Public API documented in useragent.h */
const char *
user_agent_for(lwc_string *host)
{
	/* the pictures of the first are at the second */
	if (test_run && (host_is_in(host, "wikipedia.org") ||
			host_is_in(host, "wikimedia.org")))
		return "nsfbrowser-test/1.0";
	return user_agent_string();
}

/* Public API documented in useragent.h */
void
free_user_agent_string(void)
{
	if (core_user_agent_string != NULL) {
		/* Nasty cast because we need to de-const it to free it */
		free((void *)core_user_agent_string);
		core_user_agent_string = NULL;
	}
}
