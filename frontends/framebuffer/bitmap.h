/*
 * Copyright 2015 Vincent Sanders <vince@netsurf-browser.h>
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

#ifndef NS_FB_BITMAP_H
#define NS_FB_BITMAP_H

extern struct gui_bitmap_table *framebuffer_bitmap_table;

struct nsfb_s;
struct nsfb_bbox_s;

bool framebuffer_bitmap_get_opaque(void *bitmap);

/**
 * A bitmap at another size, which is kept until the bitmap changes or goes
 *
 * \param bitmap         the bitmap
 * \param width          the size to have it at
 * \param height
 * \param screen_pixels  how many the screen has, for how much is kept
 * \param tiled          whether it is shown many times
 * \return it, which stays the callee's, or NULL if the caller better makes what is
 *         seen of it: it is larger than the screen, or changes all the time, or
 *         what this repaint shows leaves no room for it
 */
struct nsfb_s *framebuffer_bitmap_scaled(struct nsfb_s *bitmap, int width,
		int height, size_t screen_pixels, bool tiled);

/** A repaint begins: what the last ones showed may make room for what it does */
void framebuffer_bitmap_paint_begins(void);

/**
 * A part of a bitmap at another size
 *
 * \param part  what is wanted of the bitmap at that size
 * \return it, for the caller to free with nsfb_free(), or NULL
 */
struct nsfb_s *framebuffer_bitmap_scaled_part(struct nsfb_s *bitmap, int width,
		int height, const struct nsfb_bbox_s *part);

#endif /* NS_FB_BITMAP_H */
