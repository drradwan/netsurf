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

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libwapcaplet/libwapcaplet.h>

#include "utils/nsurl.h"
#include "utils/ring.h"
#include "content/fetch.h"
#include "content/fetchers.h"
#include "content/fetchers/blob.h"

struct blob {
	unsigned int refs;	/**< The list and the fetches that read it */
	char *url;
	char *type;
	char *data;
	size_t len;
	struct blob *next;
};

static struct blob *blobs;

struct fetch_blob_context {
	struct fetch *parent_fetch;
	struct blob *blob;	/**< NULL if there is none */
	bool aborted;
	bool locked;
	struct fetch_blob_context *r_next, *r_prev;
};

static struct fetch_blob_context *ring;

static void blob_unref(struct blob *blob)
{
	if (blob == NULL || --blob->refs > 0)
		return;
	free(blob->url);
	free(blob->type);
	free(blob->data);
	free(blob);
}

/* exported interface documented in content/fetchers/blob.h */
nserror fetch_blob_add(const char *url, const char *type, const void *data,
		size_t len)
{
	struct blob *blob = calloc(1, sizeof(*blob));

	if (blob == NULL)
		return NSERROR_NOMEM;
	blob->refs = 1;
	blob->url = strdup(url);
	blob->type = strdup(type);
	blob->data = malloc(len + 1);
	if (blob->url == NULL || blob->type == NULL || blob->data == NULL) {
		blob_unref(blob);
		return NSERROR_NOMEM;
	}
	if (len > 0)
		memcpy(blob->data, data, len);
	blob->len = len;
	blob->next = blobs;
	blobs = blob;
	return NSERROR_OK;
}

/** Where in the list a URL is; its fragment does not matter */
static struct blob **find(const char *url)
{
	size_t len = strcspn(url, "#");
	struct blob **at;

	for (at = &blobs; *at != NULL; at = &(*at)->next) {
		if (strlen((*at)->url) == len && strncmp((*at)->url, url,
				len) == 0)
			break;
	}
	return at;
}

/* exported interface documented in content/fetchers/blob.h */
void fetch_blob_remove(const char *url)
{
	struct blob **at = find(url), *blob = *at;

	if (blob != NULL) {
		*at = blob->next;
		blob_unref(blob);
	}
}

static bool fetch_blob_initialise(lwc_string *scheme)
{
	return true;
}

static void fetch_blob_finalise(lwc_string *scheme)
{
}

static bool fetch_blob_can_fetch(const nsurl *url)
{
	return true;
}

static void *fetch_blob_setup(struct fetch *parent_fetch, nsurl *url,
		bool only_2xx, bool downgrade_tls, const char *post_urlenc,
		const struct fetch_multipart_data *post_multipart,
		const char **headers)
{
	struct fetch_blob_context *c = calloc(1, sizeof(*c));

	if (c == NULL)
		return NULL;
	c->parent_fetch = parent_fetch;
	c->blob = *find(nsurl_access(url));
	if (c->blob != NULL)
		c->blob->refs++;
	RING_INSERT(ring, c);
	return c;
}

static bool fetch_blob_start(void *ctx)
{
	return true;
}

static void fetch_blob_abort(void *ctx)
{
	struct fetch_blob_context *c = ctx;

	/* The poll loop frees it */
	c->aborted = true;
}

static void fetch_blob_free(void *ctx)
{
	struct fetch_blob_context *c = ctx;

	blob_unref(c->blob);
	free(c);
}

/** Any message can have the fetch aborted */
static void send_message(struct fetch_blob_context *c, fetch_msg_type type,
		const void *data, size_t len)
{
	fetch_msg msg;

	if (c->aborted)
		return;
	msg.type = type;
	if (type == FETCH_ERROR) {
		msg.data.error = data;
	} else {
		msg.data.header_or_data.buf = data;
		msg.data.header_or_data.len = len;
	}
	c->locked = true;
	fetch_send_callback(&msg, c->parent_fetch);
	c->locked = false;
}

static void process(struct fetch_blob_context *c)
{
	const char name[] = "Content-Type: ";
	char length[48], *type;

	if (c->blob == NULL) {
		send_message(c, FETCH_ERROR, "There is no such blob", 0);
		return;
	}
	fetch_set_http_code(c->parent_fetch, 200);
	type = malloc(sizeof(name) + strlen(c->blob->type));
	if (type != NULL && c->blob->type[0] != '\0') {
		strcpy(type, name);
		strcat(type, c->blob->type);
		send_message(c, FETCH_HEADER, type, strlen(type));
	}
	free(type);
	snprintf(length, sizeof(length), "Content-Length: %lu",
			(unsigned long) c->blob->len);
	send_message(c, FETCH_HEADER, length, strlen(length));
	if (c->blob->len > 0)
		send_message(c, FETCH_DATA, c->blob->data, c->blob->len);
	send_message(c, FETCH_FINISHED, NULL, 0);
}

static void fetch_blob_poll(lwc_string *scheme)
{
	struct fetch_blob_context *c, *save_ring = NULL;

	while (ring != NULL) {
		c = ring;
		RING_REMOVE(ring, c);

		/* A message of it may have us polled again */
		if (c->locked) {
			RING_INSERT(save_ring, c);
			continue;
		}
		if (c->aborted == false)
			process(c);
		fetch_remove_from_queues(c->parent_fetch);
		fetch_free(c->parent_fetch);
	}
	ring = save_ring;
}

/* exported interface documented in content/fetchers/blob.h */
nserror fetch_blob_register(void)
{
	lwc_string *scheme;
	const struct fetcher_operation_table fetcher_ops = {
		.initialise = fetch_blob_initialise,
		.acceptable = fetch_blob_can_fetch,
		.setup = fetch_blob_setup,
		.start = fetch_blob_start,
		.abort = fetch_blob_abort,
		.free = fetch_blob_free,
		.poll = fetch_blob_poll,
		.finalise = fetch_blob_finalise
	};

	if (lwc_intern_string("blob", 4, &scheme) != lwc_error_ok)
		return NSERROR_NOMEM;
	return fetcher_add(scheme, &fetcher_ops);
}
