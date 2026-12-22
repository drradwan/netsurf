/*
 * Copyright 2026 Senfoni Authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 */

/**
 * \file
 * Declaration blocks, see declaration.h
 */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <dom/dom.h>
#include <libcss/libcss.h>

#include "utils/utf8.h"
#include "css/declaration.h"
#include "css/select.h"

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static void trim(const char **text, size_t *len)
{
	while (*len > 0 && is_space(**text)) {
		(*text)++;
		(*len)--;
	}
	while (*len > 0 && is_space((*text)[*len - 1]))
		(*len)--;
}

static bool is_custom(const char *name)
{
	return name[0] == '-' && name[1] == '-';
}

static struct nscss_declaration *find(const struct nscss_block *block,
		uint32_t property, const char *name)
{
	uint32_t i;

	for (i = 0; i < block->n; i++) {
		struct nscss_declaration *d = &block->declarations[i];

		if (property != NSCSS_UNKNOWN ? d->property == property :
				d->name != NULL && (is_custom(name) ?
				strcmp(d->name, name) :
				strcasecmp(d->name, name)) == 0)
			return d;
	}
	return NULL;
}

static void take_out(struct nscss_block *block, struct nscss_declaration *d)
{
	free(d->name);
	free(d->value);
	free(d->as);
	block->n--;
	memmove(d, d + 1, (block->n - (d - block->declarations)) * sizeof(*d));
}

/** Set a declaration, in its place if it is there; takes over the value */
static void put(struct nscss_block *block, uint32_t property, const char *name,
		const char *as, char *value, bool important)
{
	struct nscss_declaration *d = find(block, property, name);

	if (value == NULL)
		return;
	if (d != NULL && block->reading && d->important && !important) {
		free(value);
		return;
	}
	if (d != NULL && d->as != NULL && (as == NULL ||
			strcmp(as, d->as) != 0)) {
		/* The shorthand it came from is still written, for the others
		 * it sets: this one has to come after it */
		take_out(block, d);
		d = NULL;
	}
	if (d != NULL) {
		free(d->value);
		free(d->as);
		d->value = value;
		d->as = as != NULL ? strdup(as) : NULL;
		d->important = important;
		return;
	}
	d = realloc(block->declarations, (block->n + 1) * sizeof(*d));
	if (d == NULL) {
		free(value);
		return;
	}
	block->declarations = d;
	d += block->n++;
	d->property = property;
	d->name = property == NSCSS_UNKNOWN ? strdup(name) : NULL;
	d->value = value;
	d->as = as != NULL ? strdup(as) : NULL;
	d->important = important;
}

/* exported interface documented in css/declaration.h */
void nscss_block_add(struct nscss_block *block, uint32_t property,
		const char *name, const char *value, bool important)
{
	bool custom = property == CSS_PROPERTY_CUSTOM;

	/* A value that cannot be written is there, and empty */
	put(block, custom ? NSCSS_UNKNOWN : property, custom ? name : NULL,
			custom ? NULL : name, strdup(value != NULL ? value :
			""), important);
}

/** The text of a value as it was given, with single spaces */
static char *squash(const char *text, size_t len, bool lower)
{
	char *copy = malloc(len + 1), *to = copy;
	char quote = '\0';
	size_t i;

	if (copy == NULL)
		return NULL;
	for (i = 0; i < len; i++) {
		char c = text[i];

		if (quote != '\0') {
			if (c == quote)
				quote = '\0';
		} else if (c == '"' || c == '\'') {
			quote = c;
		} else if (is_space(c)) {
			if (to > copy && to[-1] == ' ')
				continue;
			c = ' ';
		} else if (lower && c >= 'A' && c <= 'Z') {
			c = c - 'A' + 'a';
		}
		*to++ = c;
	}
	*to = '\0';
	return copy;
}

/** What is being set, and the text it is set to */
struct setting {
	struct nscss_block *block;
	const char *text;	/**< For a property alone, or NULL */
	size_t len;
	bool important;
	bool any;
};

/** Whether a value is one word, which script reads back as it wrote it */
static bool is_word(const char *text, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		if (text[i] != '-' && !((text[i] | 0x20) >= 'a' &&
				(text[i] | 0x20) <= 'z'))
			return false;
	}
	return len > 0;
}

static css_error set_one(void *pw, uint32_t property, const char *name,
		const char *value, bool important)
{
	struct setting *s = pw;
	char *text = NULL;

	(void) important;	/* it is not part of what was parsed */
	if (property == CSS_PROPERTY_CUSTOM) {
		put(s->block, NSCSS_UNKNOWN, name, NULL, strndup(s->text,
				s->len), s->important);
		s->any = true;
		return CSS_OK;
	}
	if (name == NULL && s->text != NULL && property != CSS_PROP_FONT_FAMILY) {
		if (is_word(s->text, s->len))
			text = squash(s->text, s->len, true);
		else if (value == NULL || strncmp(value, "url(", 4) == 0 ||
				strncmp(value, "calc(", 5) == 0)
			text = squash(s->text, s->len, false);
	}
	if (text == NULL)
		text = strdup(value != NULL ? value : "");
	put(s->block, property, NULL, name, text, s->important);
	s->any = true;
	return CSS_OK;
}

/** Where one of some characters stands first, outside of quotes and brackets */
static size_t declaration_end(const char *text, size_t len, const char *ends)
{
	char quote = '\0';
	int depth = 0;
	size_t i;

	for (i = 0; i < len; i++) {
		char c = text[i];

		if (c == '\\') {
			i++;
		} else if (quote != '\0') {
			if (c == quote)
				quote = '\0';
		} else if (depth == 0 && strchr(ends, c) != NULL) {
			return i;
		} else if (c == '"' || c == '\'') {
			quote = c;
		} else if (c == '(' || c == '[' || c == '{') {
			depth++;
		} else if (c == ')' || c == ']' || c == '}') {
			if (depth > 0)
				depth--;
		} else if (c == '/' && i + 1 < len && text[i + 1] == '*') {
			for (i += 2; i + 1 < len && (text[i] != '*' ||
					text[i + 1] != '/'); i++)
				;
			i++;
		}
	}
	return len;
}

/**
 * A value with all closed that is open at its end (CSS Syntax 3, 5.4), so that
 * what is written behind it is not in it
 *
 * \return for the caller to free, or NULL if a bracket closes none, which no
 *         value may have, or there is no memory
 */
static char *close_value(const char *value, size_t len)
{
	/* A character opens one bracket at most; two for the end of a comment
	 * or a quote and for an escape, and the zero */
	char *text = malloc(2 * len + 8), *open = malloc(len + 1);
	char quote = '\0';
	size_t i, depth = 0;

	if (text == NULL || open == NULL) {
		free(text);
		free(open);
		return NULL;
	}
	memcpy(text, value, len);
	for (i = 0; i < len; i++) {
		char c = value[i];

		if (c == '\\') {
			if (++i < len)
				continue;
			/* Nothing is escaped: nothing in a string, else what
			 * stands for a character that is not known */
			len--;
			if (quote == '\0') {
				memcpy(text + len, "\xef\xbf\xbd", 3);
				len += 3;
			}
			break;
		} else if (quote != '\0') {
			if (c == quote)
				quote = '\0';
		} else if (c == '"' || c == '\'') {
			quote = c;
		} else if (c == '(' || c == '[' || c == '{') {
			open[depth++] = c == '(' ? ')' : c == '[' ? ']' : '}';
		} else if (c == ')' || c == ']' || c == '}') {
			if (depth == 0 || c != open[depth - 1]) {
				free(text);
				free(open);
				return NULL;
			}
			depth--;
		} else if (c == '/' && i + 1 < len && value[i + 1] == '*') {
			for (i += 2; i + 1 < len && (value[i] != '*' ||
					value[i + 1] != '/'); i++)
				;
			if (i + 1 >= len) {
				text[len++] = '*';
				text[len++] = '/';
				break;
			}
			i++;
		}
	}
	if (quote != '\0')
		text[len++] = quote;
	while (depth > 0)
		text[len++] = open[--depth];
	text[len] = '\0';
	free(open);
	return text;
}

/**
 * Take the escapes out of a name, in its place (CSS Syntax 3, 4.3.7)
 *
 * What takes their place is never longer.
 */
static void unescape(char *name)
{
	const char *from = name;
	char *to = name;

	while (*from != '\0') {
		uint32_t c = 0;
		int n;

		if (*from != '\\' || from[1] == '\0') {
			*to++ = *from++;
			continue;
		}
		from++;
		for (n = 0; n < 6 && isxdigit((unsigned char) *from); n++) {
			c = c * 16 + (*from <= '9' ? *from - '0' :
					(*from | 0x20) - 'a' + 10);
			from++;
		}
		if (n == 0) {
			*to++ = *from++;
			continue;
		}
		if (is_space(*from))
			from++;
		if (c == 0 || c > 0x10ffff || (c >= 0xd800 && c < 0xe000))
			c = 0xfffd;
		if (c >= 0xfffd && n < 3) {
			/* "\0" has no room for U+FFFD */
			*to++ = '?';
			continue;
		}
		to += utf8_from_ucs4(c, to);
	}
	*to = '\0';
}

/* exported interface documented in css/declaration.h */
bool nscss_block_set(struct nscss_block *block, const char *name,
		const char *value, size_t len, bool important)
{
	struct setting setting = { block, NULL, 0, important, false };
	css_stylesheet *sheet;
	uint32_t property;
	size_t name_len = strlen(name);
	char *text, *escaped = NULL, *closed;

	trim(&value, &len);
	if (is_custom(name)) {
		property = NSCSS_UNKNOWN;
		escaped = css_escape_ident(name, name_len);
		if (escaped == NULL)
			return false;
		name = escaped;
		name_len = strlen(name);
	} else if (css_property_find(name, name_len, &property) != CSS_OK) {
		return false;
	}
	/* The value must not be able to end the declaration, nor to go on */
	closed = declaration_end(value, len, "!;{}") != len ? NULL :
			close_value(value, len);
	if (closed != NULL) {
		value = closed;
		len = strlen(closed);
	}
	text = closed == NULL ? NULL : malloc(name_len + len + 2);
	if (text == NULL) {
		free(closed);
		free(escaped);
		return false;
	}
	memcpy(text, name, name_len);
	text[name_len] = ':';
	memcpy(text + name_len + 1, value, len);
	free(escaped);
	sheet = nscss_create_inline_style((const uint8_t *) text,
			name_len + 1 + len, "UTF-8", NULL, false);
	free(text);
	if (sheet == NULL) {
		free(closed);
		return false;
	}
	if (property < css_longhand_count() || property == NSCSS_UNKNOWN) {
		setting.text = value;
		setting.len = len;
	}
	css_stylesheet_inline_declarations(sheet, set_one, &setting);
	css_stylesheet_destroy(sheet);
	free(closed);
	return setting.any;
}

static const char *skip_comments(const char *text, size_t *len)
{
	trim(&text, len);
	while (*len >= 2 && text[0] == '/' && text[1] == '*') {
		const char *end = text + 2;

		while (end + 1 < text + *len && (end[0] != '*' ||
				end[1] != '/'))
			end++;
		end = end + 2 <= text + *len ? end + 2 : text + *len;
		*len -= end - text;
		text = end;
		trim(&text, len);
	}
	return text;
}

/* exported interface documented in css/declaration.h */
void nscss_block_read(struct nscss_block *block, const char *text, size_t len)
{
	block->reading = true;
	while (len > 0) {
		size_t whole = declaration_end(text, len, ";"), n = whole, name_len;
		const char *one = skip_comments(text, &n), *value;
		bool important = false;
		char name[256];

		text += whole < len ? whole + 1 : whole;
		len -= whole < len ? whole + 1 : whole;

		for (value = one; value < one + n && *value != ':'; value++) {
			if (*value == '\\' && value + 1 < one + n)
				value++;
		}
		if (value == one + n)
			continue;
		name_len = value - one;
		n -= name_len + 1;
		value++;
		while (name_len > 0 && is_space(one[name_len - 1]))
			name_len--;
		trim(&value, &n);
		if (name_len == 0 || name_len >= sizeof(name))
			continue;
		memcpy(name, one, name_len);
		name[name_len] = '\0';
		if (is_custom(name)) {
			unescape(name);
			name_len = strlen(name);
		}
		if (n == 0 && is_custom(name) == false)
			continue;

		if (n >= 10 && strncasecmp(value + n - 9, "important", 9) ==
				0) {
			size_t k = n - 9;

			while (k > 0 && is_space(value[k - 1]))
				k--;
			/* not within a bracket that is open */
			if (k > 0 && declaration_end(value, n, "!") == k - 1) {
				important = true;
				n = k - 1;
				trim(&value, &n);
			}
		}

		if (nscss_block_set(block, name, value, n, important) ==
				false) {
			uint32_t property;

			/* One that libcss knows had a value that is wrong */
			if (is_custom(name) == false && css_property_find(name,
					name_len, &property) != CSS_OK)
				put(block, NSCSS_UNKNOWN, name, NULL,
						close_value(value, n),
						important);
		}
	}
	block->reading = false;
}

/* exported interface documented in css/declaration.h */
void nscss_block_clear(struct nscss_block *block)
{
	while (block->n > 0)
		take_out(block, &block->declarations[block->n - 1]);
	free(block->declarations);
	block->declarations = NULL;
}

/* exported interface documented in css/declaration.h */
bool nscss_block_remove(struct nscss_block *block, const char *name)
{
	struct nscss_declaration *d;
	const uint8_t *longhands = NULL;
	uint32_t property, i, n;
	bool any = false;

	if (css_property_find(name, strlen(name), &property) != CSS_OK) {
		d = find(block, NSCSS_UNKNOWN, name);
		if (d != NULL)
			take_out(block, d);
		return d != NULL;
	}
	n = css_property_longhands(property, &longhands);
	for (i = 0; i < n; i++) {
		char *as;
		uint32_t k;

		d = find(block, longhands[i], NULL);
		if (d == NULL)
			continue;
		as = d->as;
		d->as = NULL;
		take_out(block, d);
		any = true;
		/* What is left of a shorthand with var() cannot be written: it
		 * goes with it, or all of it would be back */
		for (k = block->n; as != NULL && k-- > 0;) {
			d = &block->declarations[k];
			if (d->as != NULL && strcmp(d->as, as) == 0)
				take_out(block, d);
		}
		free(as);
	}
	return any;
}

/** The value of a property or shorthand, if all of it is there and alike */
static char *joined(const struct nscss_block *block, uint32_t property,
		bool *important)
{
	const uint8_t *longhands = NULL;
	const char *values[16];
	uint32_t i, n = css_property_longhands(property, &longhands);
	const char *as = NULL;
	bool first = false;

	for (i = 0; i < n; i++) {
		const struct nscss_declaration *d = find(block, longhands[i],
				NULL);

		if (d == NULL || (i > 0 && d->important != first))
			return NULL;
		if (i > 0 && (as == NULL) != (d->as == NULL))
			return NULL;
		first = d->important;
		as = d->as;
		if (as != NULL && strcmp(as, css_property_name(property)) != 0)
			return NULL;	/* known to the shorthand only */
		values[i] = d->value;
	}
	if (n == 0)
		return NULL;
	if (important != NULL)
		*important = first;
	if (as != NULL)
		return strdup(values[0]);
	return css_shorthand_text(property, values);
}

/* exported interface documented in css/declaration.h */
char *nscss_block_get(const struct nscss_block *block, const char *name,
		bool *important)
{
	const struct nscss_declaration *d;
	uint32_t property;

	if (important != NULL)
		*important = false;
	if (css_property_find(name, strlen(name), &property) == CSS_OK)
		return joined(block, property, important);

	d = find(block, NSCSS_UNKNOWN, name);
	if (d == NULL || is_custom(name) == false)
		return NULL;
	if (important != NULL)
		*important = d->important;
	return strdup(d->value);
}

/** Text that grows */
struct text {
	char *data;
	size_t len;
};

static void add(struct text *t, const char *more)
{
	size_t len = strlen(more);
	char *data = realloc(t->data, t->len + len + 1);

	if (data == NULL)
		return;
	memcpy(data + t->len, more, len + 1);
	t->data = data;
	t->len += len;
}

static void add_declaration(struct text *t, const char *name,
		const char *value, bool important)
{
	char *escaped = is_custom(name) ? css_escape_ident(name,
			strlen(name)) : NULL;

	if (t->len > 0)
		add(t, " ");
	add(t, escaped != NULL ? escaped : name);
	free(escaped);
	add(t, ": ");
	add(t, value);
	if (important)
		add(t, " !important");
	add(t, ";");
}

/* exported interface documented in css/declaration.h */
char *nscss_block_text(const struct nscss_block *block)
{
	struct text t = { NULL, 0 };
	bool *written = calloc(block->n + 1, sizeof(bool));
	uint32_t i, k, s;

	for (i = 0; written != NULL && i < block->n; i++) {
		const struct nscss_declaration *d = &block->declarations[i];
		char *value = NULL;

		if (written[i])
			continue;
		if (d->as != NULL) {
			add_declaration(&t, d->as, d->value, d->important);
			for (k = i; k < block->n; k++) {
				const char *as = block->declarations[k].as;

				written[k] |= as != NULL &&
						strcmp(as, d->as) == 0;
			}
			continue;
		}
		/* In the shorthand with the most properties that says it */
		for (s = css_longhand_count(); d->property != NSCSS_UNKNOWN &&
				s < css_property_count() && value == NULL;
				s++) {
			const uint8_t *longhands = NULL;
			uint32_t n = css_property_longhands(s, &longhands);

			for (k = 0; k < n && longhands[k] != d->property; k++)
				;
			if (k == n)
				continue;
			/* not if one of them was written already */
			for (k = 0; k < n; k++) {
				const struct nscss_declaration *part = find(
						block, longhands[k], NULL);

				if (part == NULL || written[part -
						block->declarations])
					break;
			}
			if (k < n)
				continue;
			value = joined(block, s, NULL);
			if (value == NULL)
				continue;
			add_declaration(&t, css_property_name(s), value,
					d->important);
			for (k = 0; k < n; k++)
				written[find(block, longhands[k], NULL) -
						block->declarations] = true;
		}
		if (value == NULL)
			add_declaration(&t, d->name != NULL ? d->name :
					css_property_name(d->property),
					d->value, d->important);
		free(value);
		written[i] = true;
	}
	free(written);
	return t.data != NULL ? t.data : strdup("");
}

static bool is_listed(const struct nscss_declaration *d)
{
	return d->property != NSCSS_UNKNOWN || is_custom(d->name);
}

/* exported interface documented in css/declaration.h */
uint32_t nscss_block_length(const struct nscss_block *block)
{
	uint32_t i, n = 0;

	for (i = 0; i < block->n; i++)
		n += is_listed(&block->declarations[i]);
	return n;
}

/* exported interface documented in css/declaration.h */
const char *nscss_block_item(const struct nscss_block *block, uint32_t index)
{
	uint32_t i;

	for (i = 0; i < block->n; i++) {
		const struct nscss_declaration *d = &block->declarations[i];

		if (is_listed(d) && index-- == 0)
			return d->name != NULL ? d->name :
					css_property_name(d->property);
	}
	return NULL;
}
