/*
 * Copyright 2012 Vincent Sanders <vince@netsurf-browser.org>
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
 * implementation of content handling for text/html scripts.
 */

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>

#include "utils/config.h"
#include "utils/corestrings.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "netsurf/content.h"
#include "javascript/js.h"
#include "content/content_protected.h"
#include "content/llcache.h"
#include "content/content_factory.h"
#include "content/fetch.h"
#include "content/hlcache.h"

#include "html/html.h"
#include "html/private.h"
#include "html/dom_event.h"
#include "desktop/gui_internal.h"
#include "netsurf/misc.h"

typedef bool (script_handler_t)(struct jsthread *jsthread, const uint8_t *data, size_t size, const char *name);


static script_handler_t *select_script_handler(content_type ctype)
{
	if (ctype == CONTENT_JS) {
		return js_exec;
	}
	return NULL;
}


/** Run the text of a script element, which is then document.currentScript */
static void html_script_run(html_content *c, dom_node *node,
		script_handler_t *handler, const uint8_t *data, size_t size,
		const char *name)
{
	dom_node *outer = c->current_script;

	if (node != NULL)
		dom_node_ref(node); /* the script may take it away */
	c->current_script = node;
	handler(c->jsthread, data, size, name);
	c->current_script = outer;
	if (node != NULL)
		dom_node_unref(node);
}

/**
 * Fire load or error at the element of a script
 *
 * Handlers may add scripts, which moves the array the script is in.
 */
static void html_script_done(html_content *c, dom_node *node, dom_string *type)
{
	if (node == NULL || c->jsthread == NULL)
		return;

	dom_node_ref(node);
	fire_generic_dom_event(type, node, false, false);
	dom_node_unref(node);
}


/** Run a module script whose graph has come (HTML 8.1.4.6) */
static void html_script_run_module(html_content *c, unsigned int i)
{
	struct html_script *s = &c->scripts[i];
	dom_node *outer = c->current_script;
	bool external = s->external;

	s->already_started = true;
	c->writes_ignored++;
	/* document.currentScript is null while a module runs */
	c->current_script = NULL;
	js_module_run(c->jsthread, s->module_id);
	c->current_script = outer;
	c->writes_ignored--;
	if (external)
		html_script_done(c, c->scripts[i].node, corestring_dom_load);
}

/**
 * Run a script that was fetched, if it is one that can run
 *
 * The script may add others, which moves the array they are in.
 */
static void html_script_run_fetched(html_content *c, unsigned int i)
{
	struct html_script *s = &c->scripts[i];
	hlcache_handle *handle = s->data.handle;
	const struct llcache_handle *fetched;
	script_handler_t *script_handler;
	const uint8_t *data;
	size_t size;

	if (s->module != HTML_MODULE_NONE) {
		html_script_run_module(c, i);
		return;
	}
	script_handler = select_script_handler(content_get_type(handle));
	s->already_started = true;
	if (script_handler == NULL)
		return; /* unsupported type */

	/* It, and its load event, may ask for it anew */
	fetched = content_get_llcache_handle(hlcache_handle_get_content(handle));
	if (fetched != NULL)
		llcache_handle_heard(fetched);
	data = content_get_source_data(handle, &size);
	c->writes_ignored++;
	html_script_run(c, s->node, script_handler, data, size,
			nsurl_access(hlcache_handle_get_url(handle)));
	c->writes_ignored--;
	html_script_done(c, c->scripts[i].node, corestring_dom_load);
}

/** Whether a script that has no async attribute runs in its turn: script added
 * it, after it said async = false */
static bool html_script_is_ordered(dom_html_script_element_flags flags)
{
	return (flags & (DOM_HTML_SCRIPT_ELEMENT_FLAG_PARSER_INSERTED |
			DOM_HTML_SCRIPT_ELEMENT_FLAG_NON_BLOCKING)) == 0;
}

/** Whether a script waits to run, or to be fetched first */
static bool html_script_is_left(const struct html_script *s)
{
	if (s->already_started)
		return false;
	if (s->module != HTML_MODULE_NONE)
		return s->module != HTML_MODULE_FAILED;
	/* While its answer has not begun it has no content, whose status would
	 * be that of an error */
	return s->data.handle != NULL && (hlcache_handle_get_content(
			s->data.handle) == NULL || content_get_status(
			s->data.handle) != CONTENT_STATUS_ERROR);
}

/** Whether a script has all it needs to run: its text, or a module script
 * its whole graph */
static bool html_script_is_fetched(const struct html_script *s)
{
	if (s->module != HTML_MODULE_NONE)
		return s->module == HTML_MODULE_READY;
	return s->data.handle != NULL && content_get_status(s->data.handle) ==
			CONTENT_STATUS_DONE;
}

/** Whether an async script has something to do now: it runs, or, if others
 * wait for it, tells that it failed */
static bool html_script_async_is_due(const html_content *c)
{
	unsigned int i;

	for (i = 0; i != c->scripts_count; i++) {
		const struct html_script *s = &c->scripts[i];

		if (s->type != HTML_SCRIPT_ASYNC || s->already_started)
			continue;
		if (html_script_is_left(s) ? html_script_is_fetched(s) :
				s->ordered)
			return true;
	}
	return false;
}

/* exported internal interface documented in html/private.h */
nserror html_script_exec(html_content *c)
{
	unsigned int i;
	bool have_run_something = false;
	bool held = false;	/* an ordered one is still being fetched */

	if (c->jsthread == NULL) {
		return NSERROR_BAD_PARAMETER;
	}

	/* One that is there at once, as on a second visit, could keep the page
	 * blank for as long as it runs */
	if (c->deferred_started == false) {
		c->async_held = html_script_async_is_due(c);
		return NSERROR_OK;
	}

	for (i = 0; i != c->scripts_count; i++) {
		struct html_script *s = &c->scripts[i];

		if (s->type != HTML_SCRIPT_ASYNC || s->already_started ||
				(s->ordered && held))
			continue;
		if (html_script_is_left(s) == false) {
			if (s->ordered) {
				s->already_started = true;
				html_script_done(c, s->node,
						corestring_dom_error);
			}
		} else if (html_script_is_fetched(s)) {
			html_script_run_fetched(c, i);
			have_run_something = true;
		} else if (s->ordered) {
			held = true;
		}
	}

	if (have_run_something) {
		return html_proceed_to_done(c);
	}

	return NSERROR_OK;
}

/** The first deferred script that is left, or NULL */
static struct html_script *html_script_next_deferred(const html_content *c)
{
	unsigned int i;

	for (i = 0; i != c->scripts_count; i++) {
		if (c->scripts[i].type == HTML_SCRIPT_DEFER &&
				html_script_is_left(&c->scripts[i]))
			return &c->scripts[i];
	}
	return NULL;
}

/* exported internal interface documented in html/private.h */
bool html_script_has_deferred(const html_content *c)
{
	return c->jsthread != NULL && html_script_next_deferred(c) != NULL;
}

/** Run the next deferred script (scheduled callback) */
static void html_script_run_deferred(void *pw)
{
	html_content *c = pw;
	struct html_script *s = html_script_next_deferred(c);

	if (c->aborted || c->has_deferred == false)
		return;
	if (s == NULL) {
		html_deferred_done(c);
		return;
	}
	if (html_script_is_fetched(s) == false)
		return;	/* to come back when it is */

	/* Before it runs: what it changes is then laid out after those that
	 * follow, not after each */
	guit->misc->schedule(0, html_script_run_deferred, c);
	html_script_run_fetched(c, s - c->scripts);
}

/** Run the async scripts that waited for the page (scheduled callback) */
static void html_script_run_held(void *pw)
{
	html_content *c = pw;

	c->async_held = false;
	if (c->aborted)
		return;
	html_script_exec(c);
	html_proceed_to_done(c);
	html_fire_load_soon(c);
}

/* exported internal interface documented in html/private.h */
void html_script_start_deferred(html_content *c)
{
	if (c->deferred_started)
		return;
	c->deferred_started = true;
	if (c->async_held)
		guit->misc->schedule(0, html_script_run_held, c);
	if (c->has_deferred)
		guit->misc->schedule(0, html_script_run_deferred, c);
}

/* exported internal interface documented in html/private.h */
unsigned int html_script_count_late(const html_content *c)
{
	unsigned int i, count = 0;

	for (i = 0; i < c->scripts_count; i++) {
		const struct html_script *s = &c->scripts[i];

		if ((s->type == HTML_SCRIPT_ASYNC ||
				s->type == HTML_SCRIPT_DEFER) &&
				html_script_is_left(s) &&
				html_script_is_fetched(s) == false)
			count++;
	}
	return count;
}

/* exported internal interface documented in html/private.h */
void html_script_abort_modules(html_content *c)
{
	unsigned int i;

	for (i = 0; i < c->scripts_count; i++) {
		if (c->scripts[i].module == HTML_MODULE_LOADING) {
			c->scripts[i].module = HTML_MODULE_FAILED;
			html_fetch_ended(c);
		}
	}
}

/* create new html script entry */
static struct html_script *
html_process_new_script(html_content *c,
			dom_string *mimetype,
			enum html_script_type type)
{
	struct html_script *nscript;
	/* add space for new script entry */
	nscript = realloc(c->scripts,
			  sizeof(struct html_script) * (c->scripts_count + 1));
	if (nscript == NULL) {
		return NULL;
	}

	c->scripts = nscript;

	/* increment script entry count */
	nscript = &c->scripts[c->scripts_count];
	c->scripts_count++;

	nscript->node = NULL;
	nscript->already_started = false;
	nscript->parser_inserted = false;
	nscript->ordered = false;
	nscript->ready_exec = false;
	nscript->async = false;
	nscript->defer = false;
	nscript->module = HTML_MODULE_NONE;
	nscript->module_id = 0;
	nscript->external = false;

	nscript->type = type;

	nscript->mimetype = dom_string_ref(mimetype); /* reference mimetype */

	return nscript;
}

/** An async script came or failed: what may happen now */
static void html_script_async_settled(html_content *parent)
{
	/* if there are no active fetches remaining begin post parse
	 * conversion
	 */
	if (parent->converting == false &&
			html_can_begin_conversion(parent)) {
		html_begin_conversion(parent);
	}

	/* if we have already started converting though, then we can handle the
	 * scripts as they come in.
	 */
	else if (parent->conversion_begun) {
		html_script_exec(parent);
		html_proceed_to_done(parent);
	}
	html_fire_load_soon(parent);
}

/** A deferred script came or failed: what may happen now */
static void html_script_defer_settled(html_content *parent)
{
	if (parent->converting == false &&
			html_can_begin_conversion(parent)) {
		html_begin_conversion(parent);
	} else if (parent->deferred_started) {
		guit->misc->schedule(0, html_script_run_deferred, parent);
	}
}

/** A module script's graph came, or some of it failed (js_module_fetch) */
static void html_script_module_settled(void *pw, unsigned int index, bool ok)
{
	html_content *c = pw;
	struct html_script *s;

	if (index >= c->scripts_count ||
			c->scripts[index].module != HTML_MODULE_LOADING)
		return;
	s = &c->scripts[index];
	s->module = ok ? HTML_MODULE_READY : HTML_MODULE_FAILED;
	html_fetch_ended(c);
	NSLOG(netsurf, INFO, "module script %u %s, %d fetches active", index,
			ok ? "came" : "failed", c->base.active);
	if (!ok && s->ordered == false)
		html_script_done(c, s->node, corestring_dom_error);
	/* its error handler may have added scripts, which moves them */
	if (c->scripts[index].type == HTML_SCRIPT_ASYNC)
		html_script_async_settled(c);
	else
		html_script_defer_settled(c);
}

/**
 * Callback for asyncronous scripts
 */
static nserror
convert_script_async_cb(hlcache_handle *script,
			  const hlcache_event *event,
			  void *pw)
{
	html_content *parent = pw;
	unsigned int i;
	struct html_script *s;

	/* Find script */
	for (i = 0, s = parent->scripts; i != parent->scripts_count; i++, s++) {
		if (s->type == HTML_SCRIPT_ASYNC && s->data.handle == script)
			break;
	}

	if (i == parent->scripts_count) {
		NSLOG(netsurf, WARNING,
		      "Async script callback for unknown handle %p", script);
		return NSERROR_OK;
	}

	switch (event->type) {
	case CONTENT_MSG_LOADING:
		break;

	case CONTENT_MSG_READY:
		break;

	case CONTENT_MSG_DONE:
		NSLOG(netsurf, INFO, "script %d done '%s'", i,
		      nsurl_access(hlcache_handle_get_url(script)));
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);

		break;

	case CONTENT_MSG_ERROR:
		NSLOG(netsurf, INFO, "script %s failed: %s",
		      nsurl_access(hlcache_handle_get_url(script)),
		      event->data.errordata.errormsg);

		hlcache_handle_release(script);
		s->data.handle = NULL;
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);
		if (s->ordered == false)
			html_script_done(parent, s->node, corestring_dom_error);

		break;

	default:
		break;
	}

	html_script_async_settled(parent);
	return NSERROR_OK;
}

/**
 * Callback for defer scripts
 */
static nserror
convert_script_defer_cb(hlcache_handle *script,
			  const hlcache_event *event,
			  void *pw)
{
	html_content *parent = pw;
	unsigned int i;
	struct html_script *s;

	/* Find script */
	for (i = 0, s = parent->scripts; i != parent->scripts_count; i++, s++) {
		if (s->type == HTML_SCRIPT_DEFER && s->data.handle == script)
			break;
	}

	if (i == parent->scripts_count) {
		NSLOG(netsurf, WARNING,
		      "Defer script callback for unknown handle %p", script);
		return NSERROR_OK;
	}

	switch (event->type) {

	case CONTENT_MSG_DONE:
		NSLOG(netsurf, INFO, "script %d done '%s'", i,
		      nsurl_access(hlcache_handle_get_url(script)));
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);

		break;

	case CONTENT_MSG_ERROR:
		NSLOG(netsurf, INFO, "script %s failed: %s",
		      nsurl_access(hlcache_handle_get_url(script)),
		      event->data.errordata.errormsg);

		hlcache_handle_release(script);
		s->data.handle = NULL;
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);
		html_script_done(parent, s->node, corestring_dom_error);

		break;

	default:
		break;
	}

	html_script_defer_settled(parent);
	return NSERROR_OK;
}

/**
 * Callback for syncronous scripts
 */
static nserror
convert_script_sync_cb(hlcache_handle *script,
			  const hlcache_event *event,
			  void *pw)
{
	html_content *parent = pw;
	unsigned int i;
	struct html_script *s;
	script_handler_t *script_handler;
	dom_hubbub_error err;
	unsigned int active_sync_scripts = 0;

	/* Count sync scripts which have yet to complete (other than us) */
	for (i = 0, s = parent->scripts; i != parent->scripts_count; i++, s++) {
		if (s->type == HTML_SCRIPT_SYNC &&
		    s->data.handle != script && s->already_started == false) {
			active_sync_scripts++;
		}
	}

	/* Find script */
	for (i = 0, s = parent->scripts; i != parent->scripts_count; i++, s++) {
		if (s->type == HTML_SCRIPT_SYNC && s->data.handle == script)
			break;
	}

	if (i == parent->scripts_count) {
		NSLOG(netsurf, WARNING,
		      "Sync script callback for unknown handle %p", script);
		return NSERROR_OK;
	}

	switch (event->type) {
	case CONTENT_MSG_DONE:
		NSLOG(netsurf, INFO, "script %d done '%s'", i,
		      nsurl_access(hlcache_handle_get_url(script)));
		html_fetch_ended(parent);
		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);

		s->already_started = true;

		/* attempt to execute script */
		script_handler = select_script_handler(content_get_type(s->data.handle));
		if (script_handler != NULL && parent->jsthread != NULL) {
			/* script has a handler */
			const uint8_t *data;
			size_t size;
			data = content_get_source_data(s->data.handle, &size );
			html_script_run(parent, s->node, script_handler,
				       data, size,
				       nsurl_access(hlcache_handle_get_url(s->data.handle)));
			html_script_done(parent, parent->scripts[i].node,
					corestring_dom_load);
		}

		/* continue parse */
		if (parent->parser != NULL && active_sync_scripts == 0) {
			err = dom_hubbub_parser_pause(parent->parser, false);
			if (err != DOM_HUBBUB_OK) {
				NSLOG(netsurf, INFO, "unpause returned 0x%x", err);
			}
		}

		break;

	case CONTENT_MSG_ERROR:
		NSLOG(netsurf, INFO, "script %s failed: %s",
		      nsurl_access(hlcache_handle_get_url(script)),
		      event->data.errordata.errormsg);

		hlcache_handle_release(script);
		s->data.handle = NULL;
		html_fetch_ended(parent);

		NSLOG(netsurf, INFO, "%d fetches active", parent->base.active);

		s->already_started = true;

		/* continue parse */
		if (parent->parser != NULL && active_sync_scripts == 0) {
			err = dom_hubbub_parser_pause(parent->parser, false);
			if (err != DOM_HUBBUB_OK) {
				NSLOG(netsurf, INFO, "unpause returned 0x%x", err);
			}
		}

		break;

	default:
		break;
	}

	/* if there are no active fetches remaining begin post parse
	 * conversion
	 */
	if (html_can_begin_conversion(parent)) {
		html_begin_conversion(parent);
	}

	return NSERROR_OK;
}

/**
 * process a script with a src tag
 */
static dom_hubbub_error
exec_src_script(html_content *c,
		dom_node *node,
		dom_string *mimetype,
		dom_string *src)
{
	nserror ns_error;
	nsurl *joined;
	hlcache_child_context child;
	struct html_script *nscript;
	bool async;
	bool defer;
	bool ordered = false;
	enum html_script_type script_type;
	dom_html_script_element_flags flags = 0;
	hlcache_handle_callback script_cb;
	dom_hubbub_error ret = DOM_HUBBUB_OK;
	dom_exception exc; /* returned by libdom functions */

	/* src url */
	ns_error = nsurl_join(c->base_url, dom_string_data(src), &joined);
	if (ns_error != NSERROR_OK) {
		content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
		return DOM_HUBBUB_NOMEM;
	}

	NSLOG(netsurf, INFO, "script %i '%s'", c->scripts_count,
	      nsurl_access(joined));

	/* there are three ways to process the script tag at this point:
	 *
	 * Syncronously  pause the parent parse and continue after
	 *                 the script has downloaded and executed. (default)
	 * Async         Start the script downloading and execute it when it
	 *                 becomes available.
	 * Defered       Start the script downloading and execute it when
	 *                 the page has completed parsing, may be set along
	 *                 with async where it is ignored.
	 */

	/* we interpret the presence of the async and defer attribute
	 * as true and ignore its value, technically only the empty
	 * value or the attribute name itself are valid. However
	 * various browsers interpret this in various ways the most
	 * compatible approach is to be liberal and accept any
	 * value. Note setting the values to "false" still makes them true!
	 */
	exc = dom_element_has_attribute(node, corestring_dom_async, &async);
	if (exc != DOM_NO_ERR) {
		return DOM_HUBBUB_OK; /* dom error */
	}

	dom_html_script_element_get_flags((dom_html_script_element *) node,
			&flags);
	if (c->parse_completed || (flags &
			DOM_HTML_SCRIPT_ELEMENT_FLAG_PARSER_INSERTED) == 0) {
		/* After parse completed, all scripts are essentially async,
		 * and those that script inserted always are, though in
		 * order if it says so */
		ordered = async == false && html_script_is_ordered(flags);
		async = true;
		defer = false;
	}

	if (async) {
		/* asyncronous script */
		script_type = HTML_SCRIPT_ASYNC;
		script_cb = convert_script_async_cb;

	} else {
		exc = dom_element_has_attribute(node,
						corestring_dom_defer, &defer);
		if (exc != DOM_NO_ERR) {
			return DOM_HUBBUB_OK; /* dom error */
		}

		if (defer) {
			/* defered script */
			script_type = HTML_SCRIPT_DEFER;
			script_cb = convert_script_defer_cb;
		} else {
			/* syncronous script */
			script_type = HTML_SCRIPT_SYNC;
			script_cb = convert_script_sync_cb;
		}
	}

	nscript = html_process_new_script(c, mimetype, script_type);
	if (nscript == NULL) {
		nsurl_unref(joined);
		content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
		return DOM_HUBBUB_NOMEM;
	}

	nscript->node = dom_node_ref(node);
	nscript->ordered = ordered;

	/* set up child fetch encoding and quirks */
	child.charset = c->encoding;
	child.quirks = c->base.quirks;

	ns_error = hlcache_handle_retrieve(joined,
					   0,
					   content_get_url(&c->base),
					   NULL,
					   script_cb,
					   c,
					   &child,
					   CONTENT_SCRIPT,
					   &nscript->data.handle);


	nsurl_unref(joined);

	if (ns_error != NSERROR_OK) {
		/* @todo Deal with fetch error better. currently assume
		 * fetch never became active
		 */
		/* mark duff script fetch as already started */
		nscript->already_started = true;
		NSLOG(netsurf, INFO, "Fetch failed with error %d", ns_error);
	} else {
		/* update base content active fetch count */
		c->base.active++;
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);

		switch (script_type) {
		case HTML_SCRIPT_SYNC:
			ret =  DOM_HUBBUB_HUBBUB_ERR | HUBBUB_PAUSED;
			break;

		case HTML_SCRIPT_ASYNC:
			break;

		case HTML_SCRIPT_DEFER:
			break;

		default:
			assert(0);
		}
	}

	return ret;
}

static dom_hubbub_error
exec_inline_script(html_content *c, dom_node *node, dom_string *mimetype)
{
	dom_string *script;
	dom_exception exc; /* returned by libdom functions */
	struct lwc_string_s *lwcmimetype;
	script_handler_t *script_handler;
	struct html_script *nscript;

	/* does not appear to be a src so script is inline content */
	exc = dom_node_get_text_content(node, &script);
	if ((exc != DOM_NO_ERR) || (script == NULL)) {
		return DOM_HUBBUB_OK; /* no contents, skip */
	}

	nscript = html_process_new_script(c, mimetype, HTML_SCRIPT_INLINE);
	if (nscript == NULL) {
		dom_string_unref(script);

		content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
		return DOM_HUBBUB_NOMEM;

	}

	nscript->data.string = script;
	nscript->already_started = true;

	/* ensure script handler for content type */
	exc = dom_string_intern(mimetype, &lwcmimetype);
	if (exc != DOM_NO_ERR) {
		return DOM_HUBBUB_DOM;
	}

	script_handler = select_script_handler(content_factory_type_from_mime_type(lwcmimetype));
	lwc_string_unref(lwcmimetype);

	if (script_handler != NULL) {
		html_script_run(c, node, script_handler,
			       (const uint8_t *)dom_string_data(script),
			       dom_string_byte_length(script),
			       "?inline script?");
	}
	return DOM_HUBBUB_OK;
}


/** What a script element is by its type attribute (HTML 4.12.1.1) */
static bool html_script_type_is(dom_string *type, const char *what)
{
	const char *t = dom_string_data(type);
	size_t len = dom_string_byte_length(type);

	while (len > 0 && strchr(" \t\n\f\r", *t) != NULL) {
		t++;
		len--;
	}
	while (len > 0 && strchr(" \t\n\f\r", t[len - 1]) != NULL)
		len--;
	return len == strlen(what) && strncasecmp(t, what, len) == 0;
}

/** Whether an element has an attribute */
static bool html_script_has_attribute(dom_node *node, const char *name)
{
	dom_string *attr;
	bool has = false;

	if (dom_string_create_interned((const uint8_t *) name, strlen(name),
			&attr) != DOM_NO_ERR)
		return false;
	dom_element_has_attribute(node, attr, &has);
	dom_string_unref(attr);
	return has;
}

/**
 * A module script (HTML 8.1.4.1): fetched with its graph, then run after the
 * parse as a deferred script is, or as soon as it came if async or added by
 * script
 */
static dom_hubbub_error
exec_module_script(html_content *c, dom_node *node, dom_string *mimetype,
		dom_string *src)
{
	dom_html_script_element_flags flags = 0;
	struct html_script *s;
	dom_string *text = NULL;
	nsurl *joined = NULL;
	unsigned int index, id = 0;
	bool async = false, ordered = false, started;

	if (src != NULL) {
		if (nsurl_join(c->base_url, dom_string_data(src), &joined) !=
				NSERROR_OK)
			return DOM_HUBBUB_OK;
	} else if (dom_node_get_text_content(node, &text) != DOM_NO_ERR ||
			text == NULL) {
		return DOM_HUBBUB_OK;
	}

	dom_element_has_attribute(node, corestring_dom_async, &async);
	dom_html_script_element_get_flags((dom_html_script_element *) node,
			&flags);
	if (c->parse_completed ||
			(flags & DOM_HTML_SCRIPT_ELEMENT_FLAG_PARSER_INSERTED) == 0) {
		ordered = async == false && html_script_is_ordered(flags);
		async = true;
	}

	s = html_process_new_script(c, mimetype, async ? HTML_SCRIPT_ASYNC :
			HTML_SCRIPT_DEFER);
	if (s == NULL) {
		if (joined != NULL)
			nsurl_unref(joined);
		if (text != NULL)
			dom_string_unref(text);
		content_broadcast_error(&c->base, NSERROR_NOMEM, NULL);
		return DOM_HUBBUB_NOMEM;
	}
	s->node = dom_node_ref(node);
	s->external = src != NULL;
	s->ordered = ordered;
	s->module = HTML_MODULE_LOADING;
	s->data.handle = NULL;
	index = s - c->scripts;
	NSLOG(netsurf, INFO, "module script %u '%s'", index,
	      joined != NULL ? nsurl_access(joined) : "inline");

	started = js_module_fetch(c->jsthread,
			joined != NULL ? nsurl_access(joined) : NULL,
			text != NULL ? (const uint8_t *) dom_string_data(text) :
			NULL, text != NULL ? dom_string_byte_length(text) : 0,
			html_script_module_settled, c, index, &id);
	/* compiling an inline one may have run an error handler */
	s = &c->scripts[index];
	if (started) {
		s->module_id = id;
		c->base.active++;
	} else {
		s->module = HTML_MODULE_FAILED;
	}
	if (joined != NULL)
		nsurl_unref(joined);
	if (text != NULL)
		dom_string_unref(text);
	return DOM_HUBBUB_OK;
}

/**
 * process script node parser callback
 *
 *
 */
dom_hubbub_error
html_process_script(void *ctx, dom_node *node)
{
	html_content *c = (html_content *)ctx;
	dom_exception exc; /* returned by libdom functions */
	dom_string *src, *mimetype;
	dom_hubbub_error err = DOM_HUBBUB_OK;

	/* ensure javascript context is available */
	/* We should only ever be here if scripting was enabled for this
	 * content so it's correct to make a javascript context if there
	 * isn't one already. */
	if (c->jsthread == NULL) {
		union content_msg_data msg_data;

		msg_data.jsthread = &c->jsthread;
		content_broadcast(&c->base, CONTENT_MSG_GETTHREAD, &msg_data);
		NSLOG(netsurf, INFO, "javascript context %p ", c->jsthread);
		if (c->jsthread == NULL) {
			/* no context and it could not be created, abort */
			return DOM_HUBBUB_OK;
		}
	}

	NSLOG(netsurf, INFO, "content %p parser %p node %p", c, c->parser,
	      node);

	/* What a template holds is not part of the document */
	if (html_node_is_in_document(c, node) == false)
		return DOM_HUBBUB_OK;

	exc = dom_element_get_attribute(node, corestring_dom_type, &mimetype);
	if (exc != DOM_NO_ERR || mimetype == NULL) {
		mimetype = dom_string_ref(corestring_dom_text_javascript);
	}

	exc = dom_element_get_attribute(node, corestring_dom_src, &src);
	if (exc != DOM_NO_ERR)
		src = NULL;
	if (html_script_type_is(mimetype, "module")) {
		err = exec_module_script(c, node, mimetype, src);
	} else if (html_script_type_is(mimetype, "importmap")) {
		dom_string *text = NULL;

		/* an inline one only (HTML 4.12.1: an import map has no src) */
		if (src == NULL && dom_node_get_text_content(node, &text) ==
				DOM_NO_ERR && text != NULL) {
			js_module_import_map(c->jsthread,
					(const uint8_t *) dom_string_data(text),
					dom_string_byte_length(text));
			dom_string_unref(text);
		}
	} else if (html_script_has_attribute(node, "nomodule")) {
		/* a classic script for browsers without modules */
	} else if (src == NULL) {
		err = exec_inline_script(c, node, mimetype);
	} else {
		err = exec_src_script(c, node, mimetype, src);
	}
	if (src != NULL)
		dom_string_unref(src);

	dom_string_unref(mimetype);

	return err;
}

static void html_script_run_inserted_cb(void *pw)
{
	html_content *c = pw;

	/* Those of XML are told of when their start tag is read: the rest may
	 * be yet to come. html_begin_conversion() runs them. */
	if (c->xml && c->parse_completed == false)
		return;
	html_script_run_inserted(c);
}

/* exported internal interface documented in html/private.h */
void html_script_inserted(html_content *c, dom_node *node)
{
	dom_html_script_element_flags flags;
	dom_node **scripts;
	unsigned int i;

	if (c->enable_scripting == false ||
			dom_html_script_element_get_flags(
			(dom_html_script_element *) node, &flags) !=
			DOM_NO_ERR ||
			(flags & (DOM_HTML_SCRIPT_ELEMENT_FLAG_PARSER_INSERTED |
			DOM_HTML_SCRIPT_ELEMENT_FLAG_ALREADY_STARTED)) != 0)
		return;

	for (i = 0; i < c->inserted_scripts_count; i++) {
		if (c->inserted_scripts[i] == node)
			return;
	}

	scripts = realloc(c->inserted_scripts, (c->inserted_scripts_count + 1) *
			sizeof(*scripts));
	if (scripts == NULL)
		return;
	c->inserted_scripts = scripts;
	scripts[c->inserted_scripts_count++] = dom_node_ref(node);
	guit->misc->schedule(0, html_script_run_inserted_cb, c);
}

/** Whether a script element has something to run: src or text */
static bool html_script_has_source(dom_node *node)
{
	dom_string *text = NULL;
	bool has = false;

	if (dom_element_has_attribute(node, corestring_dom_src, &has) ==
			DOM_NO_ERR && has)
		return true;
	if (dom_node_get_text_content(node, &text) == DOM_NO_ERR &&
			text != NULL) {
		has = dom_string_byte_length(text) > 0;
		dom_string_unref(text);
	}
	return has;
}

/* exported internal interface documented in html/private.h */
void html_script_run_inserted(html_content *c)
{
	while (c->inserted_scripts_count > 0) {
		dom_node *node = c->inserted_scripts[0];
		dom_html_script_element_flags flags = 0;

		c->inserted_scripts_count--;
		memmove(c->inserted_scripts, c->inserted_scripts + 1,
				c->inserted_scripts_count *
				sizeof(*c->inserted_scripts));

		/* One taken out again, or still empty, can come back later */
		dom_html_script_element_get_flags(
				(dom_html_script_element *) node, &flags);
		if ((flags & DOM_HTML_SCRIPT_ELEMENT_FLAG_ALREADY_STARTED) ==
				0 && html_node_is_in_document(c, node) &&
				html_script_has_source(node)) {
			dom_html_script_element_set_flags(
				(dom_html_script_element *) node, flags |
				DOM_HTML_SCRIPT_ELEMENT_FLAG_ALREADY_STARTED);
			html_process_script(c, node);
		}
		dom_node_unref(node);
	}
}

/* exported internal interface documented in html/html_internal.h */
bool html_saw_insecure_scripts(html_content *htmlc)
{
	struct html_script *s;
	unsigned int i;

	for (i = 0, s = htmlc->scripts; i != htmlc->scripts_count; i++, s++) {
		if (s->type == HTML_SCRIPT_INLINE) {
			/* Inline scripts are no less secure than their
			 * containing HTML content
			 */
			continue;
		}
		if (s->data.handle == NULL) {
			/* We've not begun loading this? */
			continue;
		}
		if (content_saw_insecure_objects(s->data.handle)) {
			return true;
		}
	}

	return false;
}

/* exported internal interface documented in html/html_internal.h */
nserror html_script_free(html_content *html)
{
	unsigned int i;

	for (i = 0; i != html->scripts_count; i++) {
		if (html->scripts[i].node != NULL) {
			dom_node_unref(html->scripts[i].node);
		}
		if (html->scripts[i].mimetype != NULL) {
			dom_string_unref(html->scripts[i].mimetype);
		}

		switch (html->scripts[i].type) {
		case HTML_SCRIPT_INLINE:
			if (html->scripts[i].data.string != NULL) {
				dom_string_unref(html->scripts[i].data.string);
			}
			break;
		case HTML_SCRIPT_SYNC:
			/* fallthrough */
		case HTML_SCRIPT_ASYNC:
			/* fallthrough */
		case HTML_SCRIPT_DEFER:
			if (html->scripts[i].data.handle != NULL) {
				hlcache_handle_release(html->scripts[i].data.handle);
			}
			break;
		}
	}
	free(html->scripts);

	guit->misc->schedule(-1, html_script_run_inserted_cb, html);
	guit->misc->schedule(-1, html_script_run_deferred, html);
	guit->misc->schedule(-1, html_script_run_held, html);
	for (i = 0; i != html->inserted_scripts_count; i++)
		dom_node_unref(html->inserted_scripts[i]);
	free(html->inserted_scripts);

	return NSERROR_OK;
}
