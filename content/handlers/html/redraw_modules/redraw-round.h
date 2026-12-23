/*
 * redraw-round.h — Boxes with rounded corners (CSS Backgrounds 3, 4)
 */

#ifndef NETSURF_HTML_REDRAW_ROUND_H
#define NETSURF_HTML_REDRAW_ROUND_H

#include <stdbool.h>
#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/plotters.h"
#include "netsurf/round_rect.h"
#include "css/utils.h"
#include "html/box.h"

/**
 * The shape of a border box, by the border-radius of a style
 *
 * \param edge         In target coordinates
 * \param left, right  Whether the box begins and ends there: an inline goes on
 *                     in the next line
 * \return whether any corner is round
 */
bool html_round_box(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, const struct rect *edge,
		float scale, bool left, bool right, struct round_rect *shape);

/** The shape within its sides, whose widths are by box_side */
void html_round_inside(const struct round_rect *shape, const int width[4],
		struct round_rect *inside);

/** Plot a border of such a box, each side in its colour */
bool html_redraw_round_border(const struct round_rect *shape,
		const struct box_border border[4], const int width[4],
		const struct rect *clip, const struct redraw_context *ctx);

/**
 * The shape for the background of a box that has a border
 *
 * Under an opaque border it ends before that does: it would show through the
 * edge of its curve.
 */
void html_round_background(const struct round_rect *shape,
		const struct box_border border[4], const int width[4],
		struct round_rect *background);

/** Begin what is seen only in a shape, if there is one: for html_round_end()
 *
 * \param clip  Nothing outside of this is plotted till then */
bool html_round_start(const struct round_rect *shape, const struct rect *clip,
		const struct redraw_context *ctx);
void html_round_end(bool started, const struct redraw_context *ctx);

/** How far the shadows of a style reach out of its box at most, in px */
int html_shadow_reach(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx);

/**
 * Plot the shadows of a box, the first of them last
 *
 * \param shape   For those outside its border box, for others its padding box
 * \param inside  Which of the two
 * \param clip    The plotter's, which these reach out of the box to
 */
bool html_redraw_shadows(const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx,
		const struct round_rect *shape, bool inside,
		const struct rect *clip, float scale,
		const struct redraw_context *ctx);

#endif
