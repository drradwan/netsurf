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
 * (fetch.spec.whatwg.org; numbers of sections are of its 2025 text)
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/log.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "netsurf/misc.h"
#include "content/fetch.h"
#include "content/request.h"
#include "desktop/gui_internal.h"

/** How many redirects are followed. Wire limit; Fetch 4.4, step 5 */
#define MAX_REDIRECTS 20

/** How much of a response is taken. Safety limit, against a site that never
 * stops sending; if larger, the TV, which has 629 MB, may kill the browser; if
 * smaller, a large file that a page wants fails. */
#define MAX_RESPONSE (64u << 20)

struct request {
	const struct request_callbacks *callbacks;
	void *pw;

	/* What is asked for, as redirects change it */
	char *method;
	nsurl *url;
	nsurl *client;
	enum request_mode mode;
	enum request_credentials credentials;
	enum request_redirect redirect;
	bool ask_first;
	struct request_headers headers;
	char *body;
	size_t body_len;

	char *origin;		/**< Of the client, "null" once tainted */
	enum request_type type;
	unsigned int redirects;
	bool asking;		/**< The other site is asked for leave */
	bool asked;		/**< It was, for this URL */

	struct fetch *fetch;	/**< Under way, or NULL */
	int status;
	char *status_text;
	struct request_headers received;
	size_t taken;
	bool responded;		/**< Script was told of the response */
	const char *failure;	/**< Why it failed, until it is told */

	unsigned int busy;	/**< Functions that use it after a callback */
	bool gone;		/**< To be freed once none does */
};

/* ── Headers ───────────────────────────────────────────────────────────── */

/* exported interface documented in content/request.h */
bool request_headers_add(struct request_headers *headers, const char *name,
		size_t name_len, const char *value, size_t value_len)
{
	struct request_header *list = realloc(headers->list,
			(headers->count + 1) * sizeof(*list));

	if (list == NULL)
		return false;
	headers->list = list;
	list += headers->count;
	list->name = strndup(name, name_len);
	list->value = strndup(value, value_len);
	if (list->name == NULL || list->value == NULL) {
		free(list->name);
		free(list->value);
		return false;
	}
	headers->count++;
	return true;
}

/* exported interface documented in content/request.h */
void request_headers_free(struct request_headers *headers)
{
	while (headers->count > 0) {
		headers->count--;
		free(headers->list[headers->count].name);
		free(headers->list[headers->count].value);
	}
	free(headers->list);
	headers->list = NULL;
}

/** All values of a header, joined as Fetch 2.2.2 "get" does; to be freed */
static char *get_header(const struct request_headers *headers,
		const char *name)
{
	char *joined = NULL;
	unsigned int i;

	for (i = 0; i < headers->count; i++) {
		const char *value = headers->list[i].value;
		size_t had = joined != NULL ? strlen(joined) : 0;
		char *more;

		if (strcasecmp(headers->list[i].name, name) != 0)
			continue;
		more = realloc(joined, had + strlen(value) + 3);
		if (more == NULL)
			break;
		joined = more;
		sprintf(joined + had, "%s%s", had > 0 ? ", " : "", value);
	}
	return joined;
}

static void remove_header(struct request_headers *headers, const char *name)
{
	unsigned int i, kept = 0;

	for (i = 0; i < headers->count; i++) {
		if (strcasecmp(headers->list[i].name, name) == 0) {
			free(headers->list[i].name);
			free(headers->list[i].value);
		} else {
			headers->list[kept++] = headers->list[i];
		}
	}
	headers->count = kept;
}

static bool is_one_of(const char *text, const char * const *list, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (strcasecmp(text, list[i]) == 0)
			return true;
	}
	return false;
}
#define IS_ONE_OF(text, list) \
	is_one_of(text, list, sizeof(list) / sizeof((list)[0]))

/** Whether a list like "a, b" has an item, in any case */
static bool has_item(const char *list, const char *item)
{
	size_t len = strlen(item);

	while (list != NULL && *list != '\0') {
		size_t n;

		list += strspn(list, ", \t");
		n = strcspn(list, ", \t");
		if (n == len && strncasecmp(list, item, n) == 0)
			return true;
		list += n;
	}
	return false;
}

static bool is_token(const char *text)
{
	if (*text == '\0')
		return false;
	for (; *text != '\0'; text++) {
		if ((*text < '0' || *text > '9') && ((*text | 0x20) < 'a' ||
				(*text | 0x20) > 'z') &&
				strchr("!#$%&'*+-.^_`|~", *text) == NULL)
			return false;
	}
	return true;
}

/* exported interface documented in content/request.h */
bool request_is_header_name(const char *name)
{
	return is_token(name);
}

/* exported interface documented in content/request.h */
bool request_is_header_value(const char *value)
{
	return strpbrk(value, "\r\n") == NULL;
}

/* exported interface documented in content/request.h */
const char *request_method(const char *method, bool *known)
{
	static const char * const usual[] = {
		"DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT"
	};
	static const char * const forbidden[] = { "CONNECT", "TRACE", "TRACK" };
	size_t i;

	*known = is_token(method);
	if (*known == false || IS_ONE_OF(method, forbidden))
		return NULL;
	for (i = 0; i < sizeof(usual) / sizeof(usual[0]); i++) {
		if (strcasecmp(method, usual[i]) == 0)
			return usual[i];
	}
	return method;
}

/* exported interface documented in content/request.h */
bool request_is_forbidden_header(const char *name, const char *value)
{
	static const char * const forbidden[] = {
		"Accept-Charset", "Accept-Encoding",
		"Access-Control-Request-Headers",
		"Access-Control-Request-Method",
		"Access-Control-Request-Private-Network", "Connection",
		"Content-Length", "Cookie", "Cookie2", "Date", "DNT", "Expect",
		"Host", "Keep-Alive", "Origin", "Referer", "Set-Cookie", "TE",
		"Trailer", "Transfer-Encoding", "Upgrade", "Via"
	};
	static const char * const overrides[] = {
		"X-HTTP-Method", "X-HTTP-Method-Override", "X-Method-Override"
	};

	return IS_ONE_OF(name, forbidden) ||
			strncasecmp(name, "Proxy-", 6) == 0 ||
			strncasecmp(name, "Sec-", 4) == 0 ||
			(IS_ONE_OF(name, overrides) && (has_item(value,
			"CONNECT") || has_item(value, "TRACE") ||
			has_item(value, "TRACK")));
}

/* exported interface documented in content/request.h */
bool request_is_simple_header(const char *name, const char *value)
{
	static const char * const simple[] = {
		"Accept", "Accept-Language", "Content-Language", "Content-Type"
	};
	static const char * const types[] = {
		"application/x-www-form-urlencoded", "multipart/form-data",
		"text/plain"
	};
	const char *c;
	size_t i, len;

	if (strlen(value) > 128 || !IS_ONE_OF(name, simple))
		return false;
	for (c = value; *c != '\0'; c++) {
		if (strcasestr(name, "-Language") != NULL) {
			if ((*c < '0' || *c > '9') && ((*c | 0x20) < 'a' ||
					(*c | 0x20) > 'z') &&
					strchr(" *,-.;=", *c) == NULL)
				return false;
		} else if (((unsigned char) *c < 0x20 && *c != '\t') ||
				strchr("\"():<>?@[\\]{}\x7f", *c) != NULL) {
			return false;
		}
	}
	if (strcasecmp(name, "Content-Type") != 0)
		return true;
	len = strcspn(value, "; \t");
	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		if (strlen(types[i]) == len && strncasecmp(value, types[i],
				len) == 0)
			return true;
	}
	return false;
}

/* ── Origins ───────────────────────────────────────────────────────────── */

static bool is_http(struct nsurl *url)
{
	enum nsurl_scheme_type scheme = nsurl_get_scheme_type(url);

	return scheme == NSURL_SCHEME_HTTP || scheme == NSURL_SCHEME_HTTPS;
}

/* exported interface documented in content/request.h */
char *request_origin(struct nsurl *url)
{
	char *text = NULL;
	size_t len;

	if (is_http(url) && nsurl_get(url, NSURL_SCHEME | NSURL_HOST |
			NSURL_PORT, &text, &len) == NSERROR_OK) {
		/* a separator may come with the scheme and host alone */
		while (len > 0 && text[len - 1] == '/')
			text[--len] = '\0';
		return text;
	}
	return strdup("null");
}

static bool is_same_origin(struct nsurl *a, struct nsurl *b)
{
	return is_http(a) && nsurl_compare(a, b, NSURL_SCHEME | NSURL_HOST |
			NSURL_PORT);
}

/**
 * Whether a page that is a file may read another
 *
 * Only what is beside it or below: a page someone saved must not read the rest
 * of the disk. Encoded dots and slashes would lead out of there.
 */
static bool may_read_file(struct nsurl *client, struct nsurl *url)
{
	const char *from = nsurl_access(client), *to = nsurl_access(url);
	const char *end = strrchr(from, '/');

	return end != NULL && strncmp(from, to, end - from + 1) == 0 &&
			strcasestr(to, "%2e") == NULL &&
			strcasestr(to, "%2f") == NULL &&
			strstr(to, "/../") == NULL;
}

/* exported interface documented in content/request.h */
bool request_same_origin(struct nsurl *client, struct nsurl *url)
{
	if (client == NULL || url == NULL)
		return false;
	if (is_same_origin(client, url))
		return true;
	return nsurl_get_scheme_type(client) == NSURL_SCHEME_FILE &&
			nsurl_get_scheme_type(url) == NSURL_SCHEME_FILE &&
			may_read_file(client, url);
}

/** Ports of services that a page must not talk to (Fetch 2.9) */
static bool is_bad_port(struct nsurl *url)
{
	static const unsigned short bad[] = {
		1, 7, 9, 11, 13, 15, 17, 19, 20, 21, 22, 23, 25, 37, 42, 43,
		53, 69, 77, 79, 87, 95, 101, 102, 103, 104, 109, 110, 111, 113,
		115, 117, 119, 123, 135, 137, 139, 143, 161, 179, 389, 427,
		465, 512, 513, 514, 515, 526, 530, 531, 532, 540, 548, 554,
		556, 563, 587, 601, 636, 989, 990, 993, 995, 1719, 1720, 1723,
		2049, 3659, 4045, 4190, 5060, 5061, 6000, 6566, 6665, 6666,
		6667, 6668, 6669, 6679, 6697, 10080
	};
	lwc_string *port = nsurl_get_component(url, NSURL_PORT);
	bool found = false;
	size_t i;
	int n;

	if (port == NULL)
		return false;
	n = atoi(lwc_string_data(port));
	lwc_string_unref(port);
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		found |= bad[i] == n;
	return found;
}

/* ── The course of a request ───────────────────────────────────────────── */

static void send_request(struct request *r);

static void destroy(struct request *r)
{
	free(r->method);
	nsurl_unref(r->url);
	nsurl_unref(r->client);
	request_headers_free(&r->headers);
	free(r->body);
	free(r->origin);
	free(r->status_text);
	request_headers_free(&r->received);
	free(r);
}

/** Done with using it; what a callback freed goes now */
static void leave(struct request *r)
{
	if (--r->busy == 0 && r->gone)
		destroy(r);
}

static void tell_failure(void *pw)
{
	struct request *r = pw;

	NSLOG(netsurf, INFO, "request for %s failed: %s", nsurl_access(r->url),
			r->failure);
	r->callbacks->error(r->failure, r->pw);
}

/** Have it fail, from the main loop: the fetcher may be calling */
static void fail(struct request *r, const char *why)
{
	if (r->fetch != NULL) {
		fetch_abort(r->fetch);
		r->fetch = NULL;
	}
	if (r->failure == NULL) {
		r->failure = why;
		guit->misc->schedule(0, tell_failure, r);
	}
}

/** Whether cookies and passwords go with it (Fetch 4.5) */
static bool with_credentials(const struct request *r)
{
	return r->asking == false && (r->credentials ==
			REQUEST_CREDENTIALS_INCLUDE || (r->credentials ==
			REQUEST_CREDENTIALS_SAME_ORIGIN && r->type ==
			REQUEST_TYPE_BASIC));
}

/** CORS check (Fetch 4.10) */
static bool is_allowed(const struct request *r)
{
	char *origin = get_header(&r->received, "Access-Control-Allow-Origin");
	char *credentials = get_header(&r->received,
			"Access-Control-Allow-Credentials");
	bool include = r->credentials == REQUEST_CREDENTIALS_INCLUDE;
	bool allowed = origin != NULL && ((strcmp(origin, "*") == 0 &&
			include == false) || (strcmp(origin, r->origin) == 0 &&
			(include == false || (credentials != NULL &&
			strcmp(credentials, "true") == 0))));

	free(origin);
	free(credentials);
	return allowed;
}

static int compare_names(const void *a, const void *b)
{
	return strcasecmp(*(char * const *) a, *(char * const *) b);
}

/** The names of headers that need leave, "a,b", to be freed; or NULL */
static char *unsafe_names(const struct request *r)
{
	const char **names = malloc((r->headers.count + 1) * sizeof(*names));
	size_t total = 0, len = 1;
	unsigned int i, n = 0;
	char *text;

	if (names == NULL)
		return NULL;
	for (i = 0; i < r->headers.count; i++) {
		const struct request_header *h = &r->headers.list[i];

		if (request_is_simple_header(h->name, h->value))
			total += strlen(h->value);
		else
			names[n++] = h->name;
	}
	/* Many simple ones are not simple together */
	for (i = 0; total > 1024 && i < r->headers.count; i++) {
		const struct request_header *h = &r->headers.list[i];

		if (request_is_simple_header(h->name, h->value))
			names[n++] = h->name;
	}
	qsort(names, n, sizeof(*names), compare_names);
	for (i = 0; i < n; i++)
		len += strlen(names[i]) + 1;
	text = n > 0 ? calloc(1, len) : NULL;
	for (i = 0; text != NULL && i < n; i++) {
		char *c;

		if (i > 0 && strcasecmp(names[i], names[i - 1]) == 0)
			continue;
		if (text[0] != '\0')
			strcat(text, ",");
		c = text + strlen(text);
		strcpy(c, names[i]);
		for (; *c != '\0'; c++) {
			if (*c >= 'A' && *c <= 'Z')
				*c |= 0x20;
		}
	}
	free(names);
	return text;
}

static bool is_simple_method(const char *method)
{
	return strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0 ||
			strcmp(method, "POST") == 0;
}

/** Whether another site gave leave for what is to be sent (Fetch 4.8) */
static bool has_leave(const struct request *r)
{
	char *methods, *headers, *names, *name, *rest = NULL;
	bool any = r->credentials != REQUEST_CREDENTIALS_INCLUDE, ok;

	if (r->status < 200 || r->status > 299 || is_allowed(r) == false)
		return false;
	methods = get_header(&r->received, "Access-Control-Allow-Methods");
	headers = get_header(&r->received, "Access-Control-Allow-Headers");
	names = unsafe_names(r);

	ok = is_simple_method(r->method) || has_item(methods, r->method) ||
			(any && has_item(methods, "*"));
	for (name = names != NULL ? strtok_r(names, ",", &rest) : NULL;
			name != NULL && ok; name = strtok_r(NULL, ",", &rest))
		ok = has_item(headers, name) || (any && has_item(headers, "*")
				&& strcmp(name, "authorization") != 0);
	free(methods);
	free(headers);
	free(names);
	return ok;
}

/** Leave out what script may not see (Fetch 2.2.6) */
static void filter_headers(struct request *r)
{
	static const char * const simple[] = {
		"Cache-Control", "Content-Language", "Content-Length",
		"Content-Type", "Expires", "Last-Modified", "Pragma"
	};
	char *exposed = get_header(&r->received,
			"Access-Control-Expose-Headers");
	bool all = r->credentials != REQUEST_CREDENTIALS_INCLUDE &&
			has_item(exposed, "*");
	unsigned int i, kept = 0;

	for (i = 0; i < r->received.count; i++) {
		struct request_header *h = &r->received.list[i];

		if (strncasecmp(h->name, "Set-Cookie", 10) == 0 ||
				(r->type == REQUEST_TYPE_CORS && all == false
				&& !IS_ONE_OF(h->name, simple) &&
				has_item(exposed, h->name) == false)) {
			free(h->name);
			free(h->value);
		} else {
			r->received.list[kept++] = *h;
		}
	}
	r->received.count = kept;
	free(exposed);
}

/** The response begins: have script know, or have it fail */
static void respond(struct request *r)
{
	struct request_response response = { 0 };

	if (r->responded)
		return;
	if (r->type == REQUEST_TYPE_CORS && is_allowed(r) == false) {
		fail(r, "the other site does not allow it (CORS)");
		return;
	}
	r->responded = true;
	response.type = r->type;
	if (r->type != REQUEST_TYPE_OPAQUE) {
		filter_headers(r);
		response.status = r->status;
		response.status_text = r->status_text;
		response.url = r->url;
		response.redirected = r->redirects > 0;
		response.headers = r->received;
	}
	r->callbacks->response(&response, r->pw);
}

static void tell_done(void *pw)
{
	struct request *r = pw;

	r->callbacks->done(r->pw);
}

static void forget_response(struct request *r)
{
	request_headers_free(&r->received);
	free(r->status_text);
	r->status_text = NULL;
	r->status = 0;
}

/** Follow a redirect (Fetch 4.5) */
static void follow(struct request *r, const char *location)
{
	nsurl *to;
	char *from, *origin;

	if (r->asking) {
		fail(r, "leave to send is not given by a redirect (CORS)");
		return;
	}
	if (r->type == REQUEST_TYPE_CORS && is_allowed(r) == false) {
		fail(r, "the other site does not allow it (CORS)");
		return;
	}
	if (r->redirect == REQUEST_REDIRECT_ERROR) {
		fail(r, "there is a redirect");
		return;
	}
	if (r->redirect == REQUEST_REDIRECT_MANUAL) {
		struct request_response response = {
			.type = REQUEST_TYPE_OPAQUE_REDIRECT, .url = r->url
		};

		r->responded = true;
		r->callbacks->response(&response, r->pw);
		if (r->gone == false)
			guit->misc->schedule(0, tell_done, r);
		return;
	}
	if (++r->redirects > MAX_REDIRECTS || nsurl_join(r->url, location,
			&to) != NSERROR_OK) {
		fail(r, "there is no end of redirects, or a wrong one");
		return;
	}
	if (is_http(to) == false) {
		nsurl_unref(to);
		fail(r, "a redirect leads out of the web");
		return;
	}
	if (r->type == REQUEST_TYPE_CORS && nsurl_has_component(to,
			NSURL_USERNAME)) {
		nsurl_unref(to);
		fail(r, "a redirect has a password");
		return;
	}

	/* From one other site to yet another, nobody's word holds for both */
	from = request_origin(r->url);
	origin = request_origin(to);
	if (from != NULL && origin != NULL && strcmp(from, origin) != 0) {
		remove_header(&r->headers, "Authorization");
		if (r->type != REQUEST_TYPE_BASIC) {
			free(r->origin);
			r->origin = strdup("null");
		}
	}
	free(from);
	free(origin);

	if (((r->status == 301 || r->status == 302) && strcmp(r->method,
			"POST") == 0) || (r->status == 303 &&
			strcmp(r->method, "GET") != 0 && strcmp(r->method,
			"HEAD") != 0)) {
		free(r->method);
		r->method = strdup("GET");
		free(r->body);
		r->body = NULL;
		r->body_len = 0;
		remove_header(&r->headers, "Content-Encoding");
		remove_header(&r->headers, "Content-Language");
		remove_header(&r->headers, "Content-Location");
		remove_header(&r->headers, "Content-Type");
	}
	nsurl_unref(r->url);
	r->url = to;
	r->asked = false;
	forget_response(r);
	send_request(r);
}

/** Whether FETCH_REDIRECT will come, see fetch_options */
static bool is_redirect(const struct request *r)
{
	char *location = get_header(&r->received, "Location");
	bool is = location != NULL && (r->status == 301 || r->status == 302 ||
			r->status == 303 || r->status == 307 || r->status ==
			308);

	free(location);
	return is;
}

static void receive_header(struct request *r, const char *line, size_t len)
{
	const char *colon;
	size_t name;

	while (len > 0 && strchr("\r\n \t", line[len - 1]) != NULL)
		len--;
	if (len > 5 && strncasecmp(line, "HTTP/", 5) == 0) {
		/* Of the response, or of another one after "100 Continue" */
		const char *end = line + len, *at = memchr(line, ' ', len);

		forget_response(r);
		r->status = at != NULL ? atoi(at + 1) : 0;
		at = at != NULL ? memchr(at + 1, ' ', end - at - 1) : NULL;
		r->status_text = at != NULL ? strndup(at + 1, end - at - 1) :
				NULL;
		return;
	}
	if (len == 0) {
		/* That was all of them; the body may take its time */
		if (r->asking == false && r->status >= 200 && is_redirect(r) ==
				false)
			respond(r);
		return;
	}
	colon = memchr(line, ':', len);
	if (colon == NULL)
		return;
	name = colon - line;
	for (colon++; colon < line + len && (*colon == ' ' || *colon == '\t');
			colon++)
		;
	request_headers_add(&r->received, line, name, colon, line + len -
			colon);
}

/** The other site answered whether it gives leave */
static void leave_given(struct request *r)
{
	if (has_leave(r) == false) {
		fail(r, "the other site does not give leave (CORS)");
		return;
	}
	r->asking = false;
	forget_response(r);
	send_request(r);
}

static void receive_data(struct request *r, const uint8_t *data, size_t len)
{
	if (r->asking)
		return;	/* what comes with leave does not matter */
	if (nsurl_get_scheme_type(r->url) == NSURL_SCHEME_FILE && r->status !=
			200) {
		fail(r, "there is no such file");
		return;
	}
	r->taken += len;
	if (r->taken > MAX_RESPONSE) {
		NSLOG(netsurf, WARNING, "more than %u bytes from %s",
				MAX_RESPONSE, nsurl_access(r->url));
		fail(r, "the response is too large");
		return;
	}
	respond(r);
	if (r->gone == false && r->failure == NULL && r->type !=
			REQUEST_TYPE_OPAQUE)
		r->callbacks->data(data, len, r->pw);
}

static void receive(const fetch_msg *msg, void *pw)
{
	struct request *r = pw;

	r->busy++;
	switch (msg->type) {
	case FETCH_PROGRESS:
	case FETCH_CERTS:
		break;

	case FETCH_HEADER:
		receive_header(r, (const char *) msg->data.header_or_data.buf,
				msg->data.header_or_data.len);
		break;

	case FETCH_DATA:
		r->status = fetch_http_code(r->fetch);
		receive_data(r, msg->data.header_or_data.buf,
				msg->data.header_or_data.len);
		break;

	case FETCH_REDIRECT:
		r->status = fetch_http_code(r->fetch);
		r->fetch = NULL;
		follow(r, msg->data.redirect);
		break;

	case FETCH_FINISHED:
		r->status = fetch_http_code(r->fetch);
		r->fetch = NULL;
		if (r->asking) {
			leave_given(r);
			break;
		}
		respond(r);
		if (r->gone == false && r->failure == NULL)
			r->callbacks->done(r->pw);
		break;

	case FETCH_TIMEDOUT:
		r->fetch = NULL;
		fail(r, "the other side does not answer");
		break;

	default:
		r->fetch = NULL;
		fail(r, "the network failed");
		break;
	}
	leave(r);
}

/** Whether a URL is on this machine, where nobody listens on the way */
static bool is_local(struct nsurl *url)
{
	lwc_string *host = nsurl_get_component(url, NSURL_HOST);
	bool local;

	if (host == NULL)
		return false;
	local = strcmp(lwc_string_data(host), "localhost") == 0 ||
			strncmp(lwc_string_data(host), "127.", 4) == 0 ||
			strcmp(lwc_string_data(host), "[::1]") == 0;
	lwc_string_unref(host);
	return local;
}

/**
 * What a request to its URL is for the page (Fetch 4.1, main fetch)
 *
 * \return why it may not be, or NULL
 */
static const char *classify(struct request *r)
{
	const char *url = nsurl_access(r->url);

	switch (nsurl_get_scheme_type(r->url)) {
	case NSURL_SCHEME_HTTP:
		if (nsurl_get_scheme_type(r->client) == NSURL_SCHEME_HTTPS &&
				is_local(r->url) == false)
			return "a secure page may not ask an insecure one";
		/* fall through */
	case NSURL_SCHEME_HTTPS:
		if (is_bad_port(r->url))
			return "that port is not for the web";
		if (r->type == REQUEST_TYPE_BASIC && is_same_origin(r->client,
				r->url))
			return NULL;
		if (r->mode == REQUEST_SAME_ORIGIN)
			return "it is another site";
		r->type = r->mode == REQUEST_CORS ? REQUEST_TYPE_CORS :
				REQUEST_TYPE_OPAQUE;
		if (r->type == REQUEST_TYPE_OPAQUE && (r->redirect !=
				REQUEST_REDIRECT_FOLLOW ||
				is_simple_method(r->method) == false))
			return "that needs CORS";
		return NULL;

	case NSURL_SCHEME_DATA:
		return NULL;

	case NSURL_SCHEME_FILE:
		if (nsurl_get_scheme_type(r->client) == NSURL_SCHEME_FILE &&
				may_read_file(r->client, r->url))
			return NULL;
		return "the page may not read that file";

	default:
		if (strncmp(url, "blob:", 5) == 0 && strncmp(url + 5,
				r->origin, strlen(r->origin)) == 0 &&
				url[5 + strlen(r->origin)] == '/' &&
				strcmp(r->method, "GET") == 0)
			return NULL;
		return "that cannot be fetched";
	}
}

static bool add_line(char ***lines, const char *name, const char *value)
{
	size_t n = 0;
	char **more;

	while (*lines != NULL && (*lines)[n] != NULL)
		n++;
	more = realloc(*lines, (n + 2) * sizeof(*more));
	if (more == NULL)
		return false;
	*lines = more;
	more[n + 1] = NULL;
	more[n] = malloc(strlen(name) + strlen(value) + 3);
	if (more[n] == NULL)
		return false;
	/* libcurl takes "Name:" for its own header to be left out, and
	 * "Name;" for one without a value */
	sprintf(more[n], value[0] != '\0' ? "%s: %s" : "%s;", name, value);
	return true;
}

/** Where a request comes from, for the other side: all to its own site, only
 * the origin to others (Referrer Policy, strict-origin-when-cross-origin) */
static char *referer(const struct request *r)
{
	char *text = NULL;
	size_t len;

	if (nsoption_bool(send_referer) == false || is_http(r->client) ==
			false || is_http(r->url) == false)
		return NULL;
	if (is_same_origin(r->client, r->url)) {
		nsurl_get(r->client, NSURL_COMPLETE & ~NSURL_CREDENTIALS,
				&text, &len);
		return text;
	}
	if (nsurl_get_scheme_type(r->client) == NSURL_SCHEME_HTTPS &&
			nsurl_get_scheme_type(r->url) != NSURL_SCHEME_HTTPS)
		return NULL;
	text = request_origin(r->client);
	if (text != NULL) {
		char *with_slash = realloc(text, strlen(text) + 2);

		if (with_slash != NULL)
			text = strcat(with_slash, "/");
	}
	return text;
}

/** Send it to its URL, or ask that site first whether it may be sent */
static void send_request(struct request *r)
{
	struct fetch_options options = { 0 };
	const char *why = r->failure != NULL ? r->failure : classify(r);
	char **lines = NULL, *from, *names;
	bool ok = true, has_type = false;
	unsigned int i;

	if (why != NULL) {
		fail(r, why);
		return;
	}
	names = r->type == REQUEST_TYPE_CORS ? unsafe_names(r) : NULL;
	if (r->asked == false && r->type == REQUEST_TYPE_CORS && (r->ask_first
			|| names != NULL || !is_simple_method(r->method)))
		r->asking = true;
	/* Leave is for this URL only */
	r->asked = r->asking;

	from = referer(r);
	if (from != NULL)
		ok = add_line(&lines, "Referer", from);
	free(from);
	if (r->type == REQUEST_TYPE_CORS || (is_http(r->url) &&
			strcmp(r->method, "GET") != 0 && strcmp(r->method,
			"HEAD") != 0))
		ok = ok && add_line(&lines, "Origin", r->origin);

	if (r->asking) {
		options.method = "OPTIONS";
		ok = ok && add_line(&lines, "Access-Control-Request-Method",
				r->method);
		if (names != NULL)
			ok = ok && add_line(&lines,
					"Access-Control-Request-Headers",
					names);
	} else {
		options.method = r->method;
		options.body = r->body;
		options.body_len = r->body_len;
		options.credentials = with_credentials(r);
		options.own_site = is_same_origin(r->client, r->url);
		for (i = 0; i < r->headers.count; i++) {
			const struct request_header *h = &r->headers.list[i];

			if (r->type == REQUEST_TYPE_OPAQUE &&
					!request_is_simple_header(h->name,
							h->value))
				continue;
			has_type |= strcasecmp(h->name, "Content-Type") == 0;
			ok = ok && add_line(&lines, h->name, h->value);
		}
		if (has_type == false) {
			/* else libcurl says that it is a form */
			ok = ok && add_line(&lines, "Content-Type", "x");
			if (ok) {
				for (i = 0; lines[i + 1] != NULL; i++)
					;
				strcpy(lines[i], "Content-Type:");
			}
		}
	}
	free(names);

	if (ok == false || fetch_start_with_options(r->url, r->client, receive,
			r, (const char **) lines, &options, &r->fetch) !=
			NSERROR_OK) {
		r->fetch = NULL;
		fail(r, "it cannot be sent");
	}
	for (i = 0; lines != NULL && lines[i] != NULL; i++)
		free(lines[i]);
	free(lines);
}

/* exported interface documented in content/request.h */
nserror request_start(const struct request_params *params,
		const struct request_callbacks *callbacks, void *pw,
		struct request **request)
{
	struct request *r = calloc(1, sizeof(*r));
	unsigned int i;
	bool ok = true;

	if (r == NULL)
		return NSERROR_NOMEM;
	r->callbacks = callbacks;
	r->pw = pw;
	r->method = strdup(params->method);
	r->url = nsurl_ref(params->url);
	r->client = nsurl_ref(params->client);
	r->mode = params->mode;
	r->credentials = params->credentials;
	r->redirect = params->redirect;
	r->ask_first = params->ask_first;
	r->origin = request_origin(params->client);
	r->type = REQUEST_TYPE_BASIC;
	for (i = 0; i < params->headers.count; i++) {
		const struct request_header *h = &params->headers.list[i];

		ok = ok && request_headers_add(&r->headers, h->name,
				strlen(h->name), h->value, strlen(h->value));
	}
	if (params->body != NULL) {
		r->body = malloc(params->body_len + 1);
		if (r->body != NULL)
			memcpy(r->body, params->body, params->body_len);
		ok = ok && r->body != NULL;
		r->body_len = params->body_len;
	}
	if (ok == false || r->method == NULL || r->origin == NULL) {
		destroy(r);
		return NSERROR_NOMEM;
	}
	*request = r;
	send_request(r);
	return NSERROR_OK;
}

/* exported interface documented in content/request.h */
void request_free(struct request *r)
{
	if (r == NULL || r->gone)
		return;
	r->gone = true;
	if (r->fetch != NULL) {
		fetch_abort(r->fetch);
		r->fetch = NULL;
	}
	guit->misc->schedule(-1, tell_failure, r);
	guit->misc->schedule(-1, tell_done, r);
	if (r->busy == 0)
		destroy(r);
}
