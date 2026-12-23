/*
 * Copyright 2005 James Bursa <bursa@users.sourceforge.net>
 * Copyright 2003 Phil Mellor <monkeyson@users.sourceforge.net>
 * Copyright 2005 John M Bell <jmb202@ecs.soton.ac.uk>
 * Copyright 2006 Richard Wilson <info@tinct.net>
 * Copyright 2008 Michael Drake <tlsa@netsurf-browser.org>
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
 * Implementation of conversion from DOM tree to box tree.
 */

#include <string.h>
#include <strings.h>
#include <dom/dom.h>

#include "utils/errors.h"
#include "utils/nsoption.h"
#include "utils/corestrings.h"
#include "utils/talloc.h"
#include "utils/string.h"
#include "utils/ascii.h"
#include "utils/nsurl.h"
#include "utils/utils.h"
#include "utils/stage.h"
#include "netsurf/misc.h"
#include "css/select.h"
#include "desktop/gui_internal.h"

#include "html/redraw_modules/redraw-gradient.h"
#include "html/private.h"
#include "html/object.h"
#include "html/box.h"
#include "html/box_manipulate.h"
#include "html/box_construct.h"
#include "html/box_special.h"
#include "html/box_normalise.h"
#include "html/form_internal.h"
#include "html/rebuild.h"
#include "html/box_inspect.h"
#include "html/layout_internal.h"

/**
 * Context for box tree construction
 */
struct box_construct_ctx {
	html_content *content;		/**< Content we're constructing for */

	dom_node *n;			/**< Current node to process */

	struct box *root_box;		/**< Root box in the tree */
};

/**
 * Transient properties for construction of current node
 */
struct box_construct_props {
	/** Style from which to inherit, or NULL if none */
	const css_computed_style *parent_style;
	/** All styles of the parent, or NULL if none */
	css_select_results *parent_styles;
	/** Current link target, or NULL if none */
	struct nsurl *href;
	/** Current frame target, or NULL if none */
	const char *target;
	/** Current title attribute, or NULL if none */
	const char *title;
	/** Identity of the current block-level container */
	struct box *containing_block;
	/** Current container for inlines, or NULL if none
	 * \note If non-NULL, will be the last child of containing_block */
	struct box *inline_container;
	/** The link of an element that has no box; see free_properties() */
	struct nsurl *own_href;
	/** The parent if it has no box, else NULL (borrowed) */
	dom_node *boxless;
	/** Whether the current node is the root of the DOM tree */
	bool node_is_root;
};

static const content_type image_types = CONTENT_IMAGE;

/* mapping from CSS display to box type
 * this table must be in sync with libcss' css_display enum */
static const box_type box_map[] = {
	BOX_BLOCK,           /* CSS_DISPLAY_INHERIT */
	BOX_INLINE,          /* CSS_DISPLAY_INLINE */
	BOX_BLOCK,           /* CSS_DISPLAY_BLOCK */
	BOX_BLOCK,           /* CSS_DISPLAY_LIST_ITEM */
	BOX_INLINE,          /* CSS_DISPLAY_RUN_IN */
	BOX_INLINE_BLOCK,    /* CSS_DISPLAY_INLINE_BLOCK */
	BOX_TABLE,           /* CSS_DISPLAY_TABLE */
	BOX_TABLE,           /* CSS_DISPLAY_INLINE_TABLE */
	BOX_TABLE_ROW_GROUP, /* CSS_DISPLAY_TABLE_ROW_GROUP */
	BOX_TABLE_ROW_GROUP, /* CSS_DISPLAY_TABLE_HEADER_GROUP */
	BOX_TABLE_ROW_GROUP, /* CSS_DISPLAY_TABLE_FOOTER_GROUP */
	BOX_TABLE_ROW,       /* CSS_DISPLAY_TABLE_ROW */
	BOX_NONE,            /* CSS_DISPLAY_TABLE_COLUMN_GROUP */
	BOX_NONE,            /* CSS_DISPLAY_TABLE_COLUMN */
	BOX_TABLE_CELL,      /* CSS_DISPLAY_TABLE_CELL */
	BOX_INLINE,          /* CSS_DISPLAY_TABLE_CAPTION */
	BOX_NONE,            /* CSS_DISPLAY_NONE */
	BOX_FLEX,            /* CSS_DISPLAY_FLEX */
	BOX_INLINE_FLEX,     /* CSS_DISPLAY_INLINE_FLEX */
	BOX_FLEX,            /* CSS_DISPLAY_GRID */
	BOX_INLINE_FLEX,     /* CSS_DISPLAY_INLINE_GRID */
	BOX_NONE,            /* CSS_DISPLAY_CONTENTS */
};


/**
 * determine if a box is the root node
 *
 * \param n node to check
 * \return true if node is root else false.
 */
static inline bool box_is_root(dom_node *n)
{
	dom_node *parent;
	dom_node_type type;
	dom_exception err;

	err = dom_node_get_parent_node(n, &parent);
	if (err != DOM_NO_ERR)
		return false;

	if (parent != NULL) {
		err = dom_node_get_node_type(parent, &type);

		dom_node_unref(parent);

		if (err != DOM_NO_ERR)
			return false;

		if (type != DOM_DOCUMENT_NODE)
			return false;
	}

	return true;
}

/**
 * Take in what an element without a box (display: contents) gives to those in
 * it: a link and a title, if none nearer to them did
 */
static void
boxless_properties(dom_node *n, html_content *content,
		struct box_construct_props *props)
{
	dom_html_element_type type;
	dom_string *s;

	if (props->title == NULL && dom_element_get_attribute(n,
			corestring_dom_title, &s) == DOM_NO_ERR && s != NULL) {
		char *t = squash_whitespace(dom_string_data(s));

		dom_string_unref(s);
		if (t != NULL)
			props->title = talloc_strdup(content->bctx, t);
		free(t);
	}
	if (props->href != NULL || dom_html_element_get_tag_type(n, &type) !=
			DOM_NO_ERR || type != DOM_HTML_ELEMENT_TYPE_A ||
			dom_element_get_attribute(n, corestring_dom_href, &s) !=
			DOM_NO_ERR || s == NULL)
		return;
	if (box_extract_link(content, s, content->base_url,
			&props->own_href)) {
		props->href = props->own_href;
		box_extract_target(n, content, &props->target);
	}
	dom_string_unref(s);
}

/** Once the boxes that use the properties are there */
static void free_properties(struct box_construct_props *props)
{
	if (props->own_href != NULL)
		nsurl_unref(props->own_href);
	props->own_href = NULL;
}

/**
 * Extract transient construction properties
 *
 * \param n      Current DOM node to convert
 * \param props  Property object to populate
 */
static void
box_extract_properties(dom_node *n, html_content *content,
		struct box_construct_props *props)
{
	memset(props, 0, sizeof(*props));

	props->node_is_root = box_is_root(n);

	/* Extract properties from containing DOM node */
	if (props->node_is_root == false) {
		dom_node *current_node = n;
		dom_node *parent_node = NULL;
		struct box *parent_box;

		/* Find ancestor node containing parent box */
		while (true) {
			parent_node = dom_node_flat_parent(current_node);
			if (parent_node == NULL)
				break;

			parent_box = box_for_node(parent_node);

			if (props->parent_styles == NULL) {
				/* that of "display: contents" has no box, but
				 * is inherited from */
				props->parent_styles = parent_box != NULL ?
						parent_box->styles :
						html_kept_style(parent_node);
				if (props->parent_styles != NULL)
					props->parent_style = props->
						parent_styles->styles[
						CSS_PSEUDO_ELEMENT_NONE];
			}
			if (parent_box != NULL) {
				if (props->href == NULL) {
					props->href = parent_box->href;
					props->target = parent_box->target;
				}
				if (props->title == NULL)
					props->title = parent_box->title;

				dom_node_unref(parent_node);
				break;
			} else {
				if (current_node == n)
					props->boxless = parent_node;
				boxless_properties(parent_node, content,
						props);
				if (current_node != n)
					dom_node_unref(current_node);
				current_node = parent_node;
				parent_node = NULL;
			}
		}

		/* Find containing block (may be parent) */
		while (true) {
			struct box *b;

			parent_node = dom_node_flat_parent(current_node);
			if (parent_node == NULL) {
				if (current_node != n)
					dom_node_unref(current_node);
				break;
			}

			if (current_node != n)
				dom_node_unref(current_node);

			b = box_for_node(parent_node);

			/* Children of nodes that created an inline box
			 * will generate boxes which are attached as
			 * _siblings_ of the box generated for their
			 * parent node. Note, however, that we'll still
			 * use the parent node's styling as the parent
			 * style, above. */
			if (b != NULL && b->type != BOX_INLINE &&
					b->type != BOX_BR) {
				props->containing_block = b;

				dom_node_unref(parent_node);
				break;
			} else {
				current_node = parent_node;
				parent_node = NULL;
			}
		}
	}

	/* Compute current inline container, if any */
	if (props->containing_block != NULL &&
			props->containing_block->last != NULL &&
			props->containing_block->last->type ==
				BOX_INLINE_CONTAINER)
		props->inline_container = props->containing_block->last;
}


/** Start the fetch of the image a box is masked with, if there is one */
static void fetch_mask(html_content *c, struct box *box)
{
	lwc_string *image = NULL;
	nsurl *url;

	if (box->style == NULL || css_computed_mask_image(box->style, &image) !=
			CSS_BACKGROUND_IMAGE_IMAGE || image == NULL ||
			css_is_gradient(image) ||
			nsoption_bool(background_images) == false ||
			nsurl_create(lwc_string_data(image), &url) !=
			NSERROR_OK)
		return;
	html_fetch_mask(c, url, box);
	nsurl_unref(url);
}

/**
 * Construct the box required for a generated element.
 *
 * \param n        XML node of type XML_ELEMENT_NODE
 * \param content  Content of type CONTENT_HTML that is being processed
 * \param box      Box which may have generated content
 * \param style    Complete computed style for pseudo element, or NULL
 *
 * \todo This is currently incomplete. It just does enough to support
 * the clearfix hack. (http://www.positioniseverything.net/easyclearing.html )
 */
static void
construct_generate(dom_node *n,
		       html_content *content,
		       struct box *box,
		       const css_computed_style *style)
{
	struct box *gen = NULL, *block = box, *line = NULL;
	enum css_display_e computed_display;
	const css_computed_content_item *c_item;
	bool flex = box->type == BOX_FLEX || box->type == BOX_INLINE_FLEX;

	/* Generate pseudo-elements for blocks, flex containers and inline
	 * boxes */
	if (box->type != BOX_BLOCK && !flex && box->type != BOX_INLINE)
		return;

	/* A pseudo element is there only when its content is a list: normal
	 * and none make no box, and leave c_item unset */
	if (style == NULL ||
			css_computed_content(style, &c_item) !=
			CSS_CONTENT_SET) {
		return;
	}

	/* create box for this element */
	computed_display = ns_computed_display(style, box_is_root(n));
	/** \todo these are containers without items, which is seldom seen */
	if (computed_display == CSS_DISPLAY_GRID ||
			computed_display == CSS_DISPLAY_FLEX)
		computed_display = CSS_DISPLAY_BLOCK;
	else if (computed_display == CSS_DISPLAY_INLINE_GRID ||
			computed_display == CSS_DISPLAY_INLINE_FLEX)
		computed_display = CSS_DISPLAY_INLINE_BLOCK;
	if (computed_display != CSS_DISPLAY_BLOCK &&
			computed_display != CSS_DISPLAY_TABLE &&
			computed_display != CSS_DISPLAY_INLINE &&
			computed_display != CSS_DISPLAY_INLINE_BLOCK)
		return;

	/** \todo Not wise to drop const from the computed style */
	gen = box_create(NULL, (css_computed_style *) style,
			false, NULL, NULL, NULL, NULL, content->bctx);
	if (gen == NULL)
		return;
	gen->flags |= GENERATED;
	fetch_mask(content, gen);
	gen->type = box_map[computed_display];
	if (gen->type == BOX_TABLE)
		gen->type = BOX_BLOCK;	/* \todo a table without rows */

	/* A flex item is a block (CSS Flexbox 1, 4): layout gives up on
	 * the document at any other type */
	if (flex) {
		gen->type = BOX_BLOCK;
		box_add_child(box, gen);
	} else {
		/* the block the generated box is in, or whose lines it is
		 * on: an inline box's is the block its line is in */
		if (box->type == BOX_INLINE) {
			if (box->parent == NULL ||
					box->parent->parent == NULL)
				return;
			block = box->parent->parent;
		}
		if (gen->type == BOX_BLOCK) {
			box_add_child(block, gen);
		} else {
			/* on the last line of the block, with the text
			 * next to it */
			line = block->last;
			if (line == NULL ||
					line->type != BOX_INLINE_CONTAINER) {
				line = box_create(NULL, NULL, false, NULL,
						NULL, NULL, NULL,
						content->bctx);
				if (line == NULL)
					return;
				line->type = BOX_INLINE_CONTAINER;
				box_add_child(block, line);
			}
			box_add_child(line, gen);
		}
	}

	/* Populate generated box with content items: an inline's text is on
	 * its line, between it and its end; a block's in a line of its own */
	if (gen->type != BOX_INLINE) {
		struct box *ic = box_create(NULL, NULL, false, NULL, NULL,
				NULL, NULL, content->bctx);
		if (ic == NULL)
			return;
		ic->type = BOX_INLINE_CONTAINER;
		box_add_child(gen, ic);
		line = ic;
	}
	while (c_item->type != CSS_COMPUTED_CONTENT_NONE) {
		if (c_item->type == CSS_COMPUTED_CONTENT_STRING) {
			const char *str =
				lwc_string_data(c_item->data.string);
			size_t len =
				lwc_string_length(c_item->data.string);

			if (len > 0) {
				struct box *tb = box_create(NULL,
					(css_computed_style *) style,
					false, NULL, NULL, NULL,
					NULL, content->bctx);
				if (tb == NULL)
					return;

				tb->type = BOX_TEXT;
				tb->text = talloc_strdup(
					content->bctx, str);
				if (tb->text == NULL)
					return;
				tb->length = len;

				box_add_child(line, tb);
			}
		}
		c_item++;
	}

	if (gen->type == BOX_INLINE) {
		struct box *end = box_create(NULL,
				(css_computed_style *) style, false, NULL,
				NULL, NULL, NULL, content->bctx);
		if (end == NULL)
			return;
		end->type = BOX_INLINE_END;
		box_add_child(line, end);
		gen->inline_end = end;
		end->inline_end = gen;
	}
}


/** What is generated goes with the rest of what is in the box */
static void
box_construct_generate(dom_node *n,
		       html_content *content,
		       struct box *box,
		       const css_computed_style *style)
{
	int *outer = box_enter(content, box);

	construct_generate(n, content, box, style);
	content->bctx = outer;
}


/**
 * Construct a list marker box
 *
 * \param box      Box to attach marker to
 * \param title    Current title attribute
 * \param ctx      Box construction context
 * \param parent   Current block-level container
 * \return true on success, false on memory exhaustion
 */
static bool
box_construct_marker(struct box *box,
		     const char *title,
		     struct box_construct_ctx *ctx,
		     struct box *parent)
{
	lwc_string *image_uri;
	struct box *marker;
	enum css_list_style_type_e list_style_type;

	marker = box_create(NULL, box->style, false, NULL, NULL, title,
			NULL, ctx->content->bctx);
	if (marker == false)
		return false;

	marker->type = BOX_BLOCK;

	list_style_type = css_computed_list_style_type(box->style);

	/** \todo marker content (list-style-type) */
	switch (list_style_type) {
	case CSS_LIST_STYLE_TYPE_DISC:
		/* 2022 BULLET */
		marker->text = (char *) "\342\200\242";
		marker->length = 3;
		break;

	case CSS_LIST_STYLE_TYPE_CIRCLE:
		/* 25CB WHITE CIRCLE */
		marker->text = (char *) "\342\227\213";
		marker->length = 3;
		break;

	case CSS_LIST_STYLE_TYPE_SQUARE:
		/* 25AA BLACK SMALL SQUARE */
		marker->text = (char *) "\342\226\252";
		marker->length = 3;
		break;

	default:
		/* Numerical list counters get handled in layout. */
		/* Fall through. */
	case CSS_LIST_STYLE_TYPE_NONE:
		marker->text = NULL;
		marker->length = 0;
		break;
	}

	if (css_computed_list_style_image(box->style, &image_uri) == CSS_LIST_STYLE_IMAGE_URI &&
	    (image_uri != NULL) &&
	    (nsoption_bool(foreground_images) == true)) {
		nsurl *url;
		nserror error;

		/* TODO: we get a url out of libcss as a lwc string, but
		 *       earlier we already had it as a nsurl after we
		 *       nsurl_joined it.  Can this be improved?
		 *       For now, just making another nsurl. */
		error = nsurl_create(lwc_string_data(image_uri), &url);
		if (error != NSERROR_OK)
			return false;

		if (html_fetch_object(ctx->content,
				      url,
				      marker,
				      image_types,
				      false) ==	false) {
			nsurl_unref(url);
			return false;
		}
		nsurl_unref(url);
	}

	box->list_marker = marker;
	marker->parent = box;

	return true;
}

static inline bool box__style_is_float(const struct box *box)
{
	return css_computed_float(box->style) == CSS_FLOAT_LEFT ||
	       css_computed_float(box->style) == CSS_FLOAT_RIGHT;
}

static inline bool box__is_flex(const struct box *box)
{
	return box->type == BOX_FLEX || box->type == BOX_INLINE_FLEX;
}

static inline bool box__containing_block_is_flex(
		const struct box_construct_props *props)
{
	return props->containing_block != NULL &&
	       box__is_flex(props->containing_block);
}

/** Whether an element is laid out by other than its children */
static bool is_replaced_element(dom_node *n)
{
	static const char * const names[] = {
		"BR", "WBR", "METER", "PROGRESS", "CANVAS", "EMBED", "OBJECT",
		"AUDIO", "IFRAME", "IMG", "VIDEO", "FRAME", "FRAMESET",
		"INPUT", "TEXTAREA", "SELECT", "SVG"
	};
	dom_string *name = NULL;
	bool found = false;
	size_t i;

	if (dom_node_get_node_name(n, &name) != DOM_NO_ERR || name == NULL)
		return false;
	for (i = 0; i < NOF_ELEMENTS(names) && found == false; i++)
		found = strcasecmp(dom_string_data(name), names[i]) == 0;
	dom_string_unref(name);
	return found;
}

/**
 * Construct the box tree for an XML element.
 *
 * \param ctx               Tree construction context
 * \param convert_children  Whether to convert children
 * \return  true on success, false on memory exhaustion
 */
static bool
construct_element(struct box_construct_ctx *ctx,
		  struct box_construct_props props,
		  bool *convert_children)
{
	dom_string *title0, *s;
	lwc_string *id = NULL;
	enum css_display_e css_display;
	struct box *box = NULL, *old_box;
	css_select_results *styles = NULL;
	lwc_string *bgimage_uri;
	dom_exception err;

	assert(ctx->n != NULL);

	if (props.containing_block != NULL) {
		/* In case the containing block is a pre block, we clear
		 * the PRE_STRIP flag since it is not used if we follow
		 * the pre with a tag */
		props.containing_block->flags &= ~PRE_STRIP;
	}

	styles = html_style_of(ctx->content, ctx->n, props.parent_styles);
	if (styles == NULL)
		return false;

	if (props.node_is_root == false && ns_computed_display_static(
			styles->styles[CSS_PSEUDO_ELEMENT_NONE]) ==
			CSS_DISPLAY_CONTENTS) {
		/* Its children are in the box that it would be in; what is
		 * not laid out by its children is not there at all
		 * (Display 3, 2.5 and appendix B) */
		/** \todo its :before and :after */
		css_select_results_destroy(styles);
		*convert_children = is_replaced_element(ctx->n) == false;
		return true;
	}

	/* Extract title attribute, if present */
	err = dom_element_get_attribute(ctx->n, corestring_dom_title, &title0);
	if (err != DOM_NO_ERR)
		return false;

	if (title0 != NULL) {
		char *t = squash_whitespace(dom_string_data(title0));

		dom_string_unref(title0);

		if (t == NULL)
			return false;

		props.title = talloc_strdup(ctx->content->bctx, t);

		free(t);

		if (props.title == NULL)
			return false;
	}

	/* Extract id attribute, if present */
	err = dom_element_get_attribute(ctx->n, corestring_dom_id, &s);
	if (err != DOM_NO_ERR)
		return false;

	if (s != NULL) {
		err = dom_string_intern(s, &id);
		if (err != DOM_NO_ERR)
			id = NULL;

		dom_string_unref(s);
	}

	box = box_create(styles, styles->styles[CSS_PSEUDO_ELEMENT_NONE], false,
			props.href, props.target, props.title, id,
			ctx->content->bctx);
	if (box == NULL)
		return false;

	/* If this is the root box, add it to the context */
	if (props.node_is_root)
		ctx->root_box = box;

	/* Deal with colspan/rowspan */
	err = dom_element_get_attribute(ctx->n, corestring_dom_colspan, &s);
	if (err != DOM_NO_ERR)
		return false;

	if (s != NULL) {
		const char *val = dom_string_data(s);

		/* Convert to a number, clamping to [1,1000] according to 4.9.11 */
		if ('0' <= val[0] && val[0] <= '9')
			box->columns = clamp(strtol(val, NULL, 10), 1, 1000);

		dom_string_unref(s);
	}

	err = dom_element_get_attribute(ctx->n, corestring_dom_rowspan, &s);
	if (err != DOM_NO_ERR)
		return false;

	if (s != NULL) {
		const char *val = dom_string_data(s);

		/* Convert to a number, clamping to [0,65534] according to 4.9.11 */
		if ('0' <= val[0] && val[0] <= '9')
			box->rows = clamp(strtol(val, NULL, 10), 0, 65534);

		dom_string_unref(s);
	}

	css_display = ns_computed_display_static(box->style);

	/* Set box type from computed display */
	if ((css_computed_position(box->style) == CSS_POSITION_ABSOLUTE ||
	     css_computed_position(box->style) == CSS_POSITION_FIXED) &&
			(css_display == CSS_DISPLAY_INLINE ||
			 css_display == CSS_DISPLAY_INLINE_BLOCK ||
			 css_display == CSS_DISPLAY_INLINE_TABLE ||
			 css_display == CSS_DISPLAY_INLINE_FLEX ||
			 css_display == CSS_DISPLAY_INLINE_GRID)) {
		/* Special case for absolute positioning: make absolute inlines
		 * into inline block so that the boxes are constructed in an
		 * inline container as if they were not absolutely positioned.
		 * Layout expects and handles this. In a flex container they
		 * become blocks below, which are no items if positioned. */
		box->type = css_display == CSS_DISPLAY_INLINE_FLEX ||
				css_display == CSS_DISPLAY_INLINE_GRID ?
				BOX_INLINE_FLEX : BOX_INLINE_BLOCK;
	} else if (props.node_is_root) {
		/* Special case for root element: force it to BLOCK, or the
		 * rest of the layout will break. */
		box->type = BOX_BLOCK;
	} else {
		/* Normal mapping */
		box->type = box_map[ns_computed_display(box->style,
				props.node_is_root)];
		if (ns_computed_display(box->style, props.node_is_root) ==
				CSS_DISPLAY_TABLE_CAPTION) {
			box->type = BOX_BLOCK;
			box->flags |= TABLE_CAPTION;
		}

		if (props.containing_block->type == BOX_FLEX ||
		    props.containing_block->type == BOX_INLINE_FLEX) {
			/* Blockification */
			switch (box->type) {
			case BOX_INLINE_FLEX:
				box->type = BOX_FLEX;
				break;
			case BOX_INLINE:
			case BOX_INLINE_BLOCK:
				box->type = BOX_BLOCK;
				break;
			default:
				break;
			}
		}
	}

	{
		enum css_white_space_e space = props.parent_style == NULL ?
				CSS_WHITE_SPACE_NORMAL :
				css_computed_white_space(props.parent_style);

		if (space == CSS_WHITE_SPACE_NOWRAP ||
				space == CSS_WHITE_SPACE_PRE)
			box->flags |= KEEPS_OUTSIDE;
	}

	if (convert_special_elements(ctx->n,
				     ctx->content,
				     box,
				     convert_children) == false) {
		return false;
	}
	/* what is replaced has no rows */
	if (box->type == BOX_TABLE && (box->object != NULL || (box->flags &
			(IFRAME | IS_REPLACED | REPLACE_DIM)) != 0))
		box->type = BOX_BLOCK;
	/* Controls are inline blocks to these, whatever their display */
	if (box__containing_block_is_flex(&props)) {
		if (box->type == BOX_INLINE_BLOCK)
			box->type = BOX_BLOCK;
		else if (box->type == BOX_INLINE_FLEX)
			box->type = BOX_FLEX;
	}

	/* Handle the :before pseudo element (an inline's once it is on its
	 * line) */
	if (!(box->flags & IS_REPLACED) && box->type != BOX_INLINE) {
		box_construct_generate(ctx->n, ctx->content, box,
				box->styles->styles[CSS_PSEUDO_ELEMENT_BEFORE]);
	}

	if (box->type == BOX_NONE || (ns_computed_display(box->style,
			props.node_is_root) == CSS_DISPLAY_NONE &&
			props.node_is_root == false)) {
		css_select_results_destroy(styles);
		box->styles = NULL;
		box->style = NULL;

		/* Invalidate associated gadget, if any */
		if (box->gadget != NULL) {
			box->gadget->box = NULL;
			box->gadget = NULL;
		}

		/* An image that is fetched refers to the box, so it stays
		 * until what is around it goes */
		box->parent = props.containing_block;

		*convert_children = false;

		return true;
	}

	/* Attach DOM node to box */
	err = dom_node_set_user_data(ctx->n,
			corestring_dom___ns_key_box_node_data, box, NULL,
			(void *) &old_box);
	if (err != DOM_NO_ERR)
		return false;

	/* Attach box to DOM node */
	box->node = dom_node_ref(ctx->n);

	if (props.inline_container == NULL &&
			(box->type == BOX_INLINE ||
			 box->type == BOX_BR ||
			 box->type == BOX_INLINE_BLOCK ||
			 box->type == BOX_INLINE_FLEX ||
			 (box__style_is_float(box) &&
			  !box__containing_block_is_flex(&props))) &&
			props.node_is_root == false) {
		/* Found an inline child of a block without a current container
		 * (i.e. this box is the first child of its parent, or was
		 * preceded by block-level siblings) */
		assert(props.containing_block != NULL &&
				"Box must have containing block.");

		props.inline_container = box_create(NULL, NULL, false, NULL,
				NULL, NULL, NULL, ctx->content->bctx);
		if (props.inline_container == NULL)
			return false;

		props.inline_container->type = BOX_INLINE_CONTAINER;

		box_add_child(props.containing_block, props.inline_container);
	}

	/* Kick off fetch for any background image */
	if (css_computed_background_image(box->style, &bgimage_uri) ==
			CSS_BACKGROUND_IMAGE_IMAGE && bgimage_uri != NULL &&
			nsoption_bool(background_images) == true) {
		nsurl *url;
		nserror error;
		char *below = css_is_gradient(bgimage_uri) ?
				html_address_among_gradients(bgimage_uri) :
				NULL;

		/* TODO: we get a url out of libcss as a lwc string, but
		 *       earlier we already had it as a nsurl after we
		 *       nsurl_joined it.  Can this be improved?
		 *       For now, just making another nsurl. */
		if (below != NULL)
			error = nsurl_create(below, &url);
		else if (css_is_gradient(bgimage_uri))
			error = NSERROR_BAD_URL;	/* it needs no fetch */
		else
			error = nsurl_create(lwc_string_data(bgimage_uri),
					&url);
		free(below);
		if (error == NSERROR_OK) {
			/* Fetch image if we got a valid URL */
			if (html_fetch_object(ctx->content,
					      url,
					      box,
					      image_types,
					      true) == false) {
				nsurl_unref(url);
				return false;
			}
			nsurl_unref(url);
		}
	}

	fetch_mask(ctx->content, box);

	if (*convert_children)
		box->flags |= CONVERT_CHILDREN;

	if (box->type == BOX_INLINE || box->type == BOX_BR ||
			box->type == BOX_INLINE_FLEX ||
			box->type == BOX_INLINE_BLOCK) {
		/* Inline container must exist, as we'll have
		 * created it above if it didn't */
		assert(props.inline_container != NULL);

		box_add_child(props.inline_container, box);
		if (box->type == BOX_INLINE && !(box->flags & IS_REPLACED))
			box_construct_generate(ctx->n, ctx->content, box,
				box->styles->styles[CSS_PSEUDO_ELEMENT_BEFORE]);
	} else {
		if (ns_computed_display(box->style, props.node_is_root) ==
				CSS_DISPLAY_LIST_ITEM) {
			/* List item: compute marker */
			if (box_construct_marker(box, props.title, ctx,
					props.containing_block) == false)
				return false;
		}

		if (props.node_is_root == false &&
				box__containing_block_is_flex(&props) == false &&
				(css_computed_float(box->style) ==
				CSS_FLOAT_LEFT ||
				css_computed_float(box->style) ==
				CSS_FLOAT_RIGHT)) {
			/* Float: insert a float between the parent and box. */
			struct box *flt = box_create(NULL, NULL, false,
					props.href, props.target, props.title,
					NULL, ctx->content->bctx);
			if (flt == NULL)
				return false;

			if (css_computed_float(box->style) == CSS_FLOAT_LEFT)
				flt->type = BOX_FLOAT_LEFT;
			else
				flt->type = BOX_FLOAT_RIGHT;

			box_add_child(props.inline_container, flt);
			box_add_child(flt, box);
		} else {
			/* Non-floated block-level box: add to containing block
			 * if there is one. If we're the root box, then there
			 * won't be. */
			if (props.containing_block != NULL)
				box_add_child(props.containing_block, box);
		}
	}

	return true;
}


/** Construct an element's box, in the context of the box it is put into */
static bool
box_construct_element(struct box_construct_ctx *ctx, bool *convert_children)
{
	struct box_construct_props props;
	int *outer = ctx->content->bctx;
	bool ok;

	box_extract_properties(ctx->n, ctx->content, &props);
	if (props.containing_block != NULL)
		box_enter(ctx->content, props.containing_block);
	ok = construct_element(ctx, props, convert_children);
	free_properties(&props);
	ctx->content->bctx = outer;
	return ok;
}


/**
 * Complete construction of the box tree for an element.
 *
 * \param n        DOM node to construct for
 * \param content  Containing document
 *
 * This will be called after all children of an element have been processed
 */
static void box_construct_element_after(dom_node *n, html_content *content)
{
	struct box_construct_props props;
	struct box *box = box_for_node(n);

	assert(box != NULL);

	if (box->type == BOX_INLINE || box->type == BOX_BR) {
		/* Insert INLINE_END into containing block */
		struct box *inline_end;
		int *outer;
		dom_node *child;

		/* the :after pseudo element, before the inline's end */
		if (box->type == BOX_INLINE && !(box->flags & IS_REPLACED))
			box_construct_generate(n, content, box,
				box->styles->styles[CSS_PSEUDO_ELEMENT_AFTER]);

		child = dom_node_flat_first_child(n);
		if (child != NULL)
			dom_node_unref(child);

		if (child == NULL ? box->type != BOX_INLINE ||
				box->next == NULL ||
				(box->next->flags & GENERATED) == 0 :
				(box->flags & CONVERT_CHILDREN) == 0) {
			/* No children, nor anything generated on its line,
			 * or didn't want children converted */
			return;
		}

		box_extract_properties(n, content, &props);
		free_properties(&props);
		outer = box_enter(content, props.containing_block);
		if (props.inline_container == NULL) {
			/* Create inline container if we don't have one */
			props.inline_container = box_create(NULL, NULL, false,
					NULL, NULL, NULL, NULL, content->bctx);
			if (props.inline_container == NULL) {
				content->bctx = outer;
				return;
			}

			props.inline_container->type = BOX_INLINE_CONTAINER;

			box_add_child(props.containing_block,
					props.inline_container);
		}

		inline_end = box_create(NULL, box->style, false,
				box->href, box->target, box->title,
				box->id == NULL ? NULL :
				lwc_string_ref(box->id), content->bctx);
		if (inline_end != NULL) {
			inline_end->type = BOX_INLINE_END;

			assert(props.inline_container != NULL);

			box_add_child(props.inline_container, inline_end);

			box->inline_end = inline_end;
			inline_end->inline_end = box;
		}
		content->bctx = outer;
	} else if (!(box->flags & IS_REPLACED)) {
		/* Handle the :after pseudo element */
		box_construct_generate(n, content, box,
				box->styles->styles[CSS_PSEUDO_ELEMENT_AFTER]);
	}
}


/**
 * Find the next node in the DOM tree, completing element construction
 * where appropriate.
 *
 * \param n                 Current node
 * \param top               Node to stay within
 * \param content           Containing content
 * \param convert_children  Whether to consider children of \a n
 * \return Next node to process, or NULL if complete
 *
 * \note \a n will be unreferenced
 */
static dom_node *
next_node(dom_node *n, dom_node *top, html_content *content,
		bool convert_children)
{
	dom_node *next;

	if (convert_children) {
		next = dom_node_flat_first_child(n);
		if (next != NULL) {
			dom_node_unref(n);
			return next;
		}
	}

	while (n != NULL) {
		if (box_for_node(n) != NULL)
			box_construct_element_after(n, content);
		if (n == top)
			break;

		next = dom_node_flat_next_sibling(n);
		if (next != NULL) {
			dom_node_unref(n);
			return next;
		}

		next = dom_node_flat_parent(n);
		dom_node_unref(n);
		n = next;
	}
	if (n != NULL)
		dom_node_unref(n);

	return NULL;
}


/**
 * Apply the CSS text-transform property to given text for its ASCII chars.
 *
 * \param  s	string to transform
 * \param  len  length of s
 * \param  tt	transform type
 */
static void
box_text_transform(char *s, unsigned int len, enum css_text_transform_e tt)
{
	unsigned int i;
	if (len == 0)
		return;
	switch (tt) {
		case CSS_TEXT_TRANSFORM_UPPERCASE:
			for (i = 0; i < len; ++i)
				if ((unsigned char) s[i] < 0x80)
					s[i] = ascii_to_upper(s[i]);
			break;
		case CSS_TEXT_TRANSFORM_LOWERCASE:
			for (i = 0; i < len; ++i)
				if ((unsigned char) s[i] < 0x80)
					s[i] = ascii_to_lower(s[i]);
			break;
		case CSS_TEXT_TRANSFORM_CAPITALIZE:
			if ((unsigned char) s[0] < 0x80)
				s[0] = ascii_to_upper(s[0]);
			for (i = 1; i < len; ++i)
				if ((unsigned char) s[i] < 0x80 &&
						ascii_is_space(s[i - 1]))
					s[i] = ascii_to_upper(s[i]);
			break;
		default:
			break;
	}
}


/**
 * There is a space after a box, on its line
 *
 * One that an inline begins with is before that: layout knows of none at its
 * start, and one that a line begins with is not seen.
 *
 * \param keeps  The space is in what does not wrap: no line ends at it
 */
static void space_after(struct box *box, bool keeps)
{
	while (box != NULL && ((box->type == BOX_INLINE &&
			box->inline_end == NULL && box->object == NULL &&
			box->gadget == NULL &&
			(box->text == NULL || box->length == 0) &&
			(box->flags & (REPLACE_DIM | IFRAME | IS_REPLACED)) == 0) ||
			box->type == BOX_FLOAT_LEFT ||
			box->type == BOX_FLOAT_RIGHT ||
			lh__box_is_off_line(box)))
		box = box->prev;
	if (box != NULL) {
		/* of spaces that come together, the first counts */
		if (keeps && box->space == 0 && box->type == BOX_TEXT)
			box->flags |= KEEPS_OUTSIDE;
		box->space = UNKNOWN_WIDTH;
	}
}

/**
 * Construct the box tree for an XML text node.
 *
 * \param  ctx  Tree construction context
 * \return  true on success, false on memory exhaustion
 */
static bool construct_text(struct box_construct_ctx *ctx,
		struct box_construct_props props)
{
	struct box *box = NULL;
	dom_string *content;
	dom_exception err;

	assert(ctx->n != NULL);
	assert(props.containing_block != NULL);

	err = dom_characterdata_get_data(ctx->n, &content);
	if (err != DOM_NO_ERR || content == NULL)
		return false;

	if (dom_string_byte_length(content) == 0) {
		/* Templates mark places with these; a box would be a flex item */
		dom_string_unref(content);
		return true;
	}

	if (css_computed_white_space(props.parent_style) ==
			CSS_WHITE_SPACE_NORMAL ||
			css_computed_white_space(props.parent_style) ==
			CSS_WHITE_SPACE_NOWRAP) {
		char *text;

		size_t begins;	/* after the space it begins with */

		text = squash_whitespace(dom_string_data(content));
		begins = strspn(dom_string_data(content), " \n\r\t");

		dom_string_unref(content);

		if (text == NULL)
			return false;

		/* if the text is just a space, combine it with the preceding
		 * text node, if any */
		if (text[0] == ' ' && text[1] == 0) {
			if (props.inline_container != NULL) {
				assert(props.inline_container->last != NULL);

				space_after(props.inline_container->last,
						css_computed_white_space(
						props.parent_style) ==
						CSS_WHITE_SPACE_NOWRAP);
			}

			free(text);

			return true;
		}

		if (props.inline_container == NULL) {
			/* Child of a block without a current container
			 * (i.e. this box is the first child of its parent, or
			 * was preceded by block-level siblings) */
			props.inline_container = box_create(NULL, NULL, false,
					NULL, NULL, NULL, NULL, ctx->content->bctx);
			if (props.inline_container == NULL) {
				free(text);
				return false;
			}

			props.inline_container->type = BOX_INLINE_CONTAINER;

			box_add_child(props.containing_block,
					props.inline_container);
		}

		/** \todo Dropping const here is not clever */
		box = box_create(NULL,
				(css_computed_style *) props.parent_style,
				false, props.href, props.target, props.title,
				NULL, ctx->content->bctx);
		if (box == NULL) {
			free(text);
			return false;
		}

		box->type = BOX_TEXT;
		if (props.boxless != NULL)
			box->text_parent = dom_node_ref(props.boxless);
		box->text_node = dom_node_ref(ctx->n);
		box->text_from = begins;

		box->text = talloc_strdup(ctx->content->bctx, text);
		free(text);
		if (box->text == NULL)
			return false;

		box->length = strlen(box->text);

		/* strip ending space char off */
		if (box->length > 1 && box->text[box->length - 1] == ' ') {
			box->space = UNKNOWN_WIDTH;
			box->length--;
		}

		if (css_computed_text_transform(props.parent_style) !=
				CSS_TEXT_TRANSFORM_NONE)
			box_text_transform(box->text, box->length,
				css_computed_text_transform(
					props.parent_style));

		box_add_child(props.inline_container, box);

		if (box->text[0] == ' ') {
			box->length--;

			memmove(box->text, &box->text[1], box->length);

			if (box->prev != NULL)
				space_after(box->prev, css_computed_white_space(
						props.parent_style) ==
						CSS_WHITE_SPACE_NOWRAP);
		}
	} else {
		/* white-space: pre */
		char *text;
		size_t text_len = dom_string_byte_length(content);
		size_t i;
		char *current;
		enum css_white_space_e white_space =
				css_computed_white_space(props.parent_style);

		/* note: pre-wrap/pre-line are unimplemented */
		assert(white_space == CSS_WHITE_SPACE_PRE ||
				white_space == CSS_WHITE_SPACE_PRE_LINE ||
				white_space == CSS_WHITE_SPACE_PRE_WRAP);

		text = malloc(text_len + 1);
		if (text == NULL) {
			dom_string_unref(content);
			return false;
		}

		memcpy(text, dom_string_data(content), text_len);
		dom_string_unref(content);
		text[text_len] = '\0';

		/* TODO: Handle tabs properly */
		for (i = 0; i < text_len; i++)
			if (text[i] == '\t')
				text[i] = ' ';

		if (css_computed_text_transform(props.parent_style) !=
				CSS_TEXT_TRANSFORM_NONE)
			box_text_transform(text, strlen(text),
				css_computed_text_transform(
						props.parent_style));

		current = text;

		/* swallow a single leading new line */
		if (props.containing_block->flags & PRE_STRIP) {
			switch (*current) {
			case '\n':
				current++;
				break;
			case '\r':
				current++;
				if (*current == '\n')
					current++;
				break;
			}
			props.containing_block->flags &= ~PRE_STRIP;
		}

		do {
			size_t len = strcspn(current, "\r\n");

			char old = current[len];

			current[len] = 0;

			if (props.inline_container == NULL) {
				/* Child of a block without a current container
				 * (i.e. this box is the first child of its
				 * parent, or was preceded by block-level
				 * siblings) */
				props.inline_container = box_create(NULL, NULL,
						false, NULL, NULL, NULL, NULL,
						ctx->content->bctx);
				if (props.inline_container == NULL) {
					free(text);
					return false;
				}

				props.inline_container->type =
						BOX_INLINE_CONTAINER;

				box_add_child(props.containing_block,
						props.inline_container);
			}

			/** \todo Dropping const isn't clever */
			box = box_create(NULL,
				(css_computed_style *) props.parent_style,
				false, props.href, props.target, props.title,
				NULL, ctx->content->bctx);
			if (box == NULL) {
				free(text);
				return false;
			}

			box->type = BOX_TEXT;
			if (props.boxless != NULL)
				box->text_parent = dom_node_ref(props.boxless);
			box->text_node = dom_node_ref(ctx->n);
			box->text_from = current - text;

			box->text = talloc_strdup(ctx->content->bctx, current);
			if (box->text == NULL) {
				free(text);
				return false;
			}

			box->length = strlen(box->text);

			box_add_child(props.inline_container, box);

			current[len] = old;

			current += len;

			if (current[0] != '\0') {
				/* Linebreak: create new inline container */
				props.inline_container = box_create(NULL, NULL,
						false, NULL, NULL, NULL, NULL,
						ctx->content->bctx);
				if (props.inline_container == NULL) {
					free(text);
					return false;
				}

				props.inline_container->type =
						BOX_INLINE_CONTAINER;

				box_add_child(props.containing_block,
						props.inline_container);

				if (current[0] == '\r' && current[1] == '\n')
					current += 2;
				else
					current++;
			}
		} while (*current);

		free(text);
	}

	return true;
}


/** Construct the box of a text node, in the context of what it is put into */
static bool box_construct_text(struct box_construct_ctx *ctx)
{
	struct box_construct_props props;
	int *outer;
	bool ok;

	box_extract_properties(ctx->n, ctx->content, &props);
	outer = box_enter(ctx->content, props.containing_block);
	ok = construct_text(ctx, props);
	free_properties(&props);
	ctx->content->bctx = outer;
	return ok;
}


/**
 * Construct the boxes of a node and of those after it, as far as within top
 *
 * \param ctx  Context, which owns a reference to the first node in n
 */
static nserror construct_boxes(struct box_construct_ctx *ctx, dom_node *top)
{
	while (ctx->n != NULL) {
		bool convert_children = true, ok = true;
		dom_node_type type;

		if (dom_node_get_node_type(ctx->n, &type) != DOM_NO_ERR) {
			dom_node_unref(ctx->n);
			return NSERROR_DOM;
		}
		if (type == DOM_ELEMENT_NODE)
			ok = box_construct_element(ctx, &convert_children);
		else if (type == DOM_TEXT_NODE)
			ok = box_construct_text(ctx);
		if (ok == false) {
			dom_node_unref(ctx->n);
			return NSERROR_BOX_CONVERT;
		}
		ctx->n = next_node(ctx->n, top, ctx->content,
				convert_children);
	}
	return NSERROR_OK;
}


/* exported function documented in html/box_construct.h */
nserror box_make_tree(dom_node *root, html_content *c)
{
	STAGE(BOXES);
	struct box_construct_ctx ctx;
	nserror error;

	c->bctx = talloc_zero(0, int);
	if (c->bctx == NULL)
		return NSERROR_NOMEM;

	ctx.content = c;
	ctx.n = dom_node_ref(root);
	ctx.root_box = NULL;

	error = construct_boxes(&ctx, root);
	if (error != NSERROR_OK)
		return error;
	if (ctx.root_box == NULL || box_normalise_block(ctx.root_box,
			ctx.root_box, c) == false)
		return NSERROR_BOX_CONVERT;

	c->layout = ctx.root_box;
	c->layout->parent = NULL;
	return NSERROR_OK;
}


/* exported function documented in html/box_construct.h */
nserror box_make_contents(struct box *box, html_content *c)
{
	STAGE(BOXES);
	struct box_construct_ctx ctx;
	dom_html_element_type type;
	dom_node *first = NULL;

	ctx.content = c;
	ctx.n = NULL;
	ctx.root_box = c->layout;

	if (dom_html_element_get_tag_type(box->node, &type) == DOM_NO_ERR &&
			type == DOM_HTML_ELEMENT_TYPE_PRE)
		box->flags |= PRE_STRIP;

	box_construct_generate(box->node, c, box,
			box->styles->styles[CSS_PSEUDO_ELEMENT_BEFORE]);

	first = dom_node_flat_first_child(box->node);
	if (first == NULL) {
		box_construct_element_after(box->node, c);
	} else {
		nserror error;

		ctx.n = first;
		error = construct_boxes(&ctx, box->node);
		if (error != NSERROR_OK)
			return error;
	}

	return box_normalise_contents(box, c->layout, c) ? NSERROR_OK :
			NSERROR_BOX_CONVERT;
}


/* exported function documented in html/box_construct.h */
struct box *box_for_node(dom_node *n)
{
	struct box *box = NULL;
	dom_exception err;

	err = dom_node_get_user_data(n, corestring_dom___ns_key_box_node_data,
			(void *) &box);
	if (err != DOM_NO_ERR)
		return NULL;

	return box;
}

/* exported function documented in html/box_construct.h */
bool
box_extract_link(const html_content *content,
		 const dom_string *dsrel,
		 nsurl *base,
		 nsurl **result)
{
	char *s, *s1, *apos0 = 0, *apos1 = 0, *quot0 = 0, *quot1 = 0;
	unsigned int i, j, end;
	nserror error;
	const char *rel;

	rel = dom_string_data(dsrel);

	s1 = s = malloc(3 * strlen(rel) + 1);
	if (!s)
		return false;

	/* copy to s, removing white space and control characters */
	for (i = 0; rel[i] && ascii_is_space(rel[i]); i++)
		;
	for (end = strlen(rel);
	     (end != i) && ascii_is_space(rel[end - 1]);
	     end--)
		;
	for (j = 0; i != end; i++) {
		if ((unsigned char) rel[i] < 0x20) {
			; /* skip control characters */
		} else if (rel[i] == ' ') {
			s[j++] = '%';
			s[j++] = '2';
			s[j++] = '0';
		} else {
			s[j++] = rel[i];
		}
	}
	s[j] = 0;

	if (content->enable_scripting == false) {
		/* extract first quoted string out of "javascript:" link */
		if (strncmp(s, "javascript:", 11) == 0) {
			apos0 = strchr(s, '\'');
			if (apos0)
				apos1 = strchr(apos0 + 1, '\'');
			quot0 = strchr(s, '"');
			if (quot0)
				quot1 = strchr(quot0 + 1, '"');
			if (apos0 && apos1 &&
					(!quot0 || !quot1 || apos0 < quot0)) {
				*apos1 = 0;
				s1 = apos0 + 1;
			} else if (quot0 && quot1) {
				*quot1 = 0;
				s1 = quot0 + 1;
			}
		}
	}

	/* construct absolute URL */
	error = nsurl_join(base, s1, result);
	free(s);
	if (error != NSERROR_OK) {
		*result = NULL;
		return false;
	}

	return true;
}
