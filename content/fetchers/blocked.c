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
 * Not asking other sites for advertising and tracking, implementation.
 */

#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nspsl.h>

#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "utils/ring.h"

#include "content/fetch.h"
#include "content/fetchers.h"
#include "content/fetchers/blocked.h"

static const char magic[8] = "NSFBLK01";

/** Sorted hashes of the names, the lowest byte first; pages of the file that the
 * system can drop */
static const uint8_t (*hosts)[sizeof(uint64_t)];
static size_t host_count;

/** Sites on which nothing is blocked */
static char **sites;
static size_t site_count;
static char *sites_file;

/* ── The list ──────────────────────────────────────────────────────────── */

/** FNV-1a, http://www.isthe.com/chongo/tech/comp/fnv/ */
#define HASH_START UINT64_C(0xcbf29ce484222325)

/** The hash of what came before, which is h, and this */
static uint64_t hash(uint64_t h, const char *text, size_t len)
{
	for (; len > 0; text++, len--)
		h = (h ^ (uint8_t) *text) * UINT64_C(0x100000001b3);
	return h;
}

static uint64_t host_at(size_t i)
{
	uint64_t h = 0;
	size_t byte;

	for (byte = sizeof(h); byte > 0; byte--)
		h = h << 8 | hosts[i][byte - 1];
	return h;
}

static bool is_listed(uint64_t h)
{
	size_t low = 0, high = host_count;

	while (low < high) {
		const size_t middle = low + (high - low) / 2;
		const uint64_t at = host_at(middle);

		if (at == h)
			return true;
		if (at < h)
			low = middle + 1;
		else
			high = middle;
	}
	return false;
}

/** Whether a path of a host is listed, or one that it is below
 *
 * \param h  the hash of the host */
static bool is_path_listed(uint64_t h, const char *path, size_t len)
{
	size_t start = 0, end;
	int depth;

	/* make-blocklist.py takes no more: a long path is not looked up whole */
	for (depth = 0; depth < 4 && start < len; depth++) {
		/* servers take "//" for "/" */
		while (start + 1 < len && path[start + 1] == '/')
			start++;
		for (end = start + 1; end < len && path[end] != '/'; end++)
			;
		h = hash(h, path + start, end - start);
		if (is_listed(h))
			return true;
		start = end;
	}
	return false;
}

/** Get the host of a URL, which is in lower case
 *
 * \return false if it has none or a very long one */
static bool get_host(const nsurl *url, char host[256])
{
	lwc_string *part = nsurl_get_component(url, NSURL_HOST);
	size_t len;

	if (part == NULL)
		return false;
	len = lwc_string_length(part);
	if (len > 0 && len < 256) {
		memcpy(host, lwc_string_data(part), len);
		host[len] = '\0';
	}
	lwc_string_unref(part);
	return len > 0 && len < 256;
}

/** The part of a host that its owner has registered, or all of it */
static const char *get_site(const char *host)
{
	const char *site = nspsl_getpublicsuffix(host);

	return site != NULL ? site : host;
}

static size_t find_site(const char *site)
{
	size_t i;

	for (i = 0; i < site_count; i++) {
		if (strcmp(sites[i], site) == 0)
			break;
	}
	return i;
}

/* exported interface documented in content/fetchers/blocked.h */
bool blocked_is_blocked(const nsurl *url, const nsurl *page, bool verifiable)
{
	char host[256], page_host[256];
	const char *name;
	lwc_string *path;
	bool host_listed = false, path_listed = false;

	if (host_count == 0 || verifiable || page == NULL ||
			get_host(url, host) == false ||
			get_host(page, page_host) == false)
		return false;

	path = nsurl_get_component(url, NSURL_PATH);
	/* Its name and those above, but not "com" */
	for (name = host; strchr(name, '.') != NULL;
			name = strchr(name, '.') + 1) {
		const uint64_t h = hash(HASH_START, name, strlen(name));

		host_listed = host_listed || is_listed(h);
		path_listed = path_listed || (path != NULL && is_path_listed(h,
				lwc_string_data(path), lwc_string_length(path)));
	}
	if (path != NULL)
		lwc_string_unref(path);
	/* A path is listed for the site that has it, a host for the others */
	return (path_listed || (host_listed &&
			strcmp(get_site(host), get_site(page_host)) != 0)) &&
			find_site(get_site(page_host)) == site_count;
}

/* ── Sites without it ──────────────────────────────────────────────────── */

static nserror add_site(const char *site)
{
	char **more = realloc(sites, (site_count + 1) * sizeof(*sites));

	if (more == NULL)
		return NSERROR_NOMEM;
	sites = more;
	sites[site_count] = strdup(site);
	if (sites[site_count] == NULL)
		return NSERROR_NOMEM;
	site_count++;
	return NSERROR_OK;
}

/* exported interface documented in content/fetchers/blocked.h */
bool blocked_is_on(const nsurl *page)
{
	char host[256];

	return host_count > 0 && get_host(page, host) &&
			find_site(get_site(host)) == site_count;
}

/* exported interface documented in content/fetchers/blocked.h */
nserror blocked_set_on(const nsurl *page, bool on)
{
	char host[256];
	size_t i;
	nserror res = NSERROR_OK;
	FILE *f;

	if (host_count == 0 || get_host(page, host) == false)
		return NSERROR_BAD_URL;
	i = find_site(get_site(host));
	if (on == (i == site_count))
		return NSERROR_OK;
	if (on) {
		free(sites[i]);
		sites[i] = sites[--site_count];
	} else {
		res = add_site(get_site(host));
	}
	if (res != NSERROR_OK || sites_file == NULL)
		return res;

	f = fopen(sites_file, "w");
	if (f == NULL)
		return NSERROR_SAVE_FAILED;
	for (i = 0; i < site_count; i++)
		fprintf(f, "%s\n", sites[i]);
	return fclose(f) == 0 ? NSERROR_OK : NSERROR_SAVE_FAILED;
}

/* exported interface documented in content/fetchers/blocked.h */
nserror blocked_init(const char *hosts_path, const char *sites_path)
{
	struct stat st;
	const char *data;
	char line[256];
	FILE *f;
	int fd;

	fd = open(hosts_path, O_RDONLY);
	if (fd < 0)
		return NSERROR_NOT_FOUND;
	if (fstat(fd, &st) != 0 || st.st_size <= (off_t) sizeof(magic) ||
			(st.st_size - sizeof(magic)) % sizeof(*hosts) != 0) {
		close(fd);
		return NSERROR_INVALID;
	}
	data = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (data == MAP_FAILED)
		return NSERROR_NOMEM;
	if (memcmp(data, magic, sizeof(magic)) != 0) {
		munmap((void *) data, st.st_size);
		return NSERROR_INVALID;
	}
	hosts = (const void *) (data + sizeof(magic));
	host_count = (st.st_size - sizeof(magic)) / sizeof(*hosts);

	sites_file = strdup(sites_path);
	f = fopen(sites_path, "r");
	while (f != NULL && fgets(line, sizeof(line), f) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] != '\0')
			add_site(line);
	}
	if (f != NULL)
		fclose(f);
	NSLOG(netsurf, INFO, "%zu hosts are blocked, not on %zu sites",
			host_count, site_count);
	return NSERROR_OK;
}

/* ── The fetcher, which fails as one whose host is not found ───────────── */

struct blocked_fetch {
	struct fetch *parent;
	bool aborted;
	struct blocked_fetch *r_next, *r_prev;
};

static struct blocked_fetch *ring;

static bool blocked_initialise(lwc_string *scheme)
{
	(void) scheme;
	return true;
}

static void blocked_finalise(lwc_string *scheme)
{
	(void) scheme;
}

static bool blocked_acceptable(const nsurl *url)
{
	(void) url;
	return true;
}

static void *blocked_setup(struct fetch *parent, nsurl *url, bool only_2xx,
		bool downgrade_tls, const char *post_urlenc,
		const struct fetch_multipart_data *post_multipart,
		const char **headers)
{
	struct blocked_fetch *f = calloc(1, sizeof(*f));

	if (f != NULL) {
		f->parent = parent;
		RING_INSERT(ring, f);
	}
	return f;
}

static bool blocked_start(void *fetch)
{
	(void) fetch;
	return true;
}

static void blocked_abort(void *fetch)
{
	/* The poll takes it off the ring */
	((struct blocked_fetch *) fetch)->aborted = true;
}

static void blocked_free(void *fetch)
{
	free(fetch);
}

static void blocked_poll(lwc_string *scheme)
{
	(void) scheme;
	while (ring != NULL) {
		struct blocked_fetch *f = ring;
		fetch_msg msg = { .type = FETCH_ERROR };

		/* Off first: the callback can come back here */
		RING_REMOVE(ring, f);
		msg.data.error = "Blocked";
		if (f->aborted == false)
			fetch_send_callback(&msg, f->parent);
		fetch_remove_from_queues(f->parent);
		fetch_free(f->parent);
	}
}

/* exported interface documented in content/fetchers/blocked.h */
nserror fetch_blocked_register(void)
{
	static const struct fetcher_operation_table ops = {
		.initialise = blocked_initialise,
		.acceptable = blocked_acceptable,
		.setup = blocked_setup,
		.start = blocked_start,
		.abort = blocked_abort,
		.free = blocked_free,
		.poll = blocked_poll,
		.finalise = blocked_finalise
	};
	lwc_string *scheme;

	if (lwc_intern_string(BLOCKED_SCHEME, strlen(BLOCKED_SCHEME),
			&scheme) != lwc_error_ok)
		return NSERROR_NOMEM;
	return fetcher_add(scheme, &ops);
}
