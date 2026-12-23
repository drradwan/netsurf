/*
 * redraw-gradient.h — Gradients as backgrounds (CSS Images 3, 3)
 */

#ifndef NETSURF_HTML_REDRAW_GRADIENT_H
#define NETSURF_HTML_REDRAW_GRADIENT_H

#include <stdbool.h>
#include "utils/errors.h"
#include "netsurf/types.h"
#include "netsurf/plotters.h"
#include "css/utils.h"

/** The gradients that a style has for a background, or NULL */
lwc_string *html_background_gradients(const css_computed_style *style);

/** The address among those gradients, as a string to free(), or NULL */
char *html_address_among_gradients(const lwc_string *gradients);

/**
 * Plot the gradients of a style, the last of them first
 *
 * \param area   Where the background is placed: they are as large as that, but
 *               for background-size
 * \param clip   Nothing outside is plotted
 * \param scale  Of lengths
 * \param above  Those above the address among them, or all; else those below
 */
bool html_redraw_gradients(const lwc_string *gradients,
		const css_computed_style *style,
		const css_unit_ctx *unit_len_ctx, const struct rect *area,
		const struct rect *clip, float scale, bool above,
		const struct redraw_context *ctx);

#endif
