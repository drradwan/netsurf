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
 * Interface to javascript engine functions.
 */

#ifndef NETSURF_JAVASCRIPT_JS_H_
#define NETSURF_JAVASCRIPT_JS_H_

#include "utils/errors.h"

struct dom_event;
struct dom_document;
struct dom_node;
struct dom_element;
struct dom_string;
struct browser_window;
struct nsurl;

/**
 * JavaScript interpreter heap
 *
 * In order to try and be moderately performant, we create a heap
 * per browser window.  This heap is shared by all browsing contexts
 * we end up creating in that window.
 */
typedef struct jsheap jsheap;

/**
 * JavaScript interpreter thread
 *
 * When we create a browsing context itself (window+content) we have
 * to create a JS thread to attach to the browsing context.
 *
 * JS threads are associated with heaps and will be destroyed when
 * the heap is destroyed.  They can be shut down manually though
 * and should be for object lifetime safety reasons.
 */
typedef struct jsthread jsthread;

/**
 * Initialise javascript interpreter
 */
void js_initialise(void);

/**
 * finalise javascript interpreter
 */
void js_finalise(void);

/**
 * Create a new javascript heap.
 *
 * There is usually one heap per browser window.
 *
 * \param timeout elapsed wallclock time (in seconds) before \a callback is called
 * \param heap Updated to the created JS heap
 * \return NSERROR_OK on success, appropriate error otherwise.
 */
nserror js_newheap(int timeout, jsheap **heap);

/**
 * Destroy a previously created heap.
 *
 * \param heap The heap to destroy
 */
void js_destroyheap(jsheap *heap);

/**
 * Create a new javascript thread
 *
 * This is called once for a page with javascript script tags on
 * it. It constructs a fresh global window object and prepares the JS
 * browsing context.  It's important that threads are shut down cleanly
 * when the browsing context is going to be cleaned up.
 *
 * \param heap The heap to create the thread within
 * \param win_priv The value to give to the Window constructor as the window
 * \param doc_priv The value to give to the Document constructor as the document
 * \param thread Updated to the created thread
 * \return NSERROR_OK on success, appropriate error otherwise
 */
nserror js_newthread(jsheap *heap, void *win_priv, void *doc_priv, jsthread **thread);

/**
 * Close a javascript thread
 *
 * This should be called when the HTML content which owns the thread is
 * being closed.  This is a separate process from destroying the thread
 * and merely disconnects any callbacks and thus hopefully stops
 * additional JS things from triggering.  If any code runs and attempts to
 * register callbacks after closedown, they will fail.
 *
 * \param thread The thread to close down
 * \return NSERROR_OK on success, appropriate error otherwise
 */
nserror js_closethread(jsthread *thread);

/**
 * A browser window goes: what script keeps of it as a window is closed
 *
 * \param bw The browser window, before it is freed
 */
void js_window_gone(struct browser_window *bw);

/** A module script's graph has all come (ok), or some of it failed */
typedef void (*js_module_settled)(void *pw, unsigned int index, bool ok);

/**
 * Fetch the graph of a module script (HTML 8.1.4.8): of url, or of text,
 * an inline one's
 *
 * settled(pw, index, ok) comes later, from a task of its own; id is then
 * what js_module_run() takes.
 *
 * \return false if it cannot start
 */
bool js_module_fetch(jsthread *thread, const char *url, const uint8_t *text,
		size_t len, js_module_settled settled, void *pw,
		unsigned int index, unsigned int *id);

/** Link and evaluate a module script whose graph has come */
bool js_module_run(jsthread *thread, unsigned int id);

/** An import map for the module scripts and import() that come after it */
void js_module_import_map(jsthread *thread, const uint8_t *text, size_t len);

/**
 * Destroy a javascript thread
 *
 * This should be called when the browsing context is done with the thread.
 *
 * This will be called when the HTML content associated with the browsing
 * context is being destroyed.  The thread should have already been closed
 * down during the HTML content close.
 *
 * \param thread The thread to be destroyed
 */
void js_destroythread(jsthread *thread);

/**
 * execute some javascript in a context
 */
bool js_exec(jsthread *thread, const uint8_t *txt, size_t txtlen, const char *name);

/**
 * fire an event at a dom node
 */
bool js_fire_event(jsthread *thread, const char *type, struct dom_document *doc, struct dom_node *target);

bool
js_dom_event_add_listener(jsthread *thread,
			  struct dom_document *document,
			  struct dom_node *node,
			  struct dom_string *event_type_dom,
			  void *js_funcval);

/*** New Events ***/

/**
 * Handle a new element being created.
 *
 * This is called once an element is inserted into the DOM document handled
 * by the context provided.  The JS implementation must then scan the element
 * for on* attributes and register appropriate listeners for those handlers.
 */
void js_handle_new_element(jsthread *thread, struct dom_element *node);

/**
 * Handle an event propagation finished callback.
 *
 * This is called once an event finishes propagating, no matter how it
 * finishes.  The intent here is that the JS context can perform any cleanups
 * it may need to perform before the DOM finishes and the event may end up
 * freed.
 */
void js_event_cleanup(jsthread *thread, struct dom_event *evt);

/**
 * Whether script is running, of any page
 *
 * What changes in a document meanwhile is its doing, not the parser's.
 */
bool js_is_running(void);

/** What changes in a document */
enum js_mutation_kind {
	JS_MUTATION_CHILDREN,	/**< Comes after a node is added, and before
				 * one is taken out */
	JS_MUTATION_ATTRIBUTE,
	JS_MUTATION_TEXT,
	JS_MUTATION_DONE,	/**< All of one operation on target was told */
	JS_MUTATION_OVER	/**< And script can change the document again:
				 * until then that is refused */
};

struct js_mutation {
	enum js_mutation_kind kind;
	struct dom_node *target;
	struct dom_node *child;
	bool added;
	struct dom_string *name, *ns;	/**< Of the attribute; ns may be NULL */
	struct dom_string *old;		/**< Value before, or NULL for none */
	struct dom_string *value;	/**< Of an attribute, after; NULL for none */
};

/** The document changed, which script may observe; this runs no script */
void js_document_changed(jsthread *thread, const struct js_mutation *mutation);

/**
 * Whether js_document_changed() has anything to do for now
 */
bool js_observes_changes(jsthread *thread);

/** Whether a custom element was upgraded to what the page defined it as */
bool js_element_is_defined(jsthread *thread, struct dom_node *element);

/**
 * The document was laid out or scrolled, which script may observe
 *
 * This runs no script; that happens once control is back in the main loop.
 */
void js_layout_changed(jsthread *thread);

/**
 * The address a page is at, which script and links to its fragments change
 *
 * \return the address (borrowed), or NULL if the page has no script
 */
struct nsurl *js_page_address(jsthread *thread);

/** Tell a page, before it runs script, with which fragment it was asked for */
void js_page_starts_at(jsthread *thread, struct nsurl *url);

/**
 * A page goes to a fragment of itself
 *
 * It keeps an entry of its history for that. Its script is told once control
 * is back in the main loop.
 *
 * \param replace  Not as an entry of its own
 */
void js_page_goes_to(jsthread *thread, struct nsurl *url, bool replace);

/**
 * Whether a page has an entry of its own so many steps on in its history
 *
 * \param go  Go there if so
 */
bool js_page_travels(jsthread *thread, int by, bool go);

/**
 * How much memory the scripts of a heap use, in bytes. It walks the heap.
 */
size_t js_heap_used(jsheap *heap);

#endif /* NETSURF_JAVASCRIPT_JS_H_ */
