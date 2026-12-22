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

/** \file
 * Dummy implementation of javascript engine functions.
 */

#include "utils/errors.h"
#include "content/content.h"
#include "utils/nsoption.h"

#include "javascript/js.h"
#include "utils/log.h"

void js_initialise(void)
{
	nsoption_set_bool(enable_javascript, false);
}

void js_finalise(void)
{
}

nserror js_newheap(int timeout, jsheap **heap)
{
	*heap = NULL;
	return NSERROR_OK;
}

void js_destroyheap(jsheap *heap)
{
}

nserror js_newthread(jsheap *heap, void *win_priv, void *doc_priv, jsthread **thread)
{
	*thread = NULL;
	return NSERROR_NOT_IMPLEMENTED;
}

nserror js_closethread(jsthread *thread)
{
	return NSERROR_OK;
}

void js_destroythread(jsthread *thread)
{
}

void js_window_gone(struct browser_window *bw)
{
}

bool js_exec(jsthread *thread, const uint8_t *txt, size_t txtlen, const char *name)
{
	return true;
}

bool js_fire_event(jsthread *thread, const char *type, struct dom_document *doc, struct dom_node *target)
{
	return true;
}

void js_handle_new_element(jsthread *thread, struct dom_element *node)
{
}

void js_event_cleanup(jsthread *thread, struct dom_event *evt)
{
}

void js_document_changed(jsthread *thread, const struct js_mutation *mutation)
{
}

bool js_is_running(void)
{
	return false;
}

struct nsurl *js_page_address(jsthread *thread)
{
	return NULL; /* the address it was loaded from */
}

void js_page_starts_at(jsthread *thread, struct nsurl *url)
{
}

void js_page_goes_to(jsthread *thread, struct nsurl *url, bool replace)
{
}

bool js_page_travels(jsthread *thread, int by, bool go)
{
	return false;
}

void js_layout_changed(jsthread *thread)
{
	(void)thread; /* nothing here observes the layout */
}

bool js_observes_changes(jsthread *thread)
{
	return false;
}

bool js_module_fetch(jsthread *thread, const char *url, const uint8_t *text,
		size_t len, js_module_settled settled, void *pw,
		unsigned int index, unsigned int *id)
{
	return false;
}

bool js_module_run(jsthread *thread, unsigned int id)
{
	return false;
}

void js_module_import_map(jsthread *thread, const uint8_t *text, size_t len)
{
}

bool js_element_is_defined(jsthread *thread, struct dom_node *element)
{
	return false;
}
