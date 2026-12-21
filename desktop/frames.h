/*
 * Copyright 2006 Richard Wilson <info@tinct.net>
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
 * Frame and frameset creation and manipulation (interface).
 */

#ifndef NETSURF_DESKTOP_FRAMES_H_
#define NETSURF_DESKTOP_FRAMES_H_

struct scrollbar_msg_data;
struct content_html_iframe;
struct content_html_frames;
struct dom_node;
struct box;
struct hlcache_handle;

/**
 * Create and open iframes for a browser window.
 *
 * \param bw The browser window to create iframes for.
 * \return NSERROR_OK or error code on faliure.
 */
nserror browser_window_create_iframes(struct browser_window *bw);

/**
 * Bring a browser window's iframes in step with its page's: a window for
 * an iframe that came, a new address for one whose src changed, none for
 * one that went. Once browser_window_create_iframes() has made them.
 *
 * \param bw The browser window whose page changed
 * \return NSERROR_OK or error code on faliure.
 */
nserror browser_window_sync_iframes(struct browser_window *bw);

/**
 * Give an iframe element just inserted into a page its window at once
 * (HTML, the iframe element's insertion steps), sent to its address
 *
 * \param bw    The browser window of the page
 * \param page  The page: its current content, or the one that loads
 * \param node  The iframe element
 */
nserror browser_window_iframe_inserted(struct browser_window *bw,
		struct hlcache_handle *page, struct dom_node *node);

/**
 * The window of an iframe element of a window's page, or NULL
 */
struct browser_window *browser_window_iframe_of(struct browser_window *bw,
		struct dom_node *node);

/**
 * Have a box show the window of its iframe element, if it has one
 */
void browser_window_iframe_show(struct browser_window *bw,
		struct dom_node *node, struct box *box);

/**
 * A box that goes no longer shows its frame's window, which stays
 */
void browser_window_iframe_hide(struct box *box);

/**
 * Free the windows of iframes that are no longer of a page of the window:
 * taken out, or of a page that loaded no further (stopped, failed)
 *
 * \return whether any went
 */
bool browser_window_prune_iframes(struct browser_window *bw);

/**
 * Recalculate iframe positions following a resize.
 *
 * \param bw The browser window to reposition iframes for
 */
void browser_window_recalculate_iframes(struct browser_window *bw);

/**
 * Invalidate an iframe causing a redraw.
 *
 * \param bw The browser window to invalidate
 */
nserror browser_window_invalidate_iframe(struct browser_window *bw);

/**
 * Destroy iframes opened in browser_window_create_iframes()
 *
 * \param bw The browser window to destroy iframes for.
 * \return NSERROR_OK
 */
nserror browser_window_destroy_iframes(struct browser_window *bw);

/**
 * Create and open a frameset for a browser window.
 *
 * \param[in,out] bw The browser window to create the frameset for
 * \return NSERROR_OK or error code on faliure
 */
nserror browser_window_create_frameset(struct browser_window *bw);

void browser_window_recalculate_frameset(struct browser_window *bw);
bool browser_window_frame_resize_start(struct browser_window *bw,
		browser_mouse_state mouse, int x, int y,
		browser_pointer_shape *pointer);
void browser_window_resize_frame(struct browser_window *bw, int x, int y);

void browser_window_scroll_callback(void *client_data,
		struct scrollbar_msg_data *scrollbar_data);


/**
 * Create, remove, and update browser window scrollbars
 *
 * \param  bw    The browser window
 */
void browser_window_handle_scrollbars(struct browser_window *bw);

#endif
