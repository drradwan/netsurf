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
 * blob: URLs, by which a page refers to data that its script has (File API 8)
 */

#ifndef NETSURF_CONTENT_FETCHERS_FETCH_BLOB_H
#define NETSURF_CONTENT_FETCHERS_FETCH_BLOB_H

#include <stddef.h>

#include "utils/errors.h"

/** Register the blob scheme handler */
nserror fetch_blob_register(void);

/**
 * Have data be found by a URL
 *
 * \param url   "blob:", an origin, "/" and what no other has
 * \param type  its media type, or ""
 * \param data  copied, as the script may let go of it
 */
nserror fetch_blob_add(const char *url, const char *type, const void *data,
		size_t len);

/** Have a URL find nothing any more; what is being fetched goes on */
void fetch_blob_remove(const char *url);

#endif
