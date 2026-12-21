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
 * Requests that script makes, by the rules of the Fetch standard
 *
 * Script gives what it wants and gets what it may see: who may read what, what
 * is sent along and when another site is asked first (CORS) is decided here.
 */

#ifndef NETSURF_CONTENT_REQUEST_H
#define NETSURF_CONTENT_REQUEST_H

#include <stdbool.h>
#include <stddef.h>

#include "utils/errors.h"

struct nsurl;

struct request_header {
	char *name;
	char *value;
};

struct request_headers {
	struct request_header *list;
	unsigned int count;
};

enum request_mode { REQUEST_CORS, REQUEST_SAME_ORIGIN, REQUEST_NO_CORS };
enum request_credentials {
	REQUEST_CREDENTIALS_SAME_ORIGIN, REQUEST_CREDENTIALS_OMIT,
	REQUEST_CREDENTIALS_INCLUDE
};
enum request_redirect {
	REQUEST_REDIRECT_FOLLOW, REQUEST_REDIRECT_ERROR,
	REQUEST_REDIRECT_MANUAL
};

struct request_params {
	const char *method;	/**< See request_method() */
	struct nsurl *url;
	struct nsurl *client;	/**< Of the document whose script asks */
	enum request_mode mode;
	enum request_credentials credentials;
	enum request_redirect redirect;
	bool ask_first;		/**< Always ask another site first, as for an
				 * upload whose progress is listened to */
	struct request_headers headers;	/**< What script added */
	const void *body;	/**< NULL for none */
	size_t body_len;
};

enum request_type {
	REQUEST_TYPE_BASIC, REQUEST_TYPE_CORS, REQUEST_TYPE_OPAQUE,
	REQUEST_TYPE_OPAQUE_REDIRECT
};

/** What script may know of a response */
struct request_response {
	int status;		/**< 0 if it may not */
	const char *status_text;
	struct nsurl *url;	/**< Where redirects led; NULL if hidden */
	bool redirected;
	enum request_type type;
	struct request_headers headers;
};

/** What happens, in this order; never from within request_start() */
struct request_callbacks {
	void (*response)(const struct request_response *response, void *pw);
	void (*data)(const void *data, size_t len, void *pw);
	void (*done)(void *pw);
	/** Instead of done, at any time */
	void (*error)(const char *why, void *pw);
};

struct request;

/**
 * Make a request
 *
 * \param params     copied
 * \param callbacks  kept; one may call request_free()
 * \param request    updated with the request, until request_free()
 */
nserror request_start(const struct request_params *params,
		const struct request_callbacks *callbacks, void *pw,
		struct request **request);

/** Stop a request if it is under way, and free it. No callback follows. */
void request_free(struct request *request);

/**
 * The method as it is sent, "get" being "GET"
 *
 * \param known   updated with whether it is a token at all
 * \return NULL if script may not use it
 */
const char *request_method(const char *method, bool *known);

/** Whether text can be a header's name, and its value */
bool request_is_header_name(const char *name);
bool request_is_header_value(const char *value);

/** Whether script may not set a header, which is ours to set */
bool request_is_forbidden_header(const char *name, const char *value);

/** Whether a header does not need another site's leave (Fetch 2.2.2) */
bool request_is_simple_header(const char *name, const char *value);

/** Add a header, copied */
bool request_headers_add(struct request_headers *headers, const char *name,
		size_t name_len, const char *value, size_t value_len);
void request_headers_free(struct request_headers *headers);

/** Scheme, host and port of a URL as text to free; "null" for a file */
char *request_origin(struct nsurl *url);

/**
 * Whether a page at client may have what is at url: the same scheme, host
 * and port (HTML, 7.1.1 origins), or for a file one beside or below it;
 * data:, about: and others have an origin of their own
 */
bool request_same_origin(struct nsurl *client, struct nsurl *url);

#endif
