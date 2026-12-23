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
 * Private data for text/html content.
 */

#ifndef NETSURF_HTML_PRIVATE_H
#define NETSURF_HTML_PRIVATE_H

#include <dom/bindings/hubbub/parser.h>

#include "netsurf/types.h"
#include "content/content_protected.h"
#include "content/handlers/css/utils.h"


struct gui_layout_table;
struct scrollbar_msg_data;
struct content_redraw_data;
struct selection;

typedef enum {
	HTML_DRAG_NONE,			/** No drag */
	HTML_DRAG_SELECTION,		/** Own; Text selection */
	HTML_DRAG_SCROLLBAR,		/** Not own; drag in scrollbar widget */
	HTML_DRAG_TEXTAREA_SELECTION,	/** Not own; drag in textarea widget */
	HTML_DRAG_TEXTAREA_SCROLLBAR,	/** Not own; drag in textarea widget */
	HTML_DRAG_CONTENT_SELECTION,	/** Not own; drag in child content */
	HTML_DRAG_CONTENT_SCROLL	/** Not own; drag in child content */
} html_drag_type;

/**
 * For drags we don't own
 */
union html_drag_owner {
	bool no_owner;
	struct box *content;
	struct scrollbar *scrollbar;
	struct box *textarea;
};

typedef enum {
	HTML_SELECTION_NONE,		/** No selection */
	HTML_SELECTION_TEXTAREA,	/** Selection in one of our textareas */
	HTML_SELECTION_SELF,		/** Selection in this html content */
	HTML_SELECTION_CONTENT		/** Selection in child content */
} html_selection_type;

/**
 * For getting at selections in this content or things in this content
 */
union html_selection_owner {
	bool none;
	struct box *textarea;
	struct box *content;
};

typedef enum {
	HTML_FOCUS_SELF,		/**< Focus is our own */
	HTML_FOCUS_CONTENT,		/**< Focus belongs to child content */
	HTML_FOCUS_TEXTAREA		/**< Focus belongs to textarea */
} html_focus_type;

/**
 * For directing input
 */
union html_focus_owner {
	bool self;
	struct box *textarea;
	struct box *content;
};

/**
 * When a page's load did what (Navigation Timing 4), monotonic ms; 0 for
 * what has not happened
 */
struct html_timing {
	uint64_t start;		/**< the navigation; only with a jsthread */
	uint64_t response_start, response_end;
	uint64_t interactive;
	uint64_t content_loaded_start, content_loaded_end;
	uint64_t complete;
	uint64_t load_start, load_end;
};

/**
 * Data specific to CONTENT_HTML.
 */
typedef struct html_content {
	struct content base;

	dom_hubbub_parser *parser; /**< Parser object handle */
	/** An XML document's parser (XHTML), instead of parser */
	struct dom_xml_parser *xml_parser;
	bool xml; /**< The document is XML: xml_parser makes it */
	bool xml_broken; /**< It was not well-formed: parsing stopped */
	bool parse_completed; /**< Whether the parse has been completed */
	bool conversion_begun; /**< Whether or not the conversion has begun */
	bool has_deferred; /**< The page shows before its deferred scripts run */
	bool deferred_started; /**< They may run, as the page was shown */
	bool async_held; /**< Async scripts are there, but wait for that too */
	bool content_loaded; /**< Whether DOMContentLoaded was fired */
	bool load_fired; /**< Whether the load event was fired */
	struct html_timing timing;

	/** Document tree */
	dom_document *document;
	/** Quirkyness of document */
	dom_document_quirks_mode quirks;

	/** Encoding of source, NULL if unknown. */
	char *encoding;
	/** Source of encoding information. */
	dom_hubbub_encoding_source encoding_source;

	/** Base URL (may be a copy of content->url). */
	struct nsurl *base_url;
	/** Base target */
	char *base_target;

	/** Content has been aborted in the LOADING state */
	bool aborted;

	/** Whether a meta refresh has been handled */
	bool refresh;

	/** Whether a layout (reflow) is in progress */
	bool reflowing;

	/** Whether an initial layout has been done */
	bool had_initial_layout;

	/** Whether the window has shown any of it */
	bool painted;

	/** Whether the document changed since the boxes were made from it */
	bool dom_changed;

	/** Whether the document is being turned into what is shown, or was */
	bool converting;

	/** What to make again of the boxes, see html/rebuild.c */
	bool remake_boxes;	/**< All of them */
	dom_node **changed;	/**< Elements that changed */
	unsigned int changed_count;
	unsigned int changed_size;
	/** Raised when no style that was selected before holds any more */
	uint32_t style_generation;
	/** Nothing changed since the styles were selected that like elements
	 * are given (css_select_ctx_forget_shared()) */
	bool styles_shared;
	uint32_t share_serial;	/**< Another one each time that is raised */
	uint32_t shared_by_document;	/**< The one of select_ctx */
	/** The boxes are yet to be laid out */
	bool layout_wanted;
	/** Boxes and controls that were replaced, to be freed */
	int *replaced_boxes;
	struct textarea **replaced_textareas;
	unsigned int replaced_textareas_count;
	/** Nodes that were scrolled and are yet to be told */
	dom_node **scrolled;
	unsigned int scrolled_count;
	/** What replaced boxes leave to the new ones */
	struct box_heirloom *heirlooms;

	/** The focused element, or NULL for the body */
	dom_node *focus_node;
	/** Whether the caret moves as part of a change of focus */
	bool focus_moving;

	/** Images script may ask about, see html/image_events.c */
	struct html_image *images;
	/** What link elements are told, see html/css.c */
	struct html_link_event *link_events;

	/** Node under the pointer, or NULL, and where it was last */
	dom_node *pointer_node;
	int pointer_x;
	int pointer_y;

	/** Whether scripts are enabled for this content */
	bool enable_scripting;

	/* Title element node */
	dom_node *title;

	/** A talloc context purely for the render box tree */
	int *bctx;
	/** Box tree, or NULL. */
	struct box *layout;
	/** Document background colour. */
	colour background_colour;

	/** Viewport origin in screen coordinates (set during redraw).
	 *  Used for background-attachment:fixed positioning. */
	int redraw_offset_x;
	int redraw_offset_y;

	/** The last layout placed a position: fixed box */
	bool layout_has_fixed;

	/** Font callback table */
	const struct gui_layout_table *font_func;

	/** Number of entries in scripts */
	unsigned int scripts_count;
	/** Scripts */
	struct html_script *scripts;
	/** Script elements that script put into the document, to be run */
	unsigned int inserted_scripts_count;
	dom_node **inserted_scripts;
	/** Element of the script that runs, or NULL (borrowed) */
	dom_node *current_script;
	/** Scripts from files that run, whose document.write() must not begin
	 * the document anew (HTML 8.4.3) */
	unsigned int writes_ignored;
	/** javascript thread in use */
	struct jsthread *jsthread;

	/** The serial number given to a stylesheet last */
	uint32_t stylesheet_serial;
	/** Text of the rules that came and went since styles were selected */
	char *changed_rules;
	size_t changed_rules_len;
	/** Elements whose :has() may be another now, see html/rebuild.c */
	dom_node **to_ask;
	unsigned int to_ask_count, to_ask_size;
	bool has_answers;	/**< Some element was asked */
	/** And a host, by :host(:has()) in its shadow root; one that looks
	 * beside it */
	bool hosts_asked, beside_hosts;
	/** Number of entries in stylesheet_content. */
	unsigned int stylesheet_count;
	/** Stylesheets. Each may be NULL. */
	struct html_stylesheet *stylesheets;
	/** The faces it declares (CSS @font-face), their files, and how many
	 * faces wait for one, see html/web_font.c */
	struct html_web_face *web_faces;
	struct html_web_file *web_files;
	unsigned int web_faces_awaited;
	/**< Style selection context */
	css_select_ctx *select_ctx;
	/** Those of the shadow roots, see html/rebuild.c */
	struct tree_styles *shadow_styles;
	/** The elements whose size @container rules asked for, see
	 * html/rebuild.c */
	struct size_container *containers;
	/** Their sizes are being brought in line with the styles */
	bool settling;
	/**< Style selection media specification */
	css_media media;
	/** CSS length conversion context for document. */
	css_unit_ctx unit_len_ctx;
	/**< Universal selector */
	lwc_string *universal;

	/** Number of entries in object_list. */
	unsigned int num_objects;
	/** List of objects. */
	struct content_html_object *object_list;
	/** Forms, in reverse order to document. */
	struct form *forms;
	/** Hash table of imagemaps. */
	struct imagemap **imagemaps;

	/** Browser window containing this document, or NULL if not open. */
	struct browser_window *bw;

	/** Frameset information */
	struct content_html_frames *frameset;

	/** Content of type CONTENT_HTML containing this, or NULL if not an
	 * object within a page. */
	struct html_content *page;

	/** Current drag type */
	html_drag_type drag_type;
	/** Widget capturing all mouse events */
	union html_drag_owner drag_owner;

	/** Current selection state */
	html_selection_type selection_type;
	/** Current selection owner */
	union html_selection_owner selection_owner;

	/** Current input focus target type */
	html_focus_type focus_type;
	/** Current input focus target */
	union html_focus_owner focus_owner;

	/** HTML content's own text selection object */
	struct selection *sel;
	/** What is selected, as script has it, or NULL; see
	 * html/page_selection.h */
	struct html_range *selection_range;
	/** Where the user went, if that is in a shadow tree, whose nodes
	 * selection_range has not; else NULL */
	struct html_range *selection_within;
	bool selection_backwards;	/**< The user went from its end */
	bool selection_to_show;		/**< sel is yet to be made as that */
	bool selection_showing;		/**< It is being */
	bool selection_to_tell;		/**< The page is yet to be told */
	bool selection_hidden;		/**< That of another page shows */
	bool selection_refused;		/**< It prevented the last press */
	/** The pointer is moved with the button pressed, or was until now */
	bool pointer_dragged;
	unsigned int selection_seen[2];	/**< What sel was last */

	/**
	 * Open core-handled form SELECT menu, or NULL if none
	 *  currently open.
	 */
	struct form_control *visible_select_menu;

} html_content;

/**
 * Render padding and margin box outlines in html_redraw().
 */
extern bool html_redraw_debug;


/* in html/html.c */

/**
 * redraw a box
 *
 * \param htmlc HTML content
 * \param box The box to redraw.
 */
void html__redraw_a_box(html_content *htmlc, struct box *box);


/**
 * Complete conversion of an HTML document
 *
 * \param htmlc Content to convert
 */
void html_finish_conversion(html_content *htmlc);


/**
 * Test if an HTML content conversion can begin
 *
 * \param htmlc		html content to test
 * \return true iff the html content conversion can begin
 */
bool html_can_begin_conversion(html_content *htmlc);


/**
 * Begin conversion of an HTML document
 *
 * \param htmlc Content to convert
 */
bool html_begin_conversion(html_content *htmlc);


/**
 * execute some text as a script element
 */
bool html_exec(struct content *c, const char *src, size_t srclen);


/**
 * Run the asynchronous scripts that have arrived
 *
 * \param htmlc html content.
 * \return NSERROR_OK error code.
 */
nserror html_script_exec(html_content *htmlc);

/** Whether deferred scripts are yet to run */
bool html_script_has_deferred(const html_content *htmlc);

/**
 * Run the async scripts that are there, and then the deferred scripts, one for
 * each callback, in their order
 *
 * They wait until the page was painted; what is not seen does not wait.
 * html_deferred_done() is called after the last.
 */
void html_script_start_deferred(html_content *htmlc);

/** Fire what waits for the deferred scripts: DOMContentLoaded, maybe load */
void html_deferred_done(html_content *htmlc);


/**
 * Have a script element run that was not put there by the parser
 *
 * It runs at html_script_run_inserted(), or else once control is back in the
 * main loop. While the document tells of a change it cannot be changed, so a
 * script must not run from there.
 *
 * \param htmlc html content.
 * \param node  The script element.
 */
void html_script_inserted(html_content *htmlc, dom_node *node);

/**
 * Run the scripts given to html_script_inserted()
 *
 * \param htmlc html content.
 */
void html_script_run_inserted(html_content *htmlc);


/**
 * Free all script resources and references for a html content.
 *
 * \param htmlc html content.
 * \return NSERROR_OK or error code.
 */
nserror html_script_free(html_content *htmlc);


/**
 * Check if any of the scripts loaded were insecure
 */
bool html_saw_insecure_scripts(html_content *htmlc);


/**
 * Complete the HTML content state machine *iff* all scripts are finished
 */
nserror html_proceed_to_done(html_content *html);

/**
 * Have the boxes rebuilt from the document, which changed
 *
 * The rebuild is done once when control is back in the main loop, however
 * many changes a script makes.
 */
void html_dom_changed(html_content *htmlc);

/**
 * Whether a media query list matches the window the page is in
 */
bool html_media_matches(html_content *htmlc, const char *query, size_t len);

/**
 * Make the boxes that changes to the document outdated again, or all if there
 * are none yet, and lay the document out if it is shown
 */
nserror html_js_reflow(html_content *htmlc);

/**
 * Bring the boxes and their layout up to date, for script that measures
 *
 * Boxes from before the call are gone when control is back in the main loop.
 *
 * \return false if there is no layout, as while the base stylesheet loads
 */
bool html_update_layout(html_content *htmlc);

/** The size of a frame's window is up to the document the frame is in */
void html_update_outer_layout(html_content *htmlc);

/** Have the styles of a document in a frame follow the size of that frame */
void html_update_frame_size(html_content *htmlc);

/**
 * Fire load once the page was converted and the scripts that it waits for ran
 */
void html_fire_load(html_content *htmlc);

/**
 * The same once the script or layout that runs is over: something that the load
 * event waited for came or went.
 */
void html_fire_load_soon(html_content *htmlc);

/** Lay the boxes of a document out in a width, and tell no one */
void html_lay_out(html_content *htmlc, int width, int height);

/** One of the fetches that base.active counts ended, or is given up */
void html_fetch_ended(html_content *htmlc);

/** How many scripts are being fetched that need not run before the page shows */
unsigned int html_script_count_late(const html_content *htmlc);

/** The page was stopped while it loads: its module scripts' graphs, whose
 * fetches went with its script, are given up */
void html_script_abort_modules(html_content *htmlc);

/** Read the size of the window; true if it differs from the last time */
bool html_get_dimensions(html_content *htmlc);

/** Free a textarea that may be in use up the call stack */
void html_free_textarea_later(html_content *htmlc, struct textarea *ta);


/* in html/redraw.c */
bool html_redraw(struct content *c, struct content_redraw_data *data,
		const struct rect *clip, const struct redraw_context *ctx);


/* in html/redraw_border.c */
bool html_redraw_borders(struct box *box, int x_parent, int y_parent,
		int p_width, int p_height, const struct rect *clip, float scale,
		const struct redraw_context *ctx);


bool html_redraw_inline_borders(struct box *box, struct rect b,
		const struct rect *clip, float scale, bool first, bool last,
		const struct redraw_context *ctx);


/* in html/script.c */
dom_hubbub_error html_process_script(void *ctx, dom_node *node);


/* in html/forms.c */
struct form *html_forms_get_forms(const char *docenc, dom_html_document *doc);
struct form_control *html_forms_get_control_for_node(struct form *forms,
		dom_node *node);


/* in html/css_fetcher.c */
/**
 * Register the fetcher for the pseudo x-ns-css scheme.
 *
 * \return NSERROR_OK on successful registration or error code on failure.
 */
nserror html_css_fetcher_register(void);
nserror html_css_fetcher_add_item(dom_string *data, struct nsurl *base_url,
		uint32_t *key);


/* Events */
/**
 * Construct an event and fire it at the DOM
 *
 */
bool fire_generic_dom_event(dom_string *type, dom_node *target,
		    bool bubbles, bool cancelable);

/**
 * Construct a keyboard event and fire it at the DOM
 */
bool fire_dom_keyboard_event(dom_string *type, dom_node *target,
		bool bubbles, bool cancelable, uint32_t key);

/* Useful dom_string pointers */
struct dom_string;

extern struct dom_string *html_dom_string_map;
extern struct dom_string *html_dom_string_id;
extern struct dom_string *html_dom_string_name;
extern struct dom_string *html_dom_string_area;
extern struct dom_string *html_dom_string_a;
extern struct dom_string *html_dom_string_nohref;
extern struct dom_string *html_dom_string_href;
extern struct dom_string *html_dom_string_target;
extern struct dom_string *html_dom_string_shape;
extern struct dom_string *html_dom_string_default;
extern struct dom_string *html_dom_string_rect;
extern struct dom_string *html_dom_string_rectangle;
extern struct dom_string *html_dom_string_coords;
extern struct dom_string *html_dom_string_circle;
extern struct dom_string *html_dom_string_poly;
extern struct dom_string *html_dom_string_polygon;
extern struct dom_string *html_dom_string_text_javascript;
extern struct dom_string *html_dom_string_type;
extern struct dom_string *html_dom_string_src;

struct content_html_iframe;

/**
 * What an iframe element asks of its window (box_special.c)
 */
nserror html_iframe_get_params(html_content *content, dom_node *n,
		struct content_html_iframe *iframe);

#endif
