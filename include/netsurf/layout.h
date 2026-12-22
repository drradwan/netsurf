/*
 * Copyright 2016 Vincent Sanders <vince@netsurf-browser.org>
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
 *
 * Interface to platform-specific layout operation table.
 *
 * This table is part of the layout used to measure glyphs before
 * rendering, previously referred to as font functions.
 *
 * \note This is an old interface within the browser, it has been
 * broken out purely to make the API obvious not as an indication this
 * is the correct approach.
 */

#ifndef _NETSURF_LAYOUT_H_
#define _NETSURF_LAYOUT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct plot_font_style;
struct web_font;

/** A face of a web font, as a page declares it */
struct web_font_face {
	const char *name;	/**< family name font-family lists */
	/** the document whose text may take it: that of a style with the same
	 * fonts_of */
	const void *owner;
	int weight_min;		/**< the weights it is for, 1 to 1000, or 0 for
				 * those its font has */
	int weight_max;
	int stretch_min;	/**< the widths, in percent of the normal one */
	int stretch_max;
	bool italic;		/**< or oblique */
	/** first and last of the characters it is for; none: all */
	const uint32_t (*ranges)[2];
	size_t n_ranges;
	/** text needs its file; called in the middle of a layout */
	void (*want)(void *pw);
	void *pw;
};

struct gui_layout_table
{
	/**
	 * Measure the width of a string.
	 *
	 * \param[in] fstyle plot style for this text
	 * \param[in] string UTF-8 string to measure
	 * \param[in] length length of string, in bytes
	 * \param[out] width updated to width of string[0..length)
	 * \return NSERROR_OK and width updated or appropriate error
	 *          code on faliure
	 */
	nserror (*width)(const struct plot_font_style *fstyle, const char *string, size_t length, int *width);


	/**
	 * Find the position in a string where an x coordinate falls.
	 *
	 * \param[in] fstyle style for this text
	 * \param[in] string UTF-8 string to measure
	 * \param[in] length length of string, in bytes
	 * \param[in] x coordinate to search for
	 * \param[out] char_offset updated to offset in string of actual_x, [0..length]
	 * \param[out] actual_x updated to x coordinate of character closest to x
	 * \return NSERROR_OK and char_offset and actual_x updated or appropriate error code on faliure
	 */
	nserror (*position)(const struct plot_font_style *fstyle, const char *string, size_t length, int x, size_t *char_offset, int *actual_x);


	/**
	 * Find where to split a string to make it fit a width.
	 *
	 * \param[in] fstyle       style for this text
	 * \param[in] string       UTF-8 string to measure
	 * \param[in] length       length of string, in bytes
	 * \param[in] x            width available
	 * \param[out] char_offset updated to offset in string of actual_x, [1..length]
	 * \param[out] actual_x updated to x coordinate of character closest to x
	 * \return NSERROR_OK or appropriate error code on faliure
	 *
	 * On exit, char_offset indicates first character after split point.
	 *
	 * \note char_offset of 0 must never be returned.
	 *
	 *   Returns:
	 *     char_offset giving split point closest to x, where actual_x <= x
	 *   else
	 *     char_offset giving split point closest to x, where actual_x > x
	 *
	 * Returning char_offset == length means no split possible
	 */
	nserror (*split)(const struct plot_font_style *fstyle, const char *string, size_t length, int x, size_t *char_offset, int *actual_x);

	/**
	 * Declare a face of a web font (CSS @font-face), without its file.
	 *
	 * optional, may be NULL: web fonts are then ignored; the next four
	 * are there if this is.
	 *
	 * Text whose font-family lists the name takes the face whose weight and
	 * style come nearest, for each character of those that are for it. Once
	 * that is one without a file, its want() is called, once, and what comes
	 * next in font-family is taken until it has one.
	 *
	 * \param[in] face what the page says of it; copied
	 * \return the font, or NULL if memory ran out
	 */
	struct web_font *(*declare_font)(const struct web_font_face *face);

	/**
	 * Give a declared font its file.
	 *
	 * \param[in] data font file, copied if it is one
	 * \param[in] length byte length of data
	 * \return NSERROR_OK when the font can be used, else an error
	 */
	nserror (*give_font)(struct web_font *font, const uint8_t *data, size_t length);

	/** Give a declared font the file that another one has. */
	nserror (*share_font)(struct web_font *font, struct web_font *with);

	/** A declared font will have no file: text is to take others for it. */
	void (*fail_font)(struct web_font *font);

	/** Forget a declared font, which no text is to take any more. */
	void (*drop_font)(struct web_font *font);

	/**
	 * The ascent and descent of a font style, in pixels: where the
	 * baseline is in a line (CSS 2.1 10.8.1).
	 *
	 * optional, may be NULL: a share of the size is guessed then.
	 *
	 * \param[in] fstyle plot style for the font
	 * \param[out] ascent above the baseline
	 * \param[out] descent below the baseline
	 * \return NSERROR_OK, or an error when the font says nothing
	 */
	nserror (*metrics)(const struct plot_font_style *fstyle, int *ascent, int *descent);
};

#endif
