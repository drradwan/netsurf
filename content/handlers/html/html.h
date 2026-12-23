/*
 * Copyright 2004 James Bursa <bursa@users.sourceforge.net>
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
 * Interface to text/html content handler.
 *
 * These functions should in general be called via the content interface.
 */

#ifndef NETSURF_HTML_HTML_H
#define NETSURF_HTML_HTML_H

#include <stdbool.h>

#include "netsurf/types.h"
#include "netsurf/content_type.h"
#include "netsurf/browser_window.h"
#include "netsurf/mouse.h"
#include "desktop/frame_types.h"

struct fetch_multipart_data;
struct box;
struct rect;
struct browser_window;
struct content;
struct hlcache_handle;
struct http_parameter;
struct imagemap;
struct jsthread;
struct dom_node;
struct object_params;
struct plotters;
struct textarea;
struct scrollbar;
struct scrollbar_msg_data;
struct search_context;
struct selection;
struct nsurl;
struct plot_font_style;

/**
 * Container for stylesheets used by an HTML document
 */
struct html_stylesheet {
	struct dom_node *node; /**< dom node associated with sheet */
	struct dom_shadow_root *root; /**< the shadow root it is for, or NULL;
			without a reference: the sheet goes when node does */
	struct hlcache_handle *sheet; /**< fetched, or NULL */
	struct css_stylesheet *own; /**< from the text of the node, or NULL */
	bool modified; /**< the text of the node is yet to be read */
	bool disabled; /**< by script */
	char *media; /**< media queries of the node, or NULL */
	uint32_t serial; /**< another one whenever the sheet is another one */
};


/**
 * Container for scripts used by an HTML document
 */
struct html_script {
	/** Type of script */
	enum html_script_type { HTML_SCRIPT_INLINE,
				HTML_SCRIPT_SYNC,
				HTML_SCRIPT_DEFER,
				HTML_SCRIPT_ASYNC } type;
	union {
		struct hlcache_handle *handle;
		struct dom_string *string;
	} data;	/**< Script data */
	struct dom_node *node; /**< The element, for its load or error event */
	struct dom_string *mimetype;
	struct dom_string *encoding;
	bool already_started;
	bool parser_inserted;
	bool ordered;	/**< Runs, or tells its error, after those before it that
			 * are ordered too (HTML 4.12.1.1, 31) */
	bool ready_exec;
	bool async;
	bool defer;
	/** A module script's graph (HTML 8.1.4.8); none for a classic one,
	 * which has a fetch handle instead */
	enum html_script_module { HTML_MODULE_NONE, HTML_MODULE_LOADING,
				  HTML_MODULE_READY,
				  HTML_MODULE_FAILED } module;
	unsigned int module_id;	/**< js_module_fetch()'s */
	bool external;		/**< A module script of a src: load is fired
				 * at it once it ran */
};


/**
 * An object (img, object, etc. tag) in a CONTENT_HTML document.
 */
/** The window a page is in was scrolled */
void html_page_scrolled(struct hlcache_handle *h);

struct content_html_object {
	struct content *parent;		/**< Parent document */
	struct content_html_object *next; /**< Next in chain */

	struct hlcache_handle *content;  /**< Content, or 0. */
	struct box *box;  /**< Node in box tree containing it. */
	/** Bitmap of acceptable content types */
	content_type permitted_types;
	bool background;  /**< This object is a background image. */
	bool mask;	/**< of a mask; background is set too, as it has no
			 * say in the layout either */
	bool active; /**< Counted in the parent's active fetches. */
	bool loading; /**< Has yet to arrive. */
	bool early; /**< An image that told of itself before that. */
	struct nsurl *url; /**< What was asked for. */
	bool retired; /**< Its box tree was replaced; see
			   html_object_retire_objects(). */
	bool kept; /**< Taken over by a new box, which may not show it yet */
	/** An object element, told whether its data came (load) or not
	 * (error), or NULL (a reference) */
	struct dom_node *node;
	/** load or error, waiting to be fired at node (scheduled) */
	struct dom_string *event;
	/** the document of an XML content, made when first asked for */
	struct dom_document *document;
};


/**
 * Frame tree (frameset or frame tag)
 */
struct content_html_frames {
	int cols;	/** number of columns in frameset */
	int rows;	/** number of rows in frameset */

	struct frame_dimension width;	/** frame width */
	struct frame_dimension height;	/** frame width */
	int margin_width;	/** frame margin width */
	int margin_height;	/** frame margin height */

	char *name;	/** frame name (for targetting) */
	struct nsurl *url;	/** frame url */

	bool no_resize;	/** frame is not resizable */
	browser_scrolling scrolling;	/** scrolling characteristics */
	bool border;	/** frame has a border */
	colour border_colour;	/** frame border colour */

	struct content_html_frames *children; /** [cols * rows] children */
};

/**
 * What an iframe element asks of its window (html_iframe_get_params())
 */
struct content_html_iframe {
	int margin_width;	/** frame margin width */
	int margin_height;	/** frame margin height */

	char *name;	/** frame name (for targetting) */
	struct nsurl *url;	/** frame url */
	bool srcdoc;	/** url is a data: url of the srcdoc attribute */

	browser_scrolling scrolling;	/** scrolling characteristics */
	bool border;	/** frame has a border */
	colour border_colour;	/** frame border colour */
};

/* entries in stylesheet_content */
#define STYLESHEET_BASE		0	/* base style sheet */
#define STYLESHEET_QUIRKS	1	/* quirks mode stylesheet */
#define STYLESHEET_ADBLOCK	2	/* adblocking stylesheet */
#define STYLESHEET_USER		3	/* user stylesheet */
#define STYLESHEET_START	4	/* start of document stylesheets */

/**
 * initialise content handler
 *
 * \return NSERROR_OK on success otherwise appropriate error code
 */
nserror html_init(void);

/**
 * Take a point of a page to where it would be if no transform had moved it from
 * a box, as that of a frame; nothing if the content is no HTML
 */
void html_point_in_box(struct hlcache_handle *h, struct box *box,
		int *x, int *y);

/** The other way: take a rectangle within a box to where it shows on the page */
void html_rect_from_box(struct hlcache_handle *h, struct box *box,
		struct rect *r);

/**
 * redraw a specific box
 *
 * used by core browser
 */
void html_redraw_a_box(struct hlcache_handle *h, struct box *box);

/**
 * obtain html frame content from handle
 *
 * used by core browser
 */
struct content_html_frames *html_get_frameset(struct hlcache_handle *h);

/**
 * What an iframe element of a page asks of its window: its address (NULL
 * for one that would show the page itself) and how it is shown
 *
 * \param h       The page
 * \param node    Its iframe element
 * \param iframe  Filled in; html_iframe_params_fini() frees what it holds
 */
nserror html_get_iframe_params(struct hlcache_handle *h, struct dom_node *node,
		struct content_html_iframe *iframe);
void html_iframe_params_fini(struct content_html_iframe *iframe);

/**
 * The window of an iframe element, while the element is in its page's
 * document and that page is a window's, shown or loading; else NULL
 *
 * \param node  The iframe element
 * \param make  Make it first if it has none (the element was inserted)
 */
struct browser_window *html_iframe_window(struct dom_node *node, bool make);

/**
 * Of the page an element is in, while the page is there, else NULL: its
 * address, its base, its script
 */
struct nsurl *html_iframe_page_url(struct dom_node *node);
struct nsurl *html_iframe_page_base(struct dom_node *node);
struct jsthread *html_iframe_page_thread(struct dom_node *node);

/** The script of a page, or NULL */
struct jsthread *html_page_thread(struct hlcache_handle *h);

/**
 * An iframe element's window loaded: load at the element, and its page's
 * own load may come now (it waits for its frames)
 */
void html_iframe_loaded(struct dom_node *node);

/**
 * A frame of the page went: the page's load event may be due (it waits
 * for its frames)
 */
void html_frames_changed(struct hlcache_handle *h);

/**
 * obtain html base target from handle
 *
 * used by core browser
 */
const char *html_get_base_target(struct hlcache_handle *h);

/**
 * set filename on a file gadget
 *
 * used by core browser
 */
void html_set_file_gadget_filename(struct hlcache_handle *hl,
	struct form_control *gadget, const char *fn);

/**
 * Retrieve stylesheets used by HTML document
 *
 * \param h Content to retrieve stylesheets from
 * \param n Pointer to location to receive number of sheets
 * \return Pointer to array of stylesheets
 */
struct html_stylesheet *html_get_stylesheets(struct hlcache_handle *h,
		unsigned int *n);

/**
 * Retrieve objects used by HTML document
 *
 * \param h Content to retrieve objects from
 * \param n Pointer to location to receive number of objects
 * \return Pointer to array of objects
 */
struct content_html_object *html_get_objects(struct hlcache_handle *h,
		unsigned int *n);

/**
 * get the offset within the docuemnt of a fragment id
 */
bool html_get_id_offset(struct hlcache_handle *h, lwc_string *frag_id,
		int *x, int *y);

/**
 * Whether the page has a position: fixed box, which stays where the
 * window has it when the page scrolls: a scroll is not a copy then.
 */
bool html_has_fixed(struct hlcache_handle *h);

/**
 * A page was visited: the page's links to it match :visited now.
 *
 * \param h    the page whose links are restyled
 * \param url  the page visited
 */
void html_links_visited(struct hlcache_handle *h, struct nsurl *url);

#endif
