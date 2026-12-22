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
 * Declaration blocks, as of a style attribute (CSSOM 6.6)
 *
 * A block holds the properties themselves: "margin: 1px" is four declarations,
 * which are one again when the block is written. What libcss does not know is
 * kept as it was written, so that nothing of an attribute gets lost.
 */

#ifndef NETSURF_CSS_DECLARATION_H
#define NETSURF_CSS_DECLARATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nscss_declaration {
	uint32_t property;	/**< Of libcss, or NSCSS_UNKNOWN */
	char *name;		/**< Of an unknown property, else NULL */
	char *value;
	char *as;		/**< If the value has var(): the property it is
				 * for, which can be a shorthand of this one,
				 * else NULL */
	bool important;
};
#define NSCSS_UNKNOWN UINT32_MAX

struct nscss_block {
	struct nscss_declaration *declarations;
	uint32_t n;
	bool reading;	/**< What is important prevails over what follows */
};

/** Read declarations into an empty block */
void nscss_block_read(struct nscss_block *block, const char *text, size_t len);

/** Empty a block */
void nscss_block_clear(struct nscss_block *block);

/**
 * Put a declaration into a block, at the end or in its place
 *
 * \return false if the value is not one for the property
 */
bool nscss_block_set(struct nscss_block *block, const char *name,
		const char *value, size_t len, bool important);

/** Add a declaration as libcss lists them, see css_declaration_fn */
void nscss_block_add(struct nscss_block *block, uint32_t property,
		const char *name, const char *value, bool important);

/** Take a property or the properties of a shorthand out */
bool nscss_block_remove(struct nscss_block *block, const char *name);

/**
 * The value of a property or shorthand, for the caller to free, or NULL
 *
 * \param important  Updated, if not NULL, with whether it is important
 */
char *nscss_block_get(const struct nscss_block *block, const char *name,
		bool *important);

/** Write a block, for the caller to free */
char *nscss_block_text(const struct nscss_block *block);

/** Number of known or custom properties, which script can list */
uint32_t nscss_block_length(const struct nscss_block *block);
const char *nscss_block_item(const struct nscss_block *block, uint32_t index);

#endif
