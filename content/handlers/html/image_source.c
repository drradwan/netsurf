/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/ascii.h"
#include "utils/corestrings.h"
#include "utils/nsurl.h"
#include "content/content_factory.h"

#include "html/box_construct.h"
#include "html/html.h"
#include "html/activation.h"
#include "html/image_source.h"
#include "html/private.h"

/* Safety limit: how deep the parentheses of a size may be nested; a page's own
 * have one or two. Fails if smaller, a size is taken for the default. */
#define SIZE_DEPTH 32

/** Text that is left to read */
struct text {
	const char *at;
	const char *end;
};

/** An image that srcset or src offers */
struct candidate {
	struct text url;
	float density;		/**< pixels for each CSS pixel; 1 if not told */
	float width;		/**< of the w descriptor, or 0 */
};

static void skip_space(struct text *t)
{
	while (t->at < t->end && ascii_is_space(*t->at))
		t->at++;
}

/* ── sizes ─────────────────────────────────────────────────────────────── */

/** A number, or a length in CSS pixels, within calc() and such */
struct value {
	float n;
	bool length;
};

static bool read_sum(html_content *html, struct text *t, struct value *v,
		int depth);

/** What one of a unit is in CSS pixels, or 0 for one that is none */
static float unit_px(html_content *html, const char *unit, size_t len)
{
	const float em = FIXTOFLT(html->unit_len_ctx.font_size_default);
	const float w = FIXTOFLT(html->media.width);
	const float h = FIXTOFLT(html->media.height);
	const struct {
		const char *name;
		float px;
	} units[] = {
		{ "px", 1 }, { "em", em }, { "rem", em }, { "ex", em / 2 },
		{ "ch", em / 2 }, { "vw", w / 100 }, { "vh", h / 100 },
		{ "vmin", fminf(w, h) / 100 }, { "vmax", fmaxf(w, h) / 100 },
		{ "in", 96 }, { "cm", 96 / 2.54f }, { "mm", 96 / 25.4f },
		{ "q", 96 / 101.6f }, { "pt", 96 / 72.0f }, { "pc", 16 }
	};
	size_t i;

	for (i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
		if (strlen(units[i].name) == len &&
				strncasecmp(units[i].name, unit, len) == 0)
			return units[i].px;
	}
	return 0;
}

/** A number as CSS writes it: strtof() also reads "inf", "0x10" and beyond the end */
static bool read_number(struct text *t, float *n)
{
	const char *p = t->at;
	float sign = 1, scale = 1;
	bool digits = false;
	double v = 0;

	if (p < t->end && (*p == '+' || *p == '-'))
		sign = *p++ == '-' ? -1 : 1;
	for (; p < t->end && ascii_is_digit(*p); p++, digits = true)
		v = v * 10 + (*p - '0');
	if (p + 1 < t->end && *p == '.' && ascii_is_digit(p[1])) {
		for (p++; p < t->end && ascii_is_digit(*p); p++, digits = true)
			v += (*p - '0') * (scale /= 10);
	}
	if (digits == false)
		return false;
	if (p < t->end && (*p == 'e' || *p == 'E')) {
		const char *e = p + 1;
		int exponent = 0, by = 1;

		if (e < t->end && (*e == '+' || *e == '-'))
			by = *e++ == '-' ? -1 : 1;
		if (e < t->end && ascii_is_digit(*e)) {
			for (; e < t->end && ascii_is_digit(*e); e++)
				if (exponent < 100)
					exponent = exponent * 10 + (*e - '0');
			v *= pow(10, by * exponent);
			p = e;
		}
	}
	*n = sign * v;
	t->at = p;
	return isfinite(*n);
}

static bool starts(struct text *t, const char *with)
{
	const size_t len = strlen(with);

	if ((size_t) (t->end - t->at) < len ||
			strncasecmp(t->at, with, len) != 0)
		return false;
	t->at += len;
	return true;
}

/** min(), max() or clamp(), after its parenthesis */
static bool read_choice(html_content *html, struct text *t, struct value *v,
		char kind, int depth)
{
	struct value all[3], next;
	int n = 0;

	do {
		if (read_sum(html, t, &next, depth) == false ||
				(n > 0 && next.length != all[0].length))
			return false;
		if (n == 0)
			*v = next;
		else if (kind == 'm')
			v->n = fminf(v->n, next.n);
		else if (kind == 'M')
			v->n = fmaxf(v->n, next.n);
		if (n < 3)
			all[n] = next;
		n++;
	} while (starts(t, ","));
	if (kind == 'c') {
		if (n != 3)
			return false;
		v->n = fmaxf(all[0].n, fminf(all[1].n, all[2].n));
	}
	return starts(t, ")");
}

static bool read_value(html_content *html, struct text *t, struct value *v,
		int depth)
{
	const char *unit;

	if (depth >= SIZE_DEPTH)
		return false;
	skip_space(t);
	if (starts(t, "calc(") || starts(t, "("))
		return read_sum(html, t, v, depth + 1) && starts(t, ")");
	if (starts(t, "min("))
		return read_choice(html, t, v, 'm', depth + 1);
	if (starts(t, "max("))
		return read_choice(html, t, v, 'M', depth + 1);
	if (starts(t, "clamp("))
		return read_choice(html, t, v, 'c', depth + 1);

	if (read_number(t, &v->n) == false)
		return false;
	for (unit = t->at; t->at < t->end && ascii_is_alpha(*t->at); t->at++)
		;
	v->length = t->at > unit;
	if (v->length) {
		float px = unit_px(html, unit, t->at - unit);

		if (px == 0)
			return false;
		v->n *= px;
	}
	return true;
}

static bool read_product(html_content *html, struct text *t, struct value *v,
		int depth)
{
	struct value next;

	if (read_value(html, t, v, depth) == false)
		return false;
	for (;;) {
		bool times;

		skip_space(t);
		times = starts(t, "*");
		if (times == false && starts(t, "/") == false)
			return true;
		if (read_value(html, t, &next, depth) == false ||
				(next.length && (times == false || v->length)))
			return false;
		if (times == false && next.n == 0)
			return false;
		v->n = times ? v->n * next.n : v->n / next.n;
		v->length |= next.length;
	}
}

static bool read_sum(html_content *html, struct text *t, struct value *v,
		int depth)
{
	struct value next;

	if (read_product(html, t, v, depth) == false)
		return false;
	for (;;) {
		bool plus;

		skip_space(t);
		plus = starts(t, "+");
		if (plus == false && starts(t, "-") == false)
			return true;
		if (read_product(html, t, &next, depth) == false ||
				next.length != v->length)
			return false;
		v->n += plus ? next.n : -next.n;
	}
}

/** The end of what comes before a comma outside parentheses */
static const char *next_comma(const char *at, const char *end)
{
	int depth = 0;

	for (; at < end && (*at != ',' || depth > 0); at++) {
		if (*at == '(')
			depth++;
		else if (*at == ')' && depth > 0)
			depth--;
	}
	return at;
}

/** How wide the image will be, in CSS pixels, as the sizes attribute has it */
static float source_size(html_content *html, dom_string *sizes)
{
	const char *at, *end;

	if (html->media.width == 0)
		html_get_dimensions(html);

	at = sizes != NULL ? dom_string_data(sizes) : "";
	end = at + (sizes != NULL ? dom_string_byte_length(sizes) : 0);
	while (at < end) {
		struct text one = { at, next_comma(at, end) }, size;
		struct value v;

		at = one.end < end ? one.end + 1 : end;
		skip_space(&one);
		while (one.end > one.at && ascii_is_space(one.end[-1]))
			one.end--;
		if (one.at == one.end)
			continue;

		/* its last word or function is the size */
		size.at = size.end = one.end;
		if (size.at[-1] == ')') {
			int depth = 0;

			do {
				size.at--;
				depth += (*size.at == ')') - (*size.at == '(');
			} while (depth > 0 && size.at > one.at);
		}
		while (size.at > one.at && ascii_is_space(size.at[-1]) == false &&
				size.at[-1] != ')')
			size.at--;
		one.end = size.at;

		if (read_value(html, &size, &v, 0) == false ||
				size.at != size.end || v.n < 0 ||
				isfinite(v.n) == false ||
				(v.length == false && v.n != 0))
			continue;
		if (one.at == one.end || html_media_matches(html, one.at,
				one.end - one.at))
			return v.n;
	}
	return FIXTOFLT(html->media.width);
}

/* ── srcset ────────────────────────────────────────────────────────────── */

/** Read one descriptor; false if it makes the candidate a wrong one */
static bool read_descriptor(struct text d, struct candidate *c, bool *density,
		bool *height)
{
	char kind = d.end[-1];
	const char *p;
	float n;

	d.end--;
	if (kind == 'w' || kind == 'h') {
		for (p = d.at; p < d.end; p++)
			if (ascii_is_digit(*p) == false)
				return false;
		if (read_number(&d, &n) == false || n <= 0)
			return false;
		if (kind == 'h') {
			if (*height || *density)
				return false;
			*height = true;
			return true;
		}
		if (c->width != 0 || *density)
			return false;
		c->width = n;
		return true;
	}
	if (kind != 'x' || c->width != 0 || *density || *height ||
			d.at == d.end || *d.at == '+' ||
			read_number(&d, &n) == false || d.at != d.end || n < 0)
		return false;
	c->density = n;
	*density = true;
	return true;
}

/** Read the next candidate of a srcset that is a right one */
static bool next_candidate(struct text *t, struct candidate *c)
{
	for (;;) {
		bool good = true, density = false, height = false;

		while (t->at < t->end && (ascii_is_space(*t->at) ||
				*t->at == ','))
			t->at++;
		if (t->at == t->end)
			return false;

		c->density = 1;
		c->width = 0;
		c->url.at = t->at;
		while (t->at < t->end && ascii_is_space(*t->at) == false)
			t->at++;
		c->url.end = t->at;
		if (c->url.end[-1] == ',') {
			while (c->url.end > c->url.at && c->url.end[-1] == ',')
				c->url.end--;
			return true;
		}

		for (;;) {
			struct text d;
			int depth = 0;

			skip_space(t);
			if (t->at == t->end || *t->at == ',')
				break;
			d.at = t->at;
			for (; t->at < t->end && (depth > 0 ||
					(ascii_is_space(*t->at) == false &&
					 *t->at != ',')); t->at++) {
				if (*t->at == '(')
					depth = 1;
				else if (*t->at == ')')
					depth = 0;
			}
			d.end = t->at;
			good = good && read_descriptor(d, c, &density, &height);
		}
		if (good && (height == false || c->width != 0))
			return true;
	}
}

/** Take a candidate that is better: the least dense that has all the pixels the
 * screen shows, or else the densest */
static void compare(struct candidate *best, bool *any,
		const struct candidate *c)
{
	const float screen = 1;	/* a CSS pixel is one of the screen */

	if (*any == false || (best->density < screen ?
			c->density > best->density :
			c->density >= screen && c->density < best->density))
		*best = *c;
	*any = true;
}

/**
 * Choose from a source set
 *
 * \param src  What src has, which is a candidate too, or NULL
 */
static bool choose_from(html_content *html, dom_string *srcset,
		dom_string *sizes, dom_string *src, struct candidate *best)
{
	struct candidate c;
	struct text t = { NULL, NULL };
	bool any = false, widths = false, one = false;
	float size = -1;

	if (srcset != NULL) {
		t.at = dom_string_data(srcset);
		t.end = t.at + dom_string_byte_length(srcset);
	}
	while (next_candidate(&t, &c)) {
		if (c.width != 0) {
			widths = true;
			if (size < 0)
				size = source_size(html, sizes);
			c.density = size > 0 ? c.width / size : HUGE_VALF;
		} else if (c.density == 1) {
			one = true;
		}
		compare(best, &any, &c);
	}
	if (src != NULL && dom_string_byte_length(src) > 0 &&
			widths == false && one == false) {
		c.url.at = dom_string_data(src);
		c.url.end = c.url.at + dom_string_byte_length(src);
		c.density = 1;
		c.width = 0;
		compare(best, &any, &c);
	}
	return any;
}

/* ── picture ───────────────────────────────────────────────────────────── */

static dom_string *get(dom_node *node, dom_string *name)
{
	dom_string *value = NULL;

	return dom_element_get_attribute(node, name, &value) == DOM_NO_ERR ?
			value : NULL;
}

/* exported interface documented in html/image_source.h */
bool html_element_is_named(dom_node *node, const char *name)
{
	dom_string *local = NULL;
	dom_node_type type;
	bool is;

	if (dom_node_get_node_type(node, &type) != DOM_NO_ERR ||
			type != DOM_ELEMENT_NODE ||
			dom_node_get_node_name(node, &local) != DOM_NO_ERR ||
			local == NULL)
		return false;
	is = strcasecmp(dom_string_data(local), name) == 0;
	dom_string_unref(local);
	return is;
}

/* exported interface documented in html/image_source.h */
dom_node *html_picture_of(dom_node *node)
{
	dom_node *parent = NULL;

	if (dom_node_get_parent_node(node, &parent) != DOM_NO_ERR ||
			parent == NULL)
		return NULL;
	if (html_element_is_named(parent, "picture"))
		return parent;
	dom_node_unref(parent);
	return NULL;
}

/** Whether images of a type can be shown here */
static bool is_shown_type(dom_string *type)
{
	const char *text = dom_string_data(type);
	size_t len;
	lwc_string *mime = NULL, *lower = NULL;
	bool shown = false;

	while (ascii_is_space(*text))
		text++;
	len = strcspn(text, "; \t\r\n\f");
	if (len == 0)
		return dom_string_byte_length(type) == 0;
	if (lwc_intern_string(text, len, &mime) != lwc_error_ok)
		return false;
	if (lwc_string_tolower(mime, &lower) == lwc_error_ok) {
		shown = content_factory_type_from_mime_type(lower) ==
				CONTENT_IMAGE;
		lwc_string_unref(lower);
	}
	lwc_string_unref(mime);
	return shown;
}

/** Choose from a source element, if it applies */
static bool choose_from_source(html_content *html, dom_node *source,
		dom_string **srcset, struct candidate *best)
{
	dom_string *media = get(source, corestring_dom_media);
	dom_string *type = get(source, corestring_dom_type);
	dom_string *sizes = NULL;
	bool found = false;

	*srcset = get(source, corestring_dom_srcset);
	if (*srcset != NULL &&
			(media == NULL || html_media_matches(html,
				dom_string_data(media),
				dom_string_byte_length(media))) &&
			(type == NULL || is_shown_type(type))) {
		sizes = get(source, corestring_dom_sizes);
		found = choose_from(html, *srcset, sizes, NULL, best);
	}
	if (sizes != NULL)
		dom_string_unref(sizes);
	if (type != NULL)
		dom_string_unref(type);
	if (media != NULL)
		dom_string_unref(media);
	if (found == false && *srcset != NULL) {
		dom_string_unref(*srcset);
		*srcset = NULL;
	}
	return found;
}

/* exported interface documented in html/image_source.h */
bool html_image_choose(html_content *html, dom_node *img, nsurl **url,
		float *density, dom_node **source)
{
	dom_node *picture = html_picture_of(img), *child = NULL;
	dom_string *src = get(img, corestring_dom_src);
	dom_string *srcset = NULL, *sizes = NULL, *address = NULL;
	bool any = src != NULL, found = false;
	struct candidate best = { .density = 1 };

	*url = NULL;
	*density = 1;
	if (source != NULL)
		*source = NULL;
	if (picture != NULL)
		dom_node_get_first_child(picture, &child);
	while (child != NULL && child != img && found == false) {
		dom_node *next = NULL;

		if (html_element_is_named(child, "source")) {
			found = choose_from_source(html, child, &srcset, &best);
			any = any || found;
			if (found && source != NULL)
				*source = dom_node_ref(child);
		}
		dom_node_get_next_sibling(child, &next);
		dom_node_unref(child);
		child = next;
	}
	if (child != NULL)
		dom_node_unref(child);
	if (picture != NULL)
		dom_node_unref(picture);

	if (found == false) {
		srcset = get(img, corestring_dom_srcset);
		sizes = get(img, corestring_dom_sizes);
		any = any || srcset != NULL;
		found = choose_from(html, srcset, sizes, src, &best);
	}
	if (found && dom_string_create((const uint8_t *) best.url.at,
			best.url.end - best.url.at, &address) == DOM_NO_ERR) {
		if (box_extract_link(html, address, html->base_url, url) ==
				false)
			*url = NULL;
		dom_string_unref(address);
		*density = best.density;
	}
	if (sizes != NULL)
		dom_string_unref(sizes);
	if (srcset != NULL)
		dom_string_unref(srcset);
	if (src != NULL)
		dom_string_unref(src);
	return any;
}

/* exported interface documented in html/image_source.h */
dom_node *html_image_sized_by(dom_node *img)
{
	dom_node *picture = html_picture_of(img), *source = NULL;
	html_content *html;
	bool width = false, height = false;
	nsurl *url;
	float density;

	if (picture == NULL)
		return dom_node_ref(img);
	dom_node_unref(picture);
	html = html_content_of_node(img);
	if (html == NULL)
		return dom_node_ref(img);
	html_image_choose(html, img, &url, &density, &source);
	if (url != NULL)
		nsurl_unref(url);
	if (source == NULL)
		return dom_node_ref(img);
	dom_element_has_attribute(source, corestring_dom_width, &width);
	dom_element_has_attribute(source, corestring_dom_height, &height);
	if (width || height)
		return source;
	dom_node_unref(source);
	return dom_node_ref(img);
}
