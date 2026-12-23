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
 * Processing for html content object operations.
 */

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <nsutils/time.h>

#include "utils/utils.h"
#include "utils/corestrings.h"
#include "utils/config.h"
#include "utils/log.h"
#include "utils/nsoption.h"
#include "netsurf/content.h"
#include "netsurf/misc.h"
#include "content/hlcache.h"
#include "content/llcache.h"
#include "content/content.h"
#include "content/request.h"
#include "css/utils.h"
#include "desktop/scrollbar.h"
#include "desktop/gui_internal.h"

#include "html/html.h"
#include "html/private.h"
#include "html/transform.h"
#include "html/interaction.h"
#include "html/box.h"
#include "html/box_inspect.h"
#include "html/object.h"
#include "html/image_events.h"
#include "html/html_save.h"

/* break reference loop */
static void html_object_refresh(void *p);

/**
 * Retrieve objects used by HTML document
 *
 * \param h  Content to retrieve objects from
 * \param n  Pointer to location to receive number of objects
 * \return Pointer to list of objects
 */
struct content_html_object *html_get_objects(hlcache_handle *h, unsigned int *n)
{
	html_content *c = (html_content *) hlcache_handle_get_content(h);

	assert(c != NULL);
	assert(n != NULL);

	*n = c->num_objects;

	return c->object_list;
}

/**
 * Handle object fetching or loading failure.
 *
 * \param  box         box containing object which failed to load
 * \param  content     document of type CONTENT_HTML
 * \param  background  the object was the background image for the box
 */

static void
html_object_failed(struct box *box, html_content *content, bool background)
{
	if (background && box != NULL)
		box->background = NULL;	/* it may have been shown early */
	if (background || box == NULL)
		return;

	/* Clear IS_REPLACED so the box renders its children (fallback content)
	 * instead of trying to render the failed object.  CSS2.1 requires
	 * <object> fallback children to display when the object fails. */
	box->flags &= ~IS_REPLACED;
	if (box->flags & PENDING_DIM)
		box->flags &= ~(REPLACE_DIM | PENDING_DIM);
	box->object = NULL;

	/* Invalidate ancestor widths so layout recomputes from children. */
	{
		struct box *b;
		for (b = box; b; b = b->parent)
			b->max_width = UNKNOWN_MAX_WIDTH;
	}

	/* Trigger a full reformat so fallback children get proper layout.
	 * A simple redraw is not enough — the box may have 0 dimensions
	 * from the initial layout (replaced element with no content). */
	if (content->base.status == CONTENT_STATUS_READY ||
			content->base.status == CONTENT_STATUS_DONE) {
		content__reformat(&content->base, false,
				content->base.available_width,
				content->base.available_height);
	}
}

/**
 * Whether an image that came is as high as its attributes made us expect
 */
static bool has_expected_ratio(const struct box *box)
{
	const int width = content_get_width(box->object);
	const int height = content_get_height(box->object);
	css_fixed ratio_width, ratio_height, value;
	css_unit unit;
	int64_t shown, expected;

	if ((box->flags & RATIO_HINT) == 0)
		return true;	/* the page says so, whatever the image is */
	if (width <= 0 || height <= 0 || css_computed_aspect_ratio(box->style,
			&ratio_width, &ratio_height) !=
			CSS_ASPECT_RATIO_RATIO || ratio_width <= 0)
		return false;
	css_computed_width(box->style, &value, &unit);
	if (unit != CSS_UNIT_PX)
		value = INTTOFIX(width);

	/* A pixel is what rounding makes of the same proportions */
	shown = (int64_t) FIXTOINT(value) * height / width;
	expected = (int64_t) FIXTOINT(value) * ratio_height / ratio_width;
	return shown - expected <= 1 && expected - shown <= 1;
}

/**
 * Update a box whose content has completed rendering.
 */

static void
html_object_done(struct box *box,
		 hlcache_handle *object,
		 bool background)
{
	struct box *b;

	if (background) {
		box->background = object;
		return;
	}

	box->object = object;

	if ((box->flags & RATIO_DIM) && has_expected_ratio(box) == false)
		box->flags &= ~(REPLACE_DIM | RATIO_DIM);
	if (box->flags & PENDING_DIM)
		box->flags &= ~(REPLACE_DIM | PENDING_DIM);

	/* Normalise the box type, now it has been replaced. */
	switch (box->type) {
	case BOX_TABLE:
		box->type = BOX_BLOCK;
		break;
	default:
		/* TODO: Any other box types need mapping? */
		break;
	}

	if (!(box->flags & REPLACE_DIM)) {
		/* invalidate parent min, max widths */
		for (b = box; b; b = b->parent)
			b->max_width = UNKNOWN_MAX_WIDTH;

		/* delete any clones of this box */
		while (box->next && (box->next->flags & CLONE)) {
			/* box_free_box(box->next); */
			box->next = box->next->next;
		}
	}
}


/**
 * Callback for hlcache_handle_retrieve() for objects with no box.
 */
static nserror
html_object_nobox_callback(hlcache_handle *object,
			   const hlcache_event *event,
			   void *pw)
{
	struct content_html_object *chobject = pw;

	switch (event->type) {
	case CONTENT_MSG_ERROR:
		hlcache_handle_release(object);

		chobject->content = NULL;
		break;

	default:
		break;
	}

	return NSERROR_OK;
}


/** Lay the document out with the objects that arrived (scheduled callback) */
void html_object_layout(void *pw)
{
	html_content *c = pw;

	guit->misc->schedule(-1, html_object_layout, c);
	if (c->base.status == CONTENT_STATUS_READY ||
	    c->base.status == CONTENT_STATUS_DONE)
		content__reformat(&c->base, false, c->base.available_width,
				c->base.available_height);
}

/**
 * Have the document laid out once for all the objects that arrive about now
 *
 * The content allows itself the next layout a multiple of the time after the
 * last that the last one took (see html_reformat), so that layout cannot
 * crowd out everything else however many objects there are.
 */
static void html_object_layout_soon(html_content *c)
{
	uint64_t now;
	int wait = 0;

	nsu_getmonotonic_ms(&now);
	if (c->base.reformat_time > now)
		wait = c->base.reformat_time - now;
	guit->misc->schedule(wait, html_object_layout, c);
}


/** Fire an object element's load or error (scheduled callback) */
static void html_object_tell(void *pw)
{
	struct content_html_object *o = pw;
	dom_string *event = o->event;
	dom_node *node = o->node;

	if (event == NULL || node == NULL)
		return;
	o->event = NULL;
	/* a handler can free the object, with a new data or a new page */
	dom_node_ref(node);
	fire_generic_dom_event(event, node, false, false);
	dom_node_unref(node);
	dom_string_unref(event);
}

/** The element an object's box is for, when it is told of loads */
static struct dom_node *html_object_element(struct box *box, bool background)
{
	dom_html_element_type type;

	if (background || box == NULL || box->node == NULL)
		return NULL;
	if (dom_html_element_get_tag_type(box->node, &type) != DOM_NO_ERR ||
			type != DOM_HTML_ELEMENT_TYPE_OBJECT)
		return NULL;
	return dom_node_ref(box->node);
}

/**
 * Have an object element told that its data came or did not, once the
 * script that is running ends (HTML, the object element: queue an element
 * task to fire load or error)
 */
static void html_object_will_tell(struct content_html_object *o, bool loaded)
{
	/* boxes get their element after html_fetch_object() */
	if (o->node == NULL)
		o->node = html_object_element(o->box, o->background);
	if (o->node == NULL || o->event != NULL)
		return;
	o->event = dom_string_ref(loaded ? corestring_dom_load :
			corestring_dom_error);
	guit->misc->schedule(0, html_object_tell, o);
}

/** Forget an object's element and the event it was to hear */
static void html_object_forget_node(struct content_html_object *o)
{
	guit->misc->schedule(-1, html_object_tell, o);
	if (o->event != NULL) {
		dom_string_unref(o->event);
		o->event = NULL;
	}
	if (o->node != NULL) {
		dom_node_unref(o->node);
		o->node = NULL;
	}
	if (o->document != NULL) {
		dom_node_unref(o->document);
		o->document = NULL;
	}
}

/** An object is complete or failed. Its own event is scheduled before this, as the
 * page's load comes after it. */
static void html_object_arrived(html_content *c, struct content_html_object *o)
{
	o->loading = false;
	if (o->active) {
		o->active = false;
		html_fetch_ended(c);
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);
	}
}


/** Have the area of a box that is to be drawn again be where that shows */
static void as_it_shows(const html_content *c, struct box *box,
		union content_msg_data *data)
{
	struct rect r = { data->redraw.x, data->redraw.y,
			data->redraw.x + data->redraw.width,
			data->redraw.y + data->redraw.height };

	box_transform_to_page(&c->unit_len_ctx, box, NULL, 1, &r);
	data->redraw.x = r.x0;
	data->redraw.y = r.y0;
	data->redraw.width = r.x1 - r.x0;
	data->redraw.height = r.y1 - r.y0;
}

/** Have all of a box's background drawn again */
static void redraw_background(html_content *c, struct box *box)
{
	union content_msg_data data;
	int x, y;

	if (c->base.status == CONTENT_STATUS_LOADING ||
			c->had_initial_layout == false || !box_visible(box))
		return;
	if (box->parent == NULL || box->parent->parent == NULL) {
		/* That of html or body can be the canvas's (CSS 2.1 14.2) */
		data.redraw.x = data.redraw.y = 0;
		data.redraw.width = max(c->base.width, c->base.available_width);
		data.redraw.height = max(c->base.height,
				c->base.available_height);
	} else {
		box_coords(box, &x, &y);
		data.redraw.x = x - box->border[LEFT].width;
		data.redraw.y = y - box->border[TOP].width;
		data.redraw.width = box->border[LEFT].width +
				box->padding[LEFT] + box->width +
				box->padding[RIGHT] + box->border[RIGHT].width;
		data.redraw.height = box->border[TOP].width +
				box->padding[TOP] + box->height +
				box->padding[BOTTOM] +
				box->border[BOTTOM].width;
		as_it_shows(c, box, &data);
	}
	content_broadcast(&c->base, CONTENT_MSG_REDRAW, &data);
}


/** Give an object that came to its box, for what it is there */
static void object_done(const struct content_html_object *o,
		hlcache_handle *object)
{
	if (o->mask)
		o->box->mask = object;
	else
		html_object_done(o->box, object, o->background);
}

/** Have a box without an object that did not come */
static void object_failed(const struct content_html_object *o, html_content *c)
{
	if (o->mask && o->box != NULL)
		o->box->mask = NULL;	/* it hides all */
	else
		html_object_failed(o->box, c, o->background);
}


/** Whether the box of an object shows it already, though it was still loading */
static bool is_shown_early(const struct content_html_object *o,
		const hlcache_handle *object)
{
	return o->early && object == (o->mask ? o->box->mask : o->background ?
			o->box->background : o->box->object);
}


/**
 * Where a part of an image that changed is on the page, along one side
 *
 * Scaled pixels are made of some, so those next to the part change too.
 *
 * \param at    where it begins in the image, updated
 * \param size  how long it is, updated
 * \param own   the size of the image
 * \param shown the size it is shown at
 */
static void scale_changed(int *at, int *size, int own, int shown)
{
	const int64_t from = *at > 0 ? *at - 1 : 0;
	const int64_t to = (int64_t) *at + *size + 1;

	*at = from * shown / own;
	*size = (to * shown + own - 1) / own - *at;
	if (*size > shown - *at)
		*size = shown - *at;
}


/**
 * Callback for hlcache_handle_retrieve() for objects with a box.
 */
static nserror
html_object_callback(hlcache_handle *object,
		     const hlcache_event *event,
		     void *pw)
{
	struct content_html_object *o = pw;
	html_content *c = (html_content *) o->parent;
	union content_msg_data changed;	/* what of it is to be drawn again */
	bool early = false;
	bool all = false;	/* of a background, wherever it shows */
	int x, y;
	struct box *box;

	box = o->box;

	if (o->retired) {
		/* Waits to be released: only answer what must be answered */
		if (event->type == CONTENT_MSG_GETTHREAD) {
			*(event->data.jsthread) = NULL;
		} else if (event->type == CONTENT_MSG_GETDIMS) {
			*(event->data.getdims.viewport_width) =
					content__get_width(&c->base);
			*(event->data.getdims.viewport_height) =
					content__get_height(&c->base);
		} else if (event->type == CONTENT_MSG_DONE) {
			o->loading = false;
		} else if (event->type == CONTENT_MSG_ERROR) {
			hlcache_handle_release(object);
			o->content = NULL;
			o->loading = false;
		}
		return NSERROR_OK;
	}

	switch (event->type) {
	case CONTENT_MSG_LOADING:
		/* An HTTP error is a failed load: the object shows its
		 * fallback content (HTML, the object element) */
		if (content_get_http_code(object) != 0 &&
		    (content_get_http_code(object) < 200 ||
		     content_get_http_code(object) > 299)) {
			NSLOG(netsurf, INFO, "object %s: status %ld",
			      nsurl_access(hlcache_handle_get_url(object)),
			      content_get_http_code(object));
			hlcache_handle_release(object);
			o->content = NULL;
			html_object_will_tell(o, false);
			html_object_arrived(c, o);
			object_failed(o, c);
			break;
		}
		if (c->base.status != CONTENT_STATUS_LOADING && c->bw != NULL)
			content_open(object,
					c->bw, &c->base,
					box->object_params);
		/* One that others had loading may have told of itself */
		if (content_get_type(object) != CONTENT_IMAGE ||
				content_get_status(object) !=
				CONTENT_STATUS_LOADING ||
				content_get_width(object) <= 0 ||
				content_get_height(object) <= 0)
			break;
		changed.redraw.x = changed.redraw.y = 0;
		changed.redraw.width = content_get_width(object);
		changed.redraw.height = content_get_height(object);
		goto shown_early;

	case CONTENT_MSG_READY:
		if (content_can_reformat(object)) {
			/* TODO: avoid knowledge of box internals here */
			content_reformat(object, false,
					box->max_width != UNKNOWN_MAX_WIDTH ?
							box->width : 0,
					box->max_width != UNKNOWN_MAX_WIDTH ?
							box->height : 0);

			/* Adjust parent content for new object size */
			object_done(o, object);
			if (o->background == false &&
					(box->flags & REPLACE_DIM) == 0)
				c->layout_wanted = true;
			/* A background has no say in the layout */
			if (o->background == false && (c->base.status ==
					CONTENT_STATUS_READY ||
					c->base.status == CONTENT_STATUS_DONE))
				html_object_layout_soon(c);
		}
		break;

	case CONTENT_MSG_DONE:
		html_object_will_tell(o, true);
		html_object_arrived(c, o);

		if (is_shown_early(o, object)) {
			/* It has its place: only what it shows is new */
			early = all = true;
			changed.redraw.x = changed.redraw.y = 0;
			changed.redraw.width = content_get_width(object);
			changed.redraw.height = content_get_height(object);
			goto redraw;
		}
		object_done(o, object);
		if (o->mask)
			redraw_background(c, box);
		if (o->background == false && (box->flags & REPLACE_DIM) == 0)
			c->layout_wanted = true;

		if (c->base.status != CONTENT_STATUS_LOADING &&
				box->flags & REPLACE_DIM) {
			union content_msg_data data;

			if (c->had_initial_layout == false) {
				break;
			}

			if (!box_visible(box))
				break;

			box_coords(box, &x, &y);

			data.redraw.x = x + box->padding[LEFT];
			data.redraw.y = y + box->padding[TOP];
			data.redraw.width = box->width;
			data.redraw.height = box->height;
			as_it_shows(c, box, &data);

			content_broadcast(&c->base, CONTENT_MSG_REDRAW, &data);
		} else if (c->base.status != CONTENT_STATUS_LOADING &&
				!(box->flags & REPLACE_DIM) &&
				(box->flags & IS_REPLACED)) {
			/* Non-REPLACE_DIM replaced elements (e.g. <object>
			 * without explicit width/height) need a reformat
			 * so the layout picks up intrinsic dimensions from
			 * the now-loaded content. */
			html_object_layout_soon(c);
		}
		break;

	case CONTENT_MSG_ERROR:
		hlcache_handle_release(object);

		o->content = NULL;

		html_object_will_tell(o, false);
		html_object_arrived(c, o);

		object_failed(o, c);
		if (o->early && o->background)
			redraw_background(c, box);

		break;

	case CONTENT_MSG_EARLY:
		changed = event->data;
shown_early:
		if (is_shown_early(o, object) == false) {
			/* The first that is known of it is its size */
			o->early = true;
			all = true;
			object_done(o, object);
			if (o->background == false &&
					(box->flags & REPLACE_DIM) == 0) {
				c->layout_wanted = true;
				if (c->base.status != CONTENT_STATUS_LOADING)
					html_object_layout_soon(c);
			}
		}
		goto redraw;
	case CONTENT_MSG_REDRAW:
		changed = event->data;
redraw:
		if (c->base.status != CONTENT_STATUS_LOADING) {
			union content_msg_data data = changed;

			if (c->had_initial_layout == false) {
				break;
			}

			if (!box_visible(box))
				break;

			box_coords(box, &x, &y);

			if (o->mask) {
				redraw_background(c, box);
				break;
			}
			if (object == box->background) {
				/* Redraw request is for background */
				css_fixed hpos = 0, vpos = 0;
				css_unit hunit = CSS_UNIT_PX;
				css_unit vunit = CSS_UNIT_PX;
				int width = box->padding[LEFT] + box->width +
						box->padding[RIGHT];
				int height = box->padding[TOP] + box->height +
						box->padding[BOTTOM];
				int css_w, css_h;
				int t, h, l, w;
				css_fixed size;
				css_unit unit;

				/* All of it, if it is shown more than once or at
				 * another size, or for the first time */
				if (all ||
						css_computed_background_repeat(
						box->style) !=
						CSS_BACKGROUND_REPEAT_NO_REPEAT ||
						css_computed_background_size(
						box->style, &size, &unit,
						&size, &unit) !=
						CSS_BACKGROUND_SIZE_AUTO) {
					redraw_background(c, box);
					break;
				}

				/* Need to know background-position */
				css_computed_background_position(box->style,
						&hpos, &hunit, &vpos, &vunit);

				/* Get dimensions in CSS pixels. */
				css_w = content_get_width(box->background);
				css_h = content_get_height(box->background);

				/* Get dimensions in device pixels. */
				w = html_object_width(&c->unit_len_ctx,
						box->background);
				h = html_object_height(&c->unit_len_ctx,
						box->background);

				/* Scale redraw area from CSS to device pixels,
				 * rounding start down and the end up. */
				if (css_w != 0 && css_w != w) {
					int x0 = data.redraw.x * w / css_w;
					int x1 = ((data.redraw.x +
							data.redraw.width) *
							w + css_w - 1) / css_w;
					data.redraw.x = x0;
					data.redraw.width = x1 - x0;
				}
				if (css_h != 0 && css_h != h) {
					int y0 = data.redraw.y * h / css_h;
					int y1 = ((data.redraw.y +
							data.redraw.height) *
							h + css_h - 1) / css_h;
					data.redraw.y = y0;
					data.redraw.height = y1 - y0;
				}

				if (hunit == CSS_UNIT_PCT) {
					l = (width - w) * hpos / INTTOFIX(100);
				} else {
					l = FIXTOINT(css_unit_len2device_px(
							box->style,
							&c->unit_len_ctx,
							hpos, hunit));
				}

				if (vunit == CSS_UNIT_PCT) {
					t = (height - h) * vpos / INTTOFIX(100);
				} else {
					t = FIXTOINT(css_unit_len2device_px(
							box->style,
							&c->unit_len_ctx,
							vpos, vunit));
				}

				data.redraw.x += l;
				data.redraw.y += t;

				/* Add offset to box */
				data.redraw.x += x;
				data.redraw.y += y;

			} else {
				/* Non-background case */
				int w = content_get_width(object);
				int h = content_get_height(object);

				if (w != 0 && box->width != w) {
					/* Not showing image at intrinsic
					 * width; need to scale the redraw
					 * request area. */
					scale_changed(&data.redraw.x,
							&data.redraw.width,
							w, box->width);
				}

				if (h != 0 && box->height != h) {
					/* Not showing image at intrinsic
					 * height; need to scale the redraw
					 * request area. */
					scale_changed(&data.redraw.y,
							&data.redraw.height,
							h, box->height);
				}

				data.redraw.x += x + box->padding[LEFT];
				data.redraw.y += y + box->padding[TOP];
			}
			as_it_shows(c, box, &data);

			content_broadcast(&c->base, CONTENT_MSG_REDRAW, &data);
		}
		break;

	case CONTENT_MSG_REFRESH:
		if (content_get_type(object) == CONTENT_HTML) {
			/* only for HTML objects */
			guit->misc->schedule(event->data.delay * 1000,
					html_object_refresh, o);
		}

		break;

	case CONTENT_MSG_LINK:
		/* Don't care about favicons that aren't on top level content */
		break;

	case CONTENT_MSG_GETTHREAD:
		/* Objects don't have JS threads */
		*(event->data.jsthread) = NULL;
		break;

	case CONTENT_MSG_GETDIMS:
		*(event->data.getdims.viewport_width) =
				content__get_width(&c->base);
		*(event->data.getdims.viewport_height) =
				content__get_height(&c->base);
		break;

	case CONTENT_MSG_SCROLL:
		if (box->scroll_x != NULL)
			scrollbar_set(box->scroll_x, event->data.scroll.x0,
					false);
		if (box->scroll_y != NULL)
			scrollbar_set(box->scroll_y, event->data.scroll.y0,
					false);
		break;

	case CONTENT_MSG_DRAGSAVE:
	{
		union content_msg_data msg_data;
		if (event->data.dragsave.content == NULL)
			msg_data.dragsave.content = object;
		else
			msg_data.dragsave.content =
					event->data.dragsave.content;

		content_broadcast(&c->base, CONTENT_MSG_DRAGSAVE, &msg_data);
	}
		break;

	case CONTENT_MSG_SAVELINK:
	case CONTENT_MSG_POINTER:
	case CONTENT_MSG_SELECTMENU:
	case CONTENT_MSG_GADGETCLICK:
		/* These messages are for browser window layer.
		 * we're not interested, so pass them on. */
		content_broadcast(&c->base, event->type, &event->data);
		break;

	case CONTENT_MSG_CARET:
	{
		union html_focus_owner focus_owner;
		focus_owner.content = box;

		switch (event->data.caret.type) {
		case CONTENT_CARET_REMOVE:
		case CONTENT_CARET_HIDE:
			html_set_focus(c, HTML_FOCUS_CONTENT, focus_owner,
					true, 0, 0, 0, NULL);
			break;
		case CONTENT_CARET_SET_POS:
			html_set_focus(c, HTML_FOCUS_CONTENT, focus_owner,
					false, event->data.caret.pos.x,
					event->data.caret.pos.y,
					event->data.caret.pos.height,
					event->data.caret.pos.clip);
			break;
		}
	}
		break;

	case CONTENT_MSG_DRAG:
	{
		html_drag_type drag_type = HTML_DRAG_NONE;
		union html_drag_owner drag_owner;
		drag_owner.content = box;

		switch (event->data.drag.type) {
		case CONTENT_DRAG_NONE:
			drag_type = HTML_DRAG_NONE;
			drag_owner.no_owner = true;
			break;
		case CONTENT_DRAG_SCROLL:
			drag_type = HTML_DRAG_CONTENT_SCROLL;
			break;
		case CONTENT_DRAG_SELECTION:
			drag_type = HTML_DRAG_CONTENT_SELECTION;
			break;
		}
		html_set_drag_type(c, drag_type, drag_owner,
				event->data.drag.rect);
	}
		break;

	case CONTENT_MSG_SELECTION:
	{
		html_selection_type sel_type;
		union html_selection_owner sel_owner;

		if (event->data.selection.selection) {
			sel_type = HTML_SELECTION_CONTENT;
			sel_owner.content = box;
		} else {
			sel_type = HTML_SELECTION_NONE;
			sel_owner.none = true;
		}
		html_set_selection(c, sel_type, sel_owner,
				event->data.selection.read_only);
	}
		break;

	default:
		break;
	}

	if (c->base.status == CONTENT_STATUS_READY &&
	    c->base.active == 0 &&
	    (event->type == CONTENT_MSG_LOADING ||
	     event->type == CONTENT_MSG_DONE ||
	     event->type == CONTENT_MSG_ERROR)) {
		/* all objects have arrived */
		content__reformat(&c->base, false, c->base.available_width,
				c->base.available_height);
		content_set_done(&c->base);
	} else if (nsoption_bool(incremental_reflow) &&
		   event->type == CONTENT_MSG_DONE &&
		   early == false &&
		   box != NULL &&
		   !(box->flags & REPLACE_DIM) &&
		   (c->base.status == CONTENT_STATUS_READY ||
		    c->base.status == CONTENT_STATUS_DONE)) {
		/* 1) the configuration option to reflow pages while
		 *      objects are fetched is set
		 * 2) an object is newly fetched & converted,
		 * 3) the box's dimensions need to change due to being replaced
		 * 4) the object's parent HTML is ready for reformat,
		 */
		uint64_t ms_now;
		nsu_getmonotonic_ms(&ms_now);
		if (ms_now > c->base.reformat_time) {
			/* The time since the previous reformat is
			 *  more than the configured minimum time
			 *  between reformats so reformat the page to
			 *  display newly fetched objects
			 */
			content__reformat(&c->base,
					  false,
					  c->base.available_width,
					  c->base.available_height);
		}
	}

	return NSERROR_OK;
}


/**
 * Start a fetch for an object required by a page, replacing an existing object.
 *
 * \param  object          Object to replace
 * \param  url             URL of object to fetch (copied)
 * \return  true on success, false on memory exhaustion
 */
static bool html_replace_object(struct content_html_object *object, nsurl *url)
{
	html_content *c;
	hlcache_child_context child;
	html_content *page;
	nserror error;

	assert(object != NULL);
	assert(object->box != NULL);

	c = (html_content *) object->parent;

	child.charset = c->encoding;
	child.quirks = c->base.quirks;

	if (object->content != NULL) {
		/* remove existing object */
		if (content_get_status(object->content) != CONTENT_STATUS_DONE) {
			html_fetch_ended(c);
			NSLOG(netsurf, INFO, "%d fetches active",
			      c->base.active);
		}

		hlcache_handle_release(object->content);
		object->content = NULL;

		object->box->object = NULL;
	}

	/* initialise fetch */
	error = hlcache_handle_retrieve(url, HLCACHE_RETRIEVE_SNIFF_TYPE,
			content_get_url(&c->base), NULL,
			html_object_callback, object, &child,
			object->permitted_types,
			&object->content);

	if (error != NSERROR_OK)
		return false;

	for (page = c; page != NULL; page = page->page) {
		page->base.active++;
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);

		page->base.status = CONTENT_STATUS_READY;
	}

	return true;
}

/**
 * schedule callback for object refresh
 */
static void html_object_refresh(void *p)
{
	struct content_html_object *object = p;
	nsurl *refresh_url;

	assert(content_get_type(object->content) == CONTENT_HTML);

	refresh_url = content_get_refresh_url(object->content);

	/* Ignore if refresh URL has gone
	 * (may happen if fetch errored) */
	if (refresh_url == NULL)
		return;

	content_invalidate_reuse_data(object->content);

	if (!html_replace_object(object, refresh_url)) {
		/** \todo handle memory exhaustion */
	}
}


/* exported interface documented in html/object.h */
nserror html_object_open_objects(html_content *html, struct browser_window *bw)
{
	struct content_html_object *object, *next;

	for (object = html->object_list; object != NULL; object = next) {
		next = object->next;

		if (object->content == NULL || object->box == NULL)
			continue;

		if (content_get_type(object->content) == CONTENT_NONE)
			continue;

		content_open(object->content,
			     bw,
			     &html->base,
			     object->box->object_params);
	}
	return NSERROR_OK;
}


/* exported interface documented in html/object.h */
nserror html_object_abort_objects(html_content *htmlc)
{
	struct content_html_object *object;

	for (object = htmlc->object_list;
	     object != NULL;
	     object = object->next) {
		if (object->content == NULL)
			continue;

		switch (content_get_status(object->content)) {
		case CONTENT_STATUS_DONE:
			/* already loaded: do nothing */
			break;

		case CONTENT_STATUS_READY:
			hlcache_handle_abort(object->content);
			/* Active count will be updated when
			 * html_object_callback receives
			 * CONTENT_MSG_DONE from this object
			 */
			break;

		default:
			if (object->box != NULL &&
					is_shown_early(object, object->content)) {
				if (object->mask)
					object->box->mask = NULL;
				else if (object->background)
					object->box->background = NULL;
				else
					object->box->object = NULL;
			}
			hlcache_handle_abort(object->content);
			hlcache_handle_release(object->content);
			object->content = NULL;
			html_object_arrived(htmlc, object);
			break;

		}
	}

	return NSERROR_OK;
}


/* exported interface documented in html/object.h */
nserror html_object_close_objects(html_content *html)
{
	struct content_html_object *object, *next;

	for (object = html->object_list; object != NULL; object = next) {
		next = object->next;

		if (object->content == NULL || object->box == NULL)
			continue;

		if (content_get_type(object->content) == CONTENT_NONE)
			continue;

		if (content_get_type(object->content) == CONTENT_HTML) {
			guit->misc->schedule(-1, html_object_refresh, object);
		}

		content_close(object->content);
	}
	return NSERROR_OK;
}


/** Release the retired objects of a html content (scheduled callback) */
static void html_object_free_retired(void *pw)
{
	html_content *html = pw;
	struct content_html_object **link = &html->object_list;

	while (*link != NULL) {
		struct content_html_object *victim = *link;

		if (victim->retired == false) {
			link = &victim->next;
			continue;
		}

		*link = victim->next;
		html->num_objects--;

		if (victim->content != NULL) {
			if (content_get_type(victim->content) != CONTENT_NONE) {
				content_close(victim->content);
			}
			hlcache_handle_release(victim->content);
		}
		html_object_forget_node(victim);
		nsurl_unref(victim->url);
		free(victim);
	}
}


/* exported interface documented in html/object.h */
void html_object_retire_objects(html_content *html, bool flagged_only)
{
	struct content_html_object *object;
	bool any = false;

	for (object = html->object_list;
	     object != NULL;
	     object = object->next) {
		if (object->box == NULL)
			continue; /* fetched for no box, or retired before */

		if (flagged_only) {
			struct box *box = object->box->parent;

			while (box != NULL && (box->flags & REMAKE) == 0)
				box = box->parent;
			if (box == NULL)
				continue;
		}

		if (object->active) {
			object->active = false;
			html_fetch_ended(html);
		}
		guit->misc->schedule(-1, html_object_refresh, object);
		object->box = NULL;
		object->retired = any = true;
	}

	if (any)
		guit->misc->schedule(0, html_object_free_retired, html);
}


/* exported interface documented in html/object.h */
void html_object_await(html_content *html)
{
	struct content_html_object *object;

	for (object = html->object_list;
	     object != NULL;
	     object = object->next) {
		if (object->box != NULL && object->loading &&
				object->active == false) {
			object->active = true;
			html->base.active++;
		}
	}
}


/* exported interface documented in html/object.h */
void html_object_show_kept(html_content *html)
{
	struct content_html_object *object;

	for (object = html->object_list;
	     object != NULL;
	     object = object->next) {
		if (object->kept == false)
			continue;
		object->kept = false;
		if (object->box != NULL && object->content != NULL &&
				(object->loading == false || object->early))
			object_done(object, object->content);
	}
}


/**
 * Give a new box the object of a replaced one that asked for the same
 *
 * A document stays the same document, with what script did to it (Acid3's
 * tests 74 and 79 use an object's after the page changed around it).
 */
static bool html_object_keep(html_content *c, nsurl *url, struct box *box,
		content_type permitted_types, bool background)
{
	struct content_html_object **link, *object;

	for (link = &c->object_list; *link != NULL; link = &(*link)->next) {
		object = *link;
		if (object->retired && object->content != NULL &&
				object->permitted_types == permitted_types &&
				nsurl_compare(object->url, url,
						NSURL_WITH_FRAGMENT))
			break;
	}
	if (*link == NULL)
		return false;

	object = *link;
	*link = object->next;
	object->next = c->object_list;
	c->object_list = object;

	object->retired = false;
	object->kept = true;
	object->box = box;
	object->background = background;
	object->mask = false;
	if (object->node != NULL) {
		/* an element that heard its load does not again */
		dom_node *node = html_object_element(box, background);
		if (node != NULL) {
			dom_node_unref(object->node);
			object->node = node;
		}
	}
	if (object->loading && c->converting) {
		object->active = true;
		c->base.active++;
	}
	return true;
}


/* exported interface documented in html/object.h */
nserror html_object_free_objects(html_content *html)
{
	guit->misc->schedule(-1, html_object_free_retired, html);
	guit->misc->schedule(-1, html_object_layout, html);

	while (html->object_list != NULL) {
		struct content_html_object *victim = html->object_list;

		if (victim->content != NULL) {
			NSLOG(netsurf, INFO, "object %p", victim->content);

			if (content_get_type(victim->content) == CONTENT_HTML) {
				guit->misc->schedule(-1, html_object_refresh, victim);
			}
			hlcache_handle_release(victim->content);
		}

		html->object_list = victim->next;
		html_object_forget_node(victim);
		nsurl_unref(victim->url);
		free(victim);
	}
	return NSERROR_OK;
}


/* exported interface documented in html/object.h */
bool
html_fetch_object(html_content *c,
		  nsurl *url,
		  struct box *box,
		  content_type permitted_types,
		  bool background)
{
	struct content_html_object *object;
	hlcache_handle_callback object_callback;
	hlcache_child_context child;
	nserror error;

	/* If we've already been aborted, don't bother attempting the fetch */
	if (c->aborted)
		return true;

	if (box != NULL && html_object_keep(c, url, box, permitted_types,
			background))
		return true;

	child.charset = c->encoding;
	child.quirks = c->base.quirks;

	object = calloc(1, sizeof(struct content_html_object));
	if (object == NULL) {
		return false;
	}

	if (box == NULL) {
		object_callback = html_object_nobox_callback;
	} else {
		object_callback = html_object_callback;
	}

	object->parent = (struct content *) c;
	object->next = NULL;
	object->content = NULL;
	object->box = box;
	object->permitted_types = permitted_types;
	object->background = background;
	object->mask = false;
	object->url = nsurl_ref(url);
	object->loading = true;

	if (box != NULL && background == false &&
			permitted_types == CONTENT_IMAGE)
		object->content = html_image_take(c, url, object_callback,
				object);
	if (object->content != NULL) {
		if (content_can_reformat(object->content))
			content_reformat(object->content, false, 0, 0);
		object->loading = false;
		object->kept = true;	/* shown once the boxes are made */
		object->next = c->object_list;
		c->object_list = object;
		c->num_objects++;
		return true;
	}

	error = hlcache_handle_retrieve(url,
					HLCACHE_RETRIEVE_SNIFF_TYPE |
					LLCACHE_RETRIEVE_NO_ERROR_PAGES,
					content_get_url(&c->base),
					NULL,
					object_callback,
					object,
					&child,
					object->permitted_types,
					&object->content);
	if (error != NSERROR_OK) {
		html_object_forget_node(object);
		nsurl_unref(object->url);
		free(object);
		return error != NSERROR_NOMEM;
	}

	/* add to content object list */
	object->next = c->object_list;
	c->object_list = object;

	c->num_objects++;
	if (box != NULL && c->converting) {
		object->active = true;
		c->base.active++;
		NSLOG(netsurf, INFO, "%d fetches active", c->base.active);
	}

	return true;
}


/**
 * Convert an object's natural dimension to device pixels.
 *
 * \param unit_len_ctx  Length conversion context.
 * \param object        The object the dimension is from.
 * \param size          The natural dimension.
 * \return the dimension in device pixels.
 */
static int html_object__size_to_device_px(
		const css_unit_ctx *unit_len_ctx,
		struct hlcache_handle *object,
		int size)
{
	if (content_get_type(object) != CONTENT_IMAGE) {
		return size;
	}

	return FIXTOINT(FROUND(css_unit_len2device_px(NULL, unit_len_ctx,
			INTTOFIX(size), CSS_UNIT_PX)));
}

/* format fact; CSS 2.1 10.3.2 and 10.6.2: a replaced element without
 * natural dimensions, such as a document, is 300px by 150px */
#define DOCUMENT_OBJECT_WIDTH 300
#define DOCUMENT_OBJECT_HEIGHT 150

/* exported interface documented in html/object.h */
bool html_object_is_document(struct hlcache_handle *object)
{
	content_type type = content_get_type(object);

	return type == CONTENT_HTML || type == CONTENT_TEXTPLAIN;
}

/** A document object's default dimension, in device pixels */
static int html_object__document_px(const css_unit_ctx *unit_len_ctx,
		int css_px)
{
	return FIXTOINT(FROUND(css_unit_len2device_px(NULL, unit_len_ctx,
			INTTOFIX(css_px), CSS_UNIT_PX)));
}

/* exported interface documented in html/object.h */
int html_object_width(const css_unit_ctx *unit_len_ctx,
		struct hlcache_handle *object)
{
	if (html_object_is_document(object))
		return html_object__document_px(unit_len_ctx,
				DOCUMENT_OBJECT_WIDTH);
	return html_object__size_to_device_px(unit_len_ctx, object,
			content_get_width(object));
}

/* exported interface documented in html/object.h */
int html_object_height(const css_unit_ctx *unit_len_ctx,
		struct hlcache_handle *object)
{
	if (html_object_is_document(object))
		return html_object__document_px(unit_len_ctx,
				DOCUMENT_OBJECT_HEIGHT);
	return html_object__size_to_device_px(unit_len_ctx, object,
			content_get_height(object));
}


/* exported interface documented in html/object.h */
int html_box_object_width(const css_unit_ctx *unit_len_ctx,
		const struct box *box)
{
	return html_image_css_px(html_object_width(unit_len_ctx, box->object),
			box->image_density);
}

/* exported interface documented in html/object.h */
int html_box_object_height(const css_unit_ctx *unit_len_ctx,
		const struct box *box)
{
	return html_image_css_px(html_object_height(unit_len_ctx, box->object),
			box->image_density);
}


/* exported interface documented in html/object.h */
struct dom_document *html_object_get_document(struct dom_node *element,
		struct nsurl *client)
{
	struct content_html_object *o;
	html_content *html = NULL;
	dom_document *owner = NULL;

	if (dom_node_get_owner_document(element, &owner) != DOM_NO_ERR ||
			owner == NULL)
		return NULL;
	dom_node_get_user_data(owner,
			corestring_dom___ns_key_html_content_data, &html);
	dom_node_unref(owner);
	if (html == NULL)
		return NULL;

	for (o = html->object_list; o != NULL; o = o->next) {
		if (o->node != element || o->retired || o->loading ||
				o->content == NULL)
			continue;
		/* another site's document is not the page's to see */
		if (!request_same_origin(client,
				hlcache_handle_get_url(o->content)))
			return NULL;
		if (content_get_type(o->content) == CONTENT_HTML)
			return html_get_document(o->content);
		if (o->document == NULL)
			o->document = content_xml_document(o->content);
		return o->document;
	}
	return NULL;
}

/* exported interface documented in html/object.h */
bool html_fetch_mask(html_content *c, nsurl *url, struct box *box)
{
	if (html_fetch_object(c, url, box, CONTENT_IMAGE, true) == false)
		return false;
	/* no fetch began for an address of an unknown kind: then the first one
	 * is another box's, or the background of this one */
	if (c->object_list != NULL && c->object_list->box == box &&
			c->object_list->background && nsurl_compare(
			c->object_list->url, url, NSURL_WITH_FRAGMENT))
		c->object_list->mask = true;
	return true;
}
