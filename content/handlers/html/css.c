/*
 * Copyright 2013 Vincent Sanders <vince@netsurf-browser.org>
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
 * Processing for html content css operations.
 */

#include "utils/config.h"

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "netsurf/inttypes.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "netsurf/content.h"
#include "content/fetch.h"
#include "content/content_protected.h"
#include "content/hlcache.h"
#include "css/css.h"
#include "css/select.h"
#include "desktop/gui_internal.h"

#include "html/html.h"
#include "html/private.h"
#include "html/css.h"
#include "html/rebuild.h"

static nsurl *html_default_stylesheet_url;
static nsurl *html_adblock_stylesheet_url;
static nsurl *html_quirks_stylesheet_url;
static nsurl *html_user_stylesheet_url;

/**
 * Convert css error to netsurf error.
 */
static nserror css_error_to_nserror(css_error error)
{
	switch (error) {
	case CSS_OK:
		return NSERROR_OK;

	case CSS_NOMEM:
		return NSERROR_NOMEM;

	case CSS_BADPARM:
		return NSERROR_BAD_PARAMETER;

	case CSS_INVALID:
		return NSERROR_INVALID;

	case CSS_FILENOTFOUND:
		return NSERROR_NOT_FOUND;

	case CSS_NEEDDATA:
		return NSERROR_NEED_DATA;

	case CSS_BADCHARSET:
		return NSERROR_BAD_ENCODING;

	case CSS_EOF:
	case CSS_IMPORTS_PENDING:
	case CSS_PROPERTY_NOT_SET:
	default:
		break;
	}
	return NSERROR_CSS;
}


/* A web font a document downloads (CSS @font-face), until its fetch ends or
 * the document goes */
struct html_font_fetch {
	struct fetch *fetch;	/**< The fetch */
	struct html_content *html;	/**< Document the font is for */
	nsurl *url;		/**< What is fetched now */
	unsigned int redirects;	/**< How often it was sent elsewhere */
	char *name;		/**< Family name the sheet gives the font */
	uint8_t *data;		/**< Font file received so far */
	size_t len;		/**< Bytes received */
	size_t size;		/**< Bytes allocated */
};

/* Format fact; source: Fetch 4.4, HTTP-redirect fetch, step 7 */
#define FONT_REDIRECTS 20

static void html_font_fetch_free(struct html_font_fetch *f)
{
	nsurl_unref(f->url);
	free(f->data);
	free(f->name);
	free(f);
}

/**
 * A web font fetch ended: hand the font to the layout, count the fetch
 * done and free it.
 *
 * \param f      The fetch
 * \param loaded The font file arrived complete
 */
static void
html_font_fetch_end(struct html_font_fetch *f, bool loaded)
{
	html_content *html = f->html;
	nserror res = NSERROR_BAD_PARAMETER;
	unsigned int i;

	for (i = 0; i < html->font_fetch_count; i++) {
		if (html->font_fetches[i] == f) {
			html->font_fetches[i] =
				html->font_fetches[--html->font_fetch_count];
			break;
		}
	}

	if (loaded && html->font_func->add_font != NULL) {
		res = html->font_func->add_font(f->name, f->data, f->len);
		NSLOG(netsurf, INFO, "web font %s: %s", f->name,
				messages_get_errorcode(res));
	}
	html_fetch_ended(html);
	NSLOG(netsurf, INFO, "%d fetches active", html->base.active);

	html_font_fetch_free(f);

	if (!html->converting) {
		/* conversion waits for the fonts as for any other object */
		if (html_can_begin_conversion(html)) {
			html_begin_conversion(html);
		}
	} else if (loaded && res == NSERROR_OK) {
		/* the font changes glyph widths, which the boxes keep */
		html->remake_boxes = true;
		html_dom_changed(html);
	}
}

static void html_font_fetch_callback(const fetch_msg *msg, void *p);

/**
 * Fetch what a web font's url is now
 *
 * \return true when the fetch was started
 */
static bool html_font_fetch_from(struct html_font_fetch *f)
{
	/* the fetchers read the header list up to its NULL end without
	 * checking for an empty list */
	const char *headers[1] = { NULL };

	f->fetch = NULL;
	return fetch_start(f->url, NULL, html_font_fetch_callback, f, false,
			NULL, NULL, false, false, headers,
			&f->fetch) == NSERROR_OK && f->fetch != NULL;
}

/**
 * A web font is elsewhere
 *
 * \return whether it is fetched from there
 */
static bool
html_font_fetch_redirect(struct html_font_fetch *f, const char *where)
{
	nsurl *url;
	enum nsurl_scheme_type type;

	if (where == NULL || ++f->redirects > FONT_REDIRECTS ||
			nsurl_join(f->url, where, &url) != NSERROR_OK)
		return false;
	type = nsurl_get_scheme_type(url);
	if (type != NSURL_SCHEME_HTTP && type != NSURL_SCHEME_HTTPS) {
		nsurl_unref(url);	/* no site leads to a file here */
		return false;
	}
	nsurl_unref(f->url);
	f->url = url;
	f->len = 0;
	return html_font_fetch_from(f);
}

/**
 * Callback for a web font fetch
 *
 * \param msg The fetch event
 * \param p   The fetch (struct html_font_fetch)
 */
static void
html_font_fetch_callback(const fetch_msg *msg, void *p)
{
	struct html_font_fetch *f = p;

	switch (msg->type) {
	case FETCH_DATA:
		if (f->len + msg->data.header_or_data.len > f->size) {
			size_t new_size = (f->size == 0) ?
					msg->data.header_or_data.len : f->size;
			uint8_t *new_data;

			while (new_size < f->len + msg->data.header_or_data.len) {
				new_size *= 2;
			}
			new_data = realloc(f->data, new_size);
			if (new_data == NULL) {
				/* it frees the fetch, which says no more */
				fetch_abort(f->fetch);
				html_font_fetch_end(f, false);
				return;
			}
			f->data = new_data;
			f->size = new_size;
		}
		memcpy(f->data + f->len, msg->data.header_or_data.buf,
				msg->data.header_or_data.len);
		f->len += msg->data.header_or_data.len;
		return;

	case FETCH_FINISHED:
		html_font_fetch_end(f, f->len > 0);
		return;

	case FETCH_ERROR:
		NSLOG(netsurf, INFO, "web font %s failed: %s", f->name,
				msg->data.error);
		html_font_fetch_end(f, false);
		return;

	case FETCH_REDIRECT:
		if (!html_font_fetch_redirect(f, msg->data.redirect))
			html_font_fetch_end(f, false);
		return;

	default:
		/* it took too long, its certificate is not good, ... */
		if (msg->type >= FETCH_MIN_FINISHED_MSG)
			html_font_fetch_end(f, false);
		return;
	}
}

/**
 * Fetch a web font for a document (CSS @font-face)
 *
 * \param htmlc  The document
 * \param family Family name the sheet gives the font
 * \param url    URL of the font file
 * \return true when the fetch was started
 */
static bool
html_font_fetch_start(html_content *htmlc, lwc_string *family, nsurl *url)
{
	struct html_font_fetch **fetches;
	struct html_font_fetch *f;
	size_t len;

	f = calloc(1, sizeof(*f));
	if (f == NULL) {
		return false;
	}
	len = lwc_string_length(family);
	f->name = malloc(len + 1);
	fetches = realloc(htmlc->font_fetches,
			(htmlc->font_fetch_count + 1) * sizeof(*fetches));
	if (fetches != NULL)
		htmlc->font_fetches = fetches;	/* it has moved */
	if (f->name == NULL || fetches == NULL) {
		free(f->name);
		free(f);
		return false;
	}
	memcpy(f->name, lwc_string_data(family), len);
	f->name[len] = '\0';

	f->url = nsurl_ref(url);
	if (!html_font_fetch_from(f)) {
		html_font_fetch_free(f);
		return false;
	}

	NSLOG(netsurf, INFO, "fetching web font %s: %s", f->name,
			nsurl_access(url));

	fetches[htmlc->font_fetch_count++] = f;
	f->html = htmlc;
	htmlc->base.active++;

	return true;
}

/** Whether FreeType, as it is built here, reads what a source's format() says
 * it is; WOFF2 needs Brotli. One that says nothing is tried. */
static bool html_css_font_is_readable(const css_font_face_src *src)
{
	const css_font_face_format format = css_font_face_src_format(src);

	return format == CSS_FONT_FACE_FORMAT_UNSPECIFIED || (format &
			(CSS_FONT_FACE_FORMAT_WOFF |
			 CSS_FONT_FACE_FORMAT_OPENTYPE)) != 0;
}

/**
 * Fetch the web fonts a stylesheet defines (CSS @font-face)
 *
 * The first url() source of each face that can be read is fetched, relative
 * to the stylesheet.  local() sources are not used.
 *
 * \param htmlc     The document
 * \param sheet_url URL of the stylesheet, for relative locations
 * \param sheet     The stylesheet
 * \return the number of fetches started
 */
static unsigned int
html_css_fetch_font_faces(html_content *htmlc, nsurl *sheet_url,
		const css_stylesheet *sheet)
{
	css_error error;
	uint32_t count = 0;
	uint32_t i;
	unsigned int started = 0;

	if (htmlc->font_func->add_font == NULL) {
		return 0;
	}

	error = css_stylesheet_count_font_faces(sheet, &count);
	if (error != CSS_OK) {
		return 0;
	}

	for (i = 0; i < count; i++) {
		const css_font_face *face = NULL;
		lwc_string *family = NULL;
		uint32_t n_srcs = 0;
		uint32_t s;

		if (css_stylesheet_get_font_face(sheet, i, &face) != CSS_OK ||
				css_font_face_get_font_family(face, &family) != CSS_OK ||
				css_font_face_count_srcs(face, &n_srcs) != CSS_OK) {
			continue;
		}

		for (s = 0; s < n_srcs; s++) {
			const css_font_face_src *src = NULL;
			lwc_string *location = NULL;
			nsurl *joined = NULL;

			if (css_font_face_get_src(face, s, &src) != CSS_OK ||
					css_font_face_src_location_type(src) !=
						CSS_FONT_FACE_LOCATION_TYPE_URI ||
					html_css_font_is_readable(src) == false ||
					css_font_face_src_get_location(src, &location) != CSS_OK) {
				continue;
			}
			if (nsurl_join(sheet_url, lwc_string_data(location), &joined) == NSERROR_OK) {
				if (html_font_fetch_start(htmlc, family, joined)) {
					started++;
				}
				nsurl_unref(joined);
			}
			break;
		}
	}

	return started;
}


/** What a link element is told, or was: load or error (HTML 4.6.6) */
struct html_link_event {
	struct html_link_event *next;
	dom_node *node;
	dom_string *href;	/**< Of what was not fetched, else NULL */
	bool loaded;
	bool told;
};

/** Fire what link elements wait for (scheduled callback) */
static void tell_links(void *pw)
{
	html_content *c = pw;
	struct html_link_event *e;

	/* A handler can add to the list, or have the page replaced: then this
	 * is scheduled again, or not any more */
	for (e = c->link_events; e != NULL && e->told; e = e->next)
		;
	if (e == NULL)
		return;
	e->told = true;
	guit->misc->schedule(0, tell_links, c);
	html_fire_load_soon(c);
	dom_node *node = dom_node_ref(e->node);
	fire_generic_dom_event(e->loaded ? corestring_dom_load :
			corestring_dom_error, node, false, false);
	dom_node_unref(node);
}

/* exported function documented in html/css.h */
bool html_css_links_awaited(html_content *c)
{
	const struct html_link_event *e;

	for (e = c->link_events; e != NULL; e = e->next)
		if (e->told == false)
			return true;
	return false;
}

static void free_link_event(struct html_link_event *e)
{
	dom_node_unref(e->node);
	if (e->href != NULL)
		dom_string_unref(e->href);
	free(e);
}

/**
 * Tell a link element that its sheet came or failed, once the running script
 * ends and before the page hears load
 *
 * \param href  Of a sheet that is not fetched, as it is for another medium or
 *              only a hint: it counts as there, once for each address. Pages
 *              have themselves told so to use it then: media="print"
 *              onload="this.media='all'". Else NULL.
 */
static void tell_link(html_content *c, dom_node *node, bool loaded,
		dom_string *href)
{
	struct html_link_event **at = &c->link_events, *e;

	while (*at != NULL) {
		e = *at;
		if (e->node == node && e->href != NULL && href != NULL &&
				dom_string_isequal(e->href, href))
			return;
		if (e->told && e->href == NULL) {
			*at = e->next;
			free_link_event(e);
		} else {
			at = &e->next;
		}
	}
	e = calloc(1, sizeof(*e));
	if (e == NULL)
		return;
	e->node = dom_node_ref(node);
	e->href = href != NULL ? dom_string_ref(href) : NULL;
	e->loaded = loaded;
	*at = e;
	guit->misc->schedule(0, tell_links, c);
}

/**
 * Callback for fetchcache() for stylesheets.
 */
static nserror
html_convert_css_callback(hlcache_handle *css,
			  const hlcache_event *event,
			  void *pw)
{
	html_content *parent = pw;
	unsigned int i;
	struct html_stylesheet *s;
	content_msg type = event->type;
	long status;

	/* Find sheet */
	for (i = 0, s = parent->stylesheets;
	     i != parent->stylesheet_count;
	     i++, s++) {
		if (s->sheet == css)
			break;
	}

	if (i == parent->stylesheet_count)
		return NSERROR_OK;	/* it was taken out */

	/* What a server says of a missing one is no sheet */
	status = content_get_http_code(css);
	if (type == CONTENT_MSG_DONE && status != 0 &&
			(status < 200 || status > 299))
		type = CONTENT_MSG_ERROR;

	switch (type) {

	case CONTENT_MSG_DONE:
		NSLOG(netsurf, INFO, "done stylesheet slot %d '%s'", i,
		      nsurl_access(hlcache_handle_get_url(css)));
		if (s->node != NULL)
			tell_link(parent, s->node, true, NULL);
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);

		/* CSS @font-face: the fonts are objects of this document,
		 * fetched before it is converted.  Each fetch counts itself
		 * active when it starts. */
		html_css_fetch_font_faces(parent, hlcache_handle_get_url(css),
				nscss_get_stylesheet(css));
		break;

	case CONTENT_MSG_ERROR:
		NSLOG(netsurf, INFO, "stylesheet %s failed: %s",
		      nsurl_access(hlcache_handle_get_url(css)),
		      event->type == CONTENT_MSG_ERROR ?
		      event->data.errordata.errormsg : "HTTP status");

		hlcache_handle_release(css);
		s->sheet = NULL;
		if (s->node != NULL)
			tell_link(parent, s->node, false, NULL);
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);
		break;

	case CONTENT_MSG_POINTER:
		/* Really don't want this to continue after the switch */
		return NSERROR_OK;

	default:
		break;
	}

	if (type == CONTENT_MSG_DONE)
		html_sheet_changed(parent, s->root, NULL,
				nscss_get_stylesheet(css));

	if (parent->converting == false && html_can_begin_conversion(parent)) {
		html_begin_conversion(parent);
	}

	return NSERROR_OK;
}


/**
 * Fetch a style element's text like a stylesheet, for what it imports
 */
static nserror
html_stylesheet_from_text(html_content *c, dom_string *style,
			  hlcache_handle **sheet)
{
	hlcache_child_context child;
	nsurl *url;
	nserror error;
	uint32_t key;
	char urlbuf[64];

	child.charset = c->encoding;
	child.quirks = c->base.quirks;

	error = html_css_fetcher_add_item(style, c->base_url, &key);
	if (error != NSERROR_OK)
		return error;

	snprintf(urlbuf, sizeof(urlbuf), "x-ns-css:%"PRIu32"", key);

	error = nsurl_create(urlbuf, &url);
	if (error != NSERROR_OK) {
		return error;
	}

	error = hlcache_handle_retrieve(url, 0,
			content_get_url(&c->base), NULL,
			html_convert_css_callback, c, &child, CONTENT_CSS,
			sheet);
	nsurl_unref(url);
	if (error != NSERROR_OK)
		return error;

	c->base.active++;
	NSLOG(netsurf, INFO, "%d fetches active", c->base.active);

	return NSERROR_OK;
}


/* exported function documented in html/css.h */
css_stylesheet *html_css_sheet(const struct html_stylesheet *s)
{
	if (s->own != NULL)
		return s->own;
	/* One that is still being read has no place in the cascade */
	if (s->sheet != NULL && content_get_status(s->sheet) ==
			CONTENT_STATUS_DONE)
		return nscss_get_stylesheet(s->sheet);
	return NULL;
}


/* exported function documented in html/css.h */
css_stylesheet *html_css_sheet_to_edit(html_content *c,
		struct html_stylesheet *s)
{
	css_stylesheet *shared = html_css_sheet(s);
	const uint8_t *data;
	css_rule *rule;
	uint32_t i;
	size_t size;

	if (s->own != NULL || shared == NULL)
		return shared;

	/** \todo what a sheet imports is tied to it, so such a sheet stays the
	 * shared one */
	for (i = 0; (rule = css_stylesheet_rule(shared, NULL, i)) != NULL;
			i++) {
		if (css_rule_get_kind(rule) == CSS_RULE_KIND_IMPORT)
			return shared;
	}

	data = content__get_source_data(hlcache_handle_get_content(s->sheet),
			&size);
	if (data == NULL && size != 0)
		return shared;
	s->own = nscss_create_sheet(size != 0 ? (const char *) data : "", size,
			nsurl_access(hlcache_handle_get_url(s->sheet)),
			c->quirks != DOM_DOCUMENT_QUIRKS_MODE_NONE);
	return s->own != NULL ? s->own : shared;
}


/** The sheet of an element, or NULL */
static struct html_stylesheet *sheet_of_node(html_content *c, dom_node *node)
{
	unsigned int i;

	for (i = STYLESHEET_START; i < c->stylesheet_count; i++) {
		if (c->stylesheets[i].node == node)
			return &c->stylesheets[i];
	}
	return NULL;
}


/** Whether a node is a later sibling of one, or is below such a sibling */
static bool follows(dom_node *node, dom_node *one)
{
	dom_node *n = NULL, *next;
	bool found = false;

	dom_node_get_next_sibling(one, &n);
	while (n != NULL && found == false) {
		dom_node_contains(n, node, &found);
		next = NULL;
		if (found == false)
			dom_node_get_next_sibling(n, &next);
		dom_node_unref(n);
		n = next;
	}
	return found;
}


/** Whether a node comes before another one of its document */
static bool comes_before(dom_node *node, dom_node *other)
{
	dom_node *n = dom_node_ref(node);
	bool found = false;

	while (n != NULL && found == false) {
		dom_node *parent = NULL;

		found = follows(other, n);
		dom_node_get_parent_node(n, &parent);
		dom_node_unref(n);
		n = parent;
	}
	if (n != NULL)
		dom_node_unref(n);
	return found;
}


/**
 * Add an entry for an element's sheet, in the order of the document
 *
 * This moves the other entries.
 */
static struct html_stylesheet *add_sheet(html_content *c, dom_node *node)
{
	struct html_stylesheet *s;
	struct dom_shadow_root *root = dom_node_containing_shadow_root(node);
	unsigned int at = c->stylesheet_count, i;

	s = realloc(c->stylesheets, sizeof(*s) * (at + 1));
	if (s == NULL) {
		content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
		return NULL;
	}
	c->stylesheets = s;

	/* Only those of its own tree have an order with it */
	for (i = c->stylesheet_count; i > STYLESHEET_START; i--) {
		if (s[i - 1].root != root)
			continue;
		if (comes_before(node, s[i - 1].node) == false)
			break;
		at = i - 1;
	}
	memmove(&s[at + 1], &s[at], (c->stylesheet_count - at) * sizeof(*s));
	c->stylesheet_count++;

	memset(&s[at], 0, sizeof(*s));
	s[at].node = dom_node_ref(node);
	s[at].root = root;
	s[at].serial = ++c->stylesheet_serial;
	return &s[at];
}


static char *attribute_text(dom_node *node, dom_string *name)
{
	dom_string *value = NULL;
	char *text = NULL;

	if (dom_element_get_attribute(node, name, &value) == DOM_NO_ERR &&
			value != NULL) {
		text = strndup(dom_string_data(value),
				dom_string_byte_length(value));
		dom_string_unref(value);
	}
	return text;
}


/** Let go of what a stylesheet was read from */
static void release_sheet(html_content *c, struct html_stylesheet *s)
{
	if (s->sheet != NULL) {
		if (content_get_status(s->sheet) != CONTENT_STATUS_DONE) {
			hlcache_handle_abort(s->sheet);
			html_fetch_ended(c);
			NSLOG(netsurf, INFO, "%d fetches active",
					c->base.active);
		}
		hlcache_handle_release(s->sheet);
		s->sheet = NULL;
	}
	if (s->own != NULL) {
		css_stylesheet_destroy(s->own);
		s->own = NULL;
	}
	free(s->media);
	s->media = NULL;
}


/** Read a style element whose text is another one now */
static void read_style(html_content *c, struct html_stylesheet *s)
{
	struct html_stylesheet before = *s;
	dom_string *text = NULL;
	char *type = attribute_text(s->node, corestring_dom_type);

	s->modified = false;
	s->sheet = NULL;
	s->own = NULL;
	s->disabled = false;
	s->media = attribute_text(s->node, corestring_dom_media);
	s->serial = ++c->stylesheet_serial;

	if ((type == NULL || type[0] == '\0' ||
			strcasecmp(type, "text/css") == 0) &&
			dom_node_get_text_content(s->node, &text) ==
					DOM_NO_ERR) {
		/* An empty one has a sheet too, for script to fill */
		const char *data = text != NULL ? dom_string_data(text) : "";

		if (strcasestr(data, "@import") != NULL) {
			hlcache_handle *sheet = NULL;

			html_stylesheet_from_text(c, text, &sheet);
			s->sheet = sheet;
		} else {
			s->own = nscss_create_sheet(data, strlen(data),
					nsurl_access(c->base_url),
					c->quirks !=
					DOM_DOCUMENT_QUIRKS_MODE_NONE);
			if (s->own != NULL)
				html_css_fetch_font_faces(c, c->base_url,
						s->own);
		}
		if (text != NULL)
			dom_string_unref(text);
	}
	free(type);

	html_sheet_changed(c, s->root, html_css_sheet(&before),
			html_css_sheet(s));
	release_sheet(c, &before);
}


/* exported function documented in html/css.h */
void html_css_read_styles(html_content *c)
{
	unsigned int i;

	for (i = STYLESHEET_START; i < c->stylesheet_count; i++) {
		if (c->stylesheets[i].modified)
			read_style(c, &c->stylesheets[i]);
	}
}


/** Read the changed style elements (scheduled callback) */
static void html_css_process_modified_styles(void *pw)
{
	html_content *c = pw;

	html_css_read_styles(c);

	if (c->converting == false && html_can_begin_conversion(c))
		html_begin_conversion(c);
}


/* exported function documented in html/css.h */
bool html_css_update_style(html_content *c, dom_node *style)
{
	struct html_stylesheet *s = sheet_of_node(c, style);

	if (s == NULL)
		s = add_sheet(c, style);
	if (s == NULL)
		return false;

	s->modified = true;

	/* Its text may arrive in pieces; html_css_read_styles() is for what
	 * cannot wait */
	guit->misc->schedule(0, html_css_process_modified_styles, c);

	return true;
}


/** Take a stylesheet out of the document */
static void remove_sheet(html_content *c, unsigned int i)
{
	struct html_stylesheet gone = c->stylesheets[i];

	c->stylesheet_count--;
	memmove(&c->stylesheets[i], &c->stylesheets[i + 1],
			(c->stylesheet_count - i) * sizeof(gone));

	html_sheet_changed(c, gone.root, gone.disabled ? NULL :
			html_css_sheet(&gone), NULL);
	release_sheet(c, &gone);
	dom_node_unref(gone.node);

	/* The conversion may have waited for it */
	guit->misc->schedule(0, html_css_process_modified_styles, c);
}


/* exported function documented in html/css.h */
void html_css_node_removed(html_content *c, dom_node *node)
{
	dom_node *n;

	/* Most of what goes has no sheet in it, and pages can have thousands,
	 * one in each shadow root */
	for (n = node; n != NULL; n = dom_node_next_included(n, node)) {
		struct html_stylesheet *s;
		dom_html_element_type type;
		dom_node_type kind;

		if (dom_node_get_node_type(n, &kind) != DOM_NO_ERR ||
				kind != DOM_ELEMENT_NODE ||
				dom_html_element_get_tag_type(n, &type) !=
				DOM_NO_ERR ||
				(type != DOM_HTML_ELEMENT_TYPE_STYLE &&
				type != DOM_HTML_ELEMENT_TYPE_LINK))
			continue;
		s = sheet_of_node(c, n);
		if (s != NULL)
			remove_sheet(c, s - c->stylesheets);
	}
}


/* exported function documented in html/css.h */
void html_css_set_disabled(html_content *c, struct html_stylesheet *s,
		bool disabled)
{
	css_stylesheet *sheet = html_css_sheet(s);

	if (s->disabled == disabled)
		return;
	s->disabled = disabled;
	html_sheet_changed(c, s->root, disabled ? sheet : NULL,
			disabled ? NULL : sheet);
}


/* exported function documented in html/css.h */
bool html_css_process_link(html_content *htmlc, dom_node *node)
{
	struct html_stylesheet *s = sheet_of_node(htmlc, node);
	char *rel = attribute_text(node, corestring_dom_rel);
	char *type = attribute_text(node, corestring_dom_type);
	char *media = attribute_text(node, corestring_dom_media);
	char *href = attribute_text(node, corestring_dom_href);
	hlcache_child_context child;
	hlcache_handle *sheet = NULL;
	nsurl *joined = NULL;
	nserror error = NSERROR_OK;
	bool is_sheet, hint;

	/* rel=<space separated list, including 'stylesheet'>; a sheet for
	 * other media is not worth waiting for */
	is_sheet = rel != NULL && href != NULL &&
			strcasestr(rel, "stylesheet") != NULL &&
			strcasestr(rel, "alternate") == NULL &&
			nsoption_bool(author_level_css) &&
			(type == NULL || type[0] == '\0' ||
					strcasecmp(type, "text/css") == 0);
	/* What it names is fetched once it is used */
	hint = is_sheet == false && rel != NULL && href != NULL &&
			href[0] != '\0' && (strcasestr(rel, "preload") !=
			NULL || strcasestr(rel, "prefetch") != NULL) &&
			strcasestr(rel, "dns-") == NULL;
	if (is_sheet && media != NULL && html_media_matches(htmlc, media,
			strlen(media)) == false) {
		is_sheet = false;
		hint = true;
	}
	if (is_sheet)
		error = nsurl_join(htmlc->base_url, href, &joined);
	if (hint) {
		dom_string *address = NULL;

		if (dom_element_get_attribute(node, corestring_dom_href,
				&address) == DOM_NO_ERR && address != NULL) {
			tell_link(htmlc, node, true, address);
			dom_string_unref(address);
		}
	}
	free(rel);
	free(type);
	free(href);

	if (s != NULL && joined != NULL && s->sheet != NULL && nsurl_compare(
			hlcache_handle_get_url(s->sheet), joined,
			NSURL_COMPLETE)) {
		/* Something else about it changed */
		nsurl_unref(joined);
		free(media);
		return true;
	}
	if (s != NULL)
		remove_sheet(htmlc, s - htmlc->stylesheets);
	if (joined == NULL) {
		free(media);
		return error == NSERROR_OK;
	}

	NSLOG(netsurf, INFO, "linked stylesheet '%s'", nsurl_access(joined));

	s = add_sheet(htmlc, node);
	if (s == NULL) {
		nsurl_unref(joined);
		free(media);
		return false;
	}
	s->media = media;

	/* start fetch */
	child.charset = htmlc->encoding;
	child.quirks = htmlc->base.quirks;

	error = hlcache_handle_retrieve(joined, 0,
			content_get_url(&htmlc->base),
			NULL, html_convert_css_callback,
			htmlc, &child, CONTENT_CSS, &sheet);
	nsurl_unref(joined);
	if (error != NSERROR_OK) {
		remove_sheet(htmlc, s - htmlc->stylesheets);
		content_broadcast_error(&htmlc->base, error, NULL);
		return false;
	}
	s->sheet = sheet;

	htmlc->base.active++;
	NSLOG(netsurf, INFO, "%d fetches active", htmlc->base.active);

	return true;
}


/* exported interface documented in html/html.h */
struct html_stylesheet *html_get_stylesheets(hlcache_handle *h, unsigned int *n)
{
	html_content *c = (html_content *) hlcache_handle_get_content(h);

	assert(c != NULL);
	assert(n != NULL);

	*n = c->stylesheet_count;

	return c->stylesheets;
}


/* exported function documented in html/css.h */
bool html_css_saw_insecure_stylesheets(html_content *html)
{
	struct html_stylesheet *s;
	unsigned int i;

	for (i = 0, s = html->stylesheets; i < html->stylesheet_count;
	     i++, s++) {
		if (s->sheet != NULL) {
			if (content_saw_insecure_objects(s->sheet)) {
				return true;
			}
		}
	}

	return false;
}


/* exported function documented in html/css.h */
nserror html_css_free_stylesheets(html_content *html)
{
	unsigned int i;

	guit->misc->schedule(-1, html_css_process_modified_styles, html);
	guit->misc->schedule(-1, tell_links, html);
	while (html->link_events != NULL) {
		struct html_link_event *e = html->link_events;

		html->link_events = e->next;
		free_link_event(e);
	}

	for (i = 0; i != html->stylesheet_count; i++) {
		if (html->stylesheets[i].sheet != NULL) {
			hlcache_handle_release(html->stylesheets[i].sheet);
		}
		if (html->stylesheets[i].own != NULL)
			css_stylesheet_destroy(html->stylesheets[i].own);
		free(html->stylesheets[i].media);
		if (html->stylesheets[i].node != NULL) {
			dom_node_unref(html->stylesheets[i].node);
		}
	}
	free(html->stylesheets);

	return NSERROR_OK;
}


/* exported function documented in html/css.h */
nserror html_css_quirks_stylesheets(html_content *c)
{
	nserror ns_error = NSERROR_OK;
	hlcache_child_context child;

	assert(c->stylesheets != NULL);

	if (c->quirks == DOM_DOCUMENT_QUIRKS_MODE_FULL) {
		child.charset = c->encoding;
		child.quirks = c->base.quirks;

		ns_error = hlcache_handle_retrieve(html_quirks_stylesheet_url,
				0, content_get_url(&c->base), NULL,
				html_convert_css_callback, c, &child,
				CONTENT_CSS,
				&c->stylesheets[STYLESHEET_QUIRKS].sheet);
		if (ns_error != NSERROR_OK) {
			return ns_error;
		}

		c->base.active++;
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);
	}

	return ns_error;
}


/* exported function documented in html/css.h */
nserror html_css_new_stylesheets(html_content *c)
{
	nserror ns_error;
	hlcache_child_context child;

	if (c->stylesheets != NULL) {
		return NSERROR_OK; /* already initialised */
	}

	/* stylesheet 0 is the base style sheet,
	 * stylesheet 1 is the quirks mode style sheet,
	 * stylesheet 2 is the adblocking stylesheet,
	 * stylesheet 3 is the user stylesheet */
	c->stylesheets = calloc(STYLESHEET_START,
			sizeof(struct html_stylesheet));
	if (c->stylesheets == NULL) {
		return NSERROR_NOMEM;
	}

	c->stylesheets[STYLESHEET_BASE].sheet = NULL;
	c->stylesheets[STYLESHEET_QUIRKS].sheet = NULL;
	c->stylesheets[STYLESHEET_ADBLOCK].sheet = NULL;
	c->stylesheets[STYLESHEET_USER].sheet = NULL;
	c->stylesheet_count = STYLESHEET_START;

	child.charset = c->encoding;
	child.quirks = c->base.quirks;

	ns_error = hlcache_handle_retrieve(html_default_stylesheet_url, 0,
			content_get_url(&c->base), NULL,
			html_convert_css_callback, c, &child, CONTENT_CSS,
			&c->stylesheets[STYLESHEET_BASE].sheet);
	if (ns_error != NSERROR_OK) {
		return ns_error;
	}

	c->base.active++;
	NSLOG(netsurf, INFO, "%d fetches active", c->base.active);


	if (nsoption_bool(block_advertisements)) {
		ns_error = hlcache_handle_retrieve(html_adblock_stylesheet_url,
				0, content_get_url(&c->base), NULL,
				html_convert_css_callback,
				c, &child, CONTENT_CSS,
				&c->stylesheets[STYLESHEET_ADBLOCK].sheet);
		if (ns_error != NSERROR_OK) {
			return ns_error;
		}

		c->base.active++;
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);

	}

	ns_error = hlcache_handle_retrieve(html_user_stylesheet_url, 0,
			content_get_url(&c->base), NULL,
			html_convert_css_callback, c, &child, CONTENT_CSS,
			&c->stylesheets[STYLESHEET_USER].sheet);
	if (ns_error != NSERROR_OK) {
		return ns_error;
	}

	c->base.active++;
	NSLOG(netsurf, INFO, "%d fetches active", c->base.active);

	return ns_error;
}


/* exported function documented in html/css.h */
nserror
html_css_new_selection_context(html_content *c, struct dom_shadow_root *root,
		css_select_ctx **ret_select_ctx)
{
	uint32_t i;
	css_error css_ret;
	css_select_ctx *select_ctx;

	/* check that the base stylesheet loaded; layout fails without it */
	if (c->stylesheets == NULL ||
			c->stylesheets[STYLESHEET_BASE].sheet == NULL ||
			content_get_status(c->stylesheets[STYLESHEET_BASE].
					sheet) != CONTENT_STATUS_DONE) {
		return NSERROR_CSS_BASE;
	}

	/* Create selection context */
	css_ret = css_select_ctx_create(&select_ctx);
	if (css_ret != CSS_OK) {
		return css_error_to_nserror(css_ret);
	}

	/* Add sheets to it */
	for (i = STYLESHEET_BASE; i != c->stylesheet_count; i++) {
		const struct html_stylesheet *hsheet = &c->stylesheets[i];
		css_stylesheet *sheet = NULL;
		css_origin origin = CSS_ORIGIN_AUTHOR;

		/* The sheets of a tree are for that tree (CSS Scoping 3) */
		if (hsheet->disabled || (i >= STYLESHEET_START &&
				hsheet->root != root))
			continue;

		if (i < STYLESHEET_USER) {
			origin = CSS_ORIGIN_UA;
		} else if (i < STYLESHEET_START) {
			origin = CSS_ORIGIN_USER;
		}

		sheet = html_css_sheet(hsheet);

		if (sheet != NULL) {
			css_ret = css_select_ctx_append_sheet(select_ctx,
							      sheet,
							      origin,
							      hsheet->media != NULL ?
							      hsheet->media :
							      "screen");
			if (css_ret != CSS_OK) {
				css_select_ctx_destroy(select_ctx);
				return css_error_to_nserror(css_ret);
			}
		}
	}

	/* return new selection context to caller */
	*ret_select_ctx = select_ctx;
	return NSERROR_OK;
}


/* exported function documented in html/css.h */
nserror html_css_init(void)
{
	nserror error;

	error = html_css_fetcher_register();
	if (error != NSERROR_OK)
		return error;

	error = nsurl_create("resource:default.css",
			&html_default_stylesheet_url);
	if (error != NSERROR_OK)
		return error;

	error = nsurl_create("resource:adblock.css",
			&html_adblock_stylesheet_url);
	if (error != NSERROR_OK)
		return error;

	error = nsurl_create("resource:quirks.css",
			&html_quirks_stylesheet_url);
	if (error != NSERROR_OK)
		return error;

	error = nsurl_create("resource:user.css",
			&html_user_stylesheet_url);

	return error;
}


/* exported function documented in html/css.h */
void html_css_fini(void)
{
	if (html_user_stylesheet_url != NULL) {
		nsurl_unref(html_user_stylesheet_url);
		html_user_stylesheet_url = NULL;
	}

	if (html_quirks_stylesheet_url != NULL) {
		nsurl_unref(html_quirks_stylesheet_url);
		html_quirks_stylesheet_url = NULL;
	}

	if (html_adblock_stylesheet_url != NULL) {
		nsurl_unref(html_adblock_stylesheet_url);
		html_adblock_stylesheet_url = NULL;
	}

	if (html_default_stylesheet_url != NULL) {
		nsurl_unref(html_default_stylesheet_url);
		html_default_stylesheet_url = NULL;
	}
}


/* exported function documented in html/css.h */
void html_css_free_font_fetches(html_content *html)
{
	while (html->font_fetch_count > 0) {
		struct html_font_fetch *f;

		f = html->font_fetches[--html->font_fetch_count];
		/* it frees the fetch, which says no more */
		fetch_abort(f->fetch);
		html_font_fetch_free(f);
	}
	free(html->font_fetches);
	html->font_fetches = NULL;
}
