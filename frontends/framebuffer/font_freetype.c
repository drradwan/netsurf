/*
 * Copyright 2005 James Bursa <bursa@users.sourceforge.net>
 *           2008 Vincent Sanders <vince@simtec.co.uk>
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

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include <ft2build.h>
#include FT_CACHE_H
#include FT_MULTIPLE_MASTERS_H

#include "netsurf/inttypes.h"
#include "utils/errors.h"
#include "utils/filepath.h"
#include "utils/utf8.h"
#include "utils/log.h"
#include "utils/nsoption.h"
#include "netsurf/utf8.h"
#include "netsurf/layout.h"
#include "netsurf/browser.h"
#include "netsurf/plot_style.h"

#include "framebuffer/gui.h"
#include "framebuffer/font.h"
#include "framebuffer/findfile.h"

/* glyph cache minimum size */
#define CACHE_MIN_SIZE (100 * 1024)

#define BOLD_WEIGHT 700

static FT_Library library; 
static FTC_Manager ft_cmanager;
static FTC_CMapCache ft_cmap_cache ;
static FTC_ImageCache ft_image_cache;

int ft_load_type;

/* cache manager faceID data to create freetype faceid on demand */
typedef struct fb_faceid_s {
        char *fontfile; /* path to font, or NULL for a web font */
        int index; /* index of font */
        int cidx; /* character map index for unicode */
        const uint8_t *data; /* web font file, owned by the web font table */
        size_t data_len;
        int weight; /* what a font with variations is set to, or 0 */
} fb_faceid_t;


enum fb_face_e {
	FB_FACE_SANS_SERIF = 0,
	FB_FACE_SANS_SERIF_BOLD,
	FB_FACE_SANS_SERIF_ITALIC,
	FB_FACE_SANS_SERIF_ITALIC_BOLD,
	FB_FACE_SERIF,
	FB_FACE_SERIF_BOLD,
	FB_FACE_MONOSPACE,
	FB_FACE_MONOSPACE_BOLD,
	FB_FACE_CURSIVE,
	FB_FACE_FANTASY,
	FB_FACE_COUNT
};

/* defines for accesing the faces */
#define FB_FACE_DEFAULT 0

static fb_faceid_t *fb_faces[FB_FACE_COUNT];

/* ── Web fonts (CSS @font-face) ────────────────────────────────────────── */

/** A font file, unpacked if it was a WOFF or WOFF2 */
struct web_file {
	uint8_t *data;
	size_t len;
	int cidx;		/* character map index for unicode */
	int weight_min;		/* its axis of weights, or 0 if it has none */
	int weight_max;
	unsigned int users;
};

/** A font at one weight, which is a face to FreeType's cache */
struct web_instance {
	fb_faceid_t id;		/* first, as the cache has its address */
	struct web_instance *next;
};

struct web_font {
	struct web_font *next;	/* in its family, the last declared first */
	struct web_family *family;
	struct web_font_face face;	/* its name is not kept */
	bool own_weights;	/* the page says none: those the file has */
	uint32_t (*ranges)[2];	/* in order, and none next to another */
	enum { WEB_DECLARED, WEB_WANTED, WEB_LOADED, WEB_FAILED } state;
	struct web_file *file;	/* once loaded */
	struct web_instance *instances;
	unsigned int passed;	/* over in this search, see web_choose() */
};

/* What was found for a character, weight and style. A power of 2; if larger, 12
 * bytes more for each and family; if smaller, more is searched again: a page of
 * Chinese has some hundred different characters. */
#define WEB_KNOWN 1024

struct web_family {
	struct web_family *next;
	const void *owner;	/* the document it is of */
	lwc_string *name;
	struct web_font *fonts;
	struct {
		uint32_t key;	/* 0: nothing */
		FT_UInt glyph;
		fb_faceid_t *id;	/* NULL: no font of the family has it */
	} known[WEB_KNOWN];
};

static struct web_family *web_families;

static void web_forget_known(struct web_family *family)
{
	memset(family->known, 0, sizeof(family->known));
}

/** The font at a weight */
static fb_faceid_t *web_instance_of(struct web_font *font, int weight)
{
	struct web_instance *i;

	if (font->file->weight_min == 0)
		weight = 0;
	else if (weight < font->face.weight_min)
		weight = font->face.weight_min;
	else if (weight > font->face.weight_max)
		weight = font->face.weight_max;

	for (i = font->instances; i != NULL; i = i->next)
		if (i->id.weight == weight)
			return &i->id;
	i = calloc(1, sizeof(*i));
	if (i == NULL)
		return NULL;
	i->id.data = font->file->data;
	i->id.data_len = font->file->len;
	i->id.cidx = font->file->cidx;
	i->id.weight = weight;
	i->next = font->instances;
	font->instances = i;
	return &i->id;
}

/** How far a font is from a weight, by the order in which CSS Fonts 4, 5.2 looks
 * for others */
static int web_distance(const struct web_font *font, int weight)
{
	const int min = font->face.weight_min, max = font->face.weight_max;

	if (weight >= min && weight <= max)
		return 0;
	if (weight >= 400 && weight <= 500) {
		if (min > weight && min <= 500)
			return min - weight;
		return max < weight ? 1000 + weight - max : 2000 + min - weight;
	}
	if (weight < 400)
		return max < weight ? weight - max : 1000 + min - weight;
	return min > weight ? min - weight : 1000 + weight - max;
}

static bool web_is_for(const struct web_font *font, uint32_t ucs4)
{
	size_t low = 0, high = font->face.n_ranges;

	if (high == 0)
		return true;
	while (low < high) {
		const size_t middle = (low + high) / 2;

		if (ucs4 < font->ranges[middle][0])
			high = middle;
		else if (ucs4 > font->ranges[middle][1])
			low = middle + 1;
		else
			return true;
	}
	return false;
}

static int web_by_first(const void *a, const void *b)
{
	const uint32_t x = *(const uint32_t *) a, y = *(const uint32_t *) b;

	return x < y ? -1 : x > y;
}

/** Put ranges in order and those that touch together; returns how many are left */
static size_t web_order_ranges(uint32_t (*ranges)[2], size_t count)
{
	size_t i, last = 0;

	qsort(ranges, count, sizeof(*ranges), web_by_first);
	for (i = 1; i < count; i++) {
		if (ranges[i][0] > ranges[last][1] + 1) {
			last++;
			ranges[last][0] = ranges[i][0];
			ranges[last][1] = ranges[i][1];
		} else if (ranges[i][1] > ranges[last][1]) {
			ranges[last][1] = ranges[i][1];
		}
	}
	return last + 1;
}

/** Whether a font is of the normal width, which is all that text asks for here */
static bool web_is_normal_width(const struct web_font *font)
{
	return font->face.stretch_min <= 100 && font->face.stretch_max >= 100;
}

/** Whether two are of the same weights, width and style */
static bool web_alike(const struct web_font *a, const struct web_font *b)
{
	return a->face.weight_min == b->face.weight_min &&
			a->face.weight_max == b->face.weight_max &&
			a->face.stretch_min == b->face.stretch_min &&
			a->face.stretch_max == b->face.stretch_max &&
			a->face.italic == b->face.italic;
}

/**
 * The font of a family for a character
 *
 * \param want   whether to ask for the file of one that has none yet
 * \param glyph  updated with the character's index in it
 * \return its face, or NULL if there is none that can be used now
 */
static fb_faceid_t *web_choose(struct web_family *family,
		const plot_font_style_t *fstyle, uint32_t ucs4, bool want,
		FT_UInt *glyph)
{
	static unsigned int searches;
	const bool italic = (fstyle->flags & (FONTF_ITALIC | FONTF_OBLIQUE)) != 0;
	const int weight = fstyle->weight;
	const uint32_t key = 1u << 31 | (uint32_t) italic << 30 |
			(uint32_t) (weight / 100 & 15) << 26 | ucs4;
	const unsigned int slot = (ucs4 ^ weight / 100 * 37 ^ italic * 128) %
			WEB_KNOWN;
	struct web_font *font, *best, *first = NULL;
	fb_faceid_t *id = NULL;

	if (family->known[slot].key == key) {
		*glyph = family->known[slot].glyph;
		return family->known[slot].id;
	}

	searches++;
	for (;;) {
		int nearest = 0;

		best = NULL;
		for (font = family->fonts; font != NULL; font = font->next) {
			int distance;

			if (font->passed == searches)
				continue;
			if (font->state == WEB_FAILED ||
					web_is_for(font, ucs4) == false ||
					(first != NULL && web_alike(first,
						font) == false)) {
				font->passed = searches;
				continue;
			}
			/* width, then style, then weight (CSS Fonts 4, 5.2) */
			distance = web_distance(font, weight) +
					(font->face.italic == italic ? 0 : 10000) +
					(web_is_normal_width(font) ? 0 : 20000);
			if (best == NULL || distance < nearest) {
				best = font;
				nearest = distance;
			}
		}
		if (best == NULL)
			break;
		if (best->state != WEB_LOADED) {
			if (best->state == WEB_DECLARED && want) {
				best->state = WEB_WANTED;
				best->face.want(best->face.pw);
			}
			return NULL;	/* not for long */
		}
		id = web_instance_of(best, weight);
		*glyph = id == NULL ? 0 : FTC_CMapCache_Lookup(ft_cmap_cache,
				(FTC_FaceID) id, id->cidx, ucs4);
		if (*glyph != 0)
			break;
		/* It lacks the character. So do the others of the family then,
		 * but for those of the same weight and style, which make one
		 * font with it (CSS Fonts 4, 5.3, composite faces). */
		id = NULL;
		best->passed = searches;
		first = best;
	}
	if (id == NULL)
		*glyph = 0;
	family->known[slot].key = key;
	family->known[slot].glyph = *glyph;
	family->known[slot].id = id;
	return id;
}

/** The web font for a character in a style, or NULL: one of ours is to be taken */
static fb_faceid_t *web_face_for(const plot_font_style_t *fstyle, uint32_t ucs4,
		bool want, FT_UInt *glyph)
{
	struct web_family *family;
	fb_faceid_t *id;
	bool same;
	int i;

	if (web_families == NULL || fstyle->families == NULL)
		return NULL;
	for (i = 0; fstyle->families[i] != NULL; i++) {
		for (family = web_families; family != NULL;
				family = family->next) {
			if (family->owner == fstyle->fonts_of &&
					lwc_string_caseless_isequal(fstyle->families[i],
					family->name, &same) == lwc_error_ok &&
					same)
				break;
		}
		if (family == NULL)
			continue;
		id = web_choose(family, fstyle, ucs4, want, glyph);
		if (id != NULL)
			return id;
	}
	return NULL;
}

/** The number of an axis of weights, or -1 */
static int web_weight_axis(const FT_MM_Var *var)
{
	FT_UInt i;

	for (i = 0; i < var->num_axis; i++)
		if (var->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't'))
			return i;
	return -1;
}

/** Set a font with variations to a weight, and to its defaults otherwise */
static void web_set_weight(FT_Library library, FT_Face face, int weight)
{
	FT_MM_Var *var = NULL;
	FT_Fixed *coords;
	int axis;
	FT_UInt i;

	if (FT_Get_MM_Var(face, &var) != 0)
		return;
	axis = web_weight_axis(var);
	coords = malloc(var->num_axis * sizeof(*coords));
	if (axis >= 0 && coords != NULL) {
		for (i = 0; i < var->num_axis; i++)
			coords[i] = var->axis[i].def;
		coords[axis] = (FT_Fixed) weight * 65536;
		if (coords[axis] < var->axis[axis].minimum)
			coords[axis] = var->axis[axis].minimum;
		if (coords[axis] > var->axis[axis].maximum)
			coords[axis] = var->axis[axis].maximum;
		FT_Set_Var_Design_Coordinates(face, var->num_axis, coords);
	}
	free(coords);
	FT_Done_MM_Var(library, var);
}

/**
 * map cache manager handle to face id
 */
static FT_Error
ft_face_requester(FTC_FaceID face_id,
		  FT_Library  library,
		  FT_Pointer request_data,
		  FT_Face *face )
{
        FT_Error error;
        fb_faceid_t *fb_face = (fb_faceid_t *)face_id;
        int cidx;

        if (fb_face->data != NULL) {
                error = FT_New_Memory_Face(library, fb_face->data,
                                (FT_Long)fb_face->data_len,
                                fb_face->index, face);
        } else {
                error = FT_New_Face(library, fb_face->fontfile,
                                fb_face->index, face);
        }
        if (error) {
                NSLOG(netsurf, INFO, "Could not find font (code %d)", error);
        } else {

                error = FT_Select_Charmap(*face, FT_ENCODING_UNICODE);
                if (error) {
                        NSLOG(netsurf, INFO,
                              "Could not select charmap (code %d)", error);
                        /* the cache takes no face with an error */
                        FT_Done_Face(*face);
                        *face = NULL;
                        return error;
                } else {
                        for (cidx = 0; cidx < (*face)->num_charmaps; cidx++) {
                                if ((*face)->charmap == (*face)->charmaps[cidx]) {
                                        fb_face->cidx = cidx;
                                        break;
                                }
                        }
                }
                if (fb_face->weight != 0)
                        web_set_weight(library, *face, fb_face->weight);
        }
        if (fb_face->fontfile != NULL) {
                NSLOG(netsurf, INFO, "Loaded face from %s",
                      fb_face->fontfile);
        }

        return error;
}

/**
 * create new framebuffer face and cause it to be loaded to check its ok
 */
static fb_faceid_t *
fb_new_face(const char *option, const char *resname, const char *fontname)
{
        fb_faceid_t *newf;
        FT_Error error;
        FT_Face aface;
	char buf[PATH_MAX];

        newf = calloc(1, sizeof(fb_faceid_t));

        if (option != NULL) {
                newf->fontfile = strdup(option);
        } else {
		if (filepath_sfind(respaths, buf, fontname) == NULL) {
			NSLOG(netsurf, INFO, "Could not find font %s",
					fontname);
			free(newf);
			return NULL;
		}
                newf->fontfile = strdup(buf);
        }

        error = FTC_Manager_LookupFace(ft_cmanager, (FTC_FaceID)newf, &aface);
        if (error) {
                NSLOG(netsurf, INFO, "Could not find font face %s (code %d)",
                      fontname, error);
                free(newf->fontfile);
                free(newf);
                newf = NULL;
        }

        return newf;
}

/* exported interface documented in framebuffer/font.h */
bool fb_font_init(void)
{
        FT_Error error;
        FT_ULong max_cache_size;
        FT_UInt max_faces = 6;
	fb_faceid_t *fb_face;

        /* freetype library initialise */
        error = FT_Init_FreeType( &library ); 
        if (error) {
                NSLOG(netsurf, INFO,
                      "Freetype could not initialised (code %d)", error);
                return false;
        }

        /* set the Glyph cache size up */
        max_cache_size = nsoption_int(fb_font_cachesize) * 1024; 

	if (max_cache_size < CACHE_MIN_SIZE) {
		max_cache_size = CACHE_MIN_SIZE;
	}

        /* cache manager initialise */
        error = FTC_Manager_New(library, 
                                max_faces, 
                                0, 
                                max_cache_size, 
                                ft_face_requester, 
                                NULL, 
                                &ft_cmanager);
        if (error) {
                NSLOG(netsurf, INFO,
                      "Freetype could not initialise cache manager (code %d)",
                      error);
                FT_Done_FreeType(library);
                return false;
        }

        error = FTC_CMapCache_New(ft_cmanager, &ft_cmap_cache);

        error = FTC_ImageCache_New(ft_cmanager, &ft_image_cache);

	/* need to obtain the generic font faces */

	/* Start with the sans serif font */
	fb_face = fb_new_face(nsoption_charp(fb_face_sans_serif),
			      "sans_serif.ttf",
			      NETSURF_FB_FONT_SANS_SERIF);
	if (fb_face == NULL) {
		/* The sans serif font is the default and must be found. */
                NSLOG(netsurf, INFO, "Could not find the default font");
                FTC_Manager_Done(ft_cmanager);
                FT_Done_FreeType(library);
                return false;
        } else {
		fb_faces[FB_FACE_SANS_SERIF] = fb_face;
	}

	/* Bold sans serif face */
	fb_face = fb_new_face(nsoption_charp(fb_face_sans_serif_bold),
                            "sans_serif_bold.ttf",
                            NETSURF_FB_FONT_SANS_SERIF_BOLD);
	if (fb_face == NULL) {
		/* seperate bold face unavailabe use the normal weight version */
		fb_faces[FB_FACE_SANS_SERIF_BOLD] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_SANS_SERIF_BOLD] = fb_face;
	}

	/* Italic sans serif face */
	fb_face = fb_new_face(nsoption_charp(fb_face_sans_serif_italic),
			      "sans_serif_italic.ttf",
			      NETSURF_FB_FONT_SANS_SERIF_ITALIC);
	if (fb_face == NULL) {
		/* seperate italic face unavailabe use the normal weight version */
		fb_faces[FB_FACE_SANS_SERIF_ITALIC] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_SANS_SERIF_ITALIC] = fb_face;
	}

	/* Bold italic sans serif face */
	fb_face = fb_new_face(nsoption_charp(fb_face_sans_serif_italic_bold), 
			      "sans_serif_italic_bold.ttf",
			      NETSURF_FB_FONT_SANS_SERIF_ITALIC_BOLD);
	if (fb_face == NULL) {
		/* seperate italic face unavailabe use the normal weight version */
		fb_faces[FB_FACE_SANS_SERIF_ITALIC_BOLD] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_SANS_SERIF_ITALIC_BOLD] = fb_face;
	}

	/* serif face */
	fb_face = fb_new_face(nsoption_charp(fb_face_serif),
                            "serif.ttf",
			      NETSURF_FB_FONT_SERIF);
	if (fb_face == NULL) {
		/* serif face unavailabe use the default */
		fb_faces[FB_FACE_SERIF] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_SERIF] = fb_face;
	}

	/* bold serif face*/
	fb_face = fb_new_face(nsoption_charp(fb_face_serif_bold),
			      "serif_bold.ttf",
			      NETSURF_FB_FONT_SERIF_BOLD);
	if (fb_face == NULL) {
		/* bold serif face unavailabe use the normal weight */
		fb_faces[FB_FACE_SERIF_BOLD] = fb_faces[FB_FACE_SERIF];
	} else {
		fb_faces[FB_FACE_SERIF_BOLD] = fb_face;
	}


	/* monospace face */
	fb_face = fb_new_face(nsoption_charp(fb_face_monospace),
			      "monospace.ttf",
			      NETSURF_FB_FONT_MONOSPACE);
	if (fb_face == NULL) {
		/* serif face unavailabe use the default */
		fb_faces[FB_FACE_MONOSPACE] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_MONOSPACE] = fb_face;
	}

	/* bold monospace face*/
	fb_face = fb_new_face(nsoption_charp(fb_face_monospace_bold),
			      "monospace_bold.ttf",
			      NETSURF_FB_FONT_MONOSPACE_BOLD);
	if (fb_face == NULL) {
		/* bold serif face unavailabe use the normal weight */
		fb_faces[FB_FACE_MONOSPACE_BOLD] = fb_faces[FB_FACE_MONOSPACE];
	} else {
		fb_faces[FB_FACE_MONOSPACE_BOLD] = fb_face;
	}

	/* cursive face */
	fb_face = fb_new_face(nsoption_charp(fb_face_cursive),
			      "cursive.ttf",
			      NETSURF_FB_FONT_CURSIVE);
	if (fb_face == NULL) {
		/* cursive face unavailabe use the default */
		fb_faces[FB_FACE_CURSIVE] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_CURSIVE] = fb_face;
	}

	/* fantasy face */
	fb_face = fb_new_face(nsoption_charp(fb_face_fantasy),
			      "fantasy.ttf",
			      NETSURF_FB_FONT_FANTASY);
	if (fb_face == NULL) {
		/* fantasy face unavailabe use the default */
		fb_faces[FB_FACE_FANTASY] = fb_faces[FB_FACE_SANS_SERIF];
	} else {
		fb_faces[FB_FACE_FANTASY] = fb_face;
	}

        
        /* set the default render mode */
        if (nsoption_bool(fb_font_monochrome) == true)
                ft_load_type = FT_LOAD_MONOCHROME; /* faster but less pretty */
        else
                ft_load_type = 0;
        
        return true;
}

static void web_release_file(struct web_file *file)
{
	if (file != NULL && --file->users == 0) {
		free(file->data);
		free(file);
	}
}

/**
 * Forget a font
 *
 * \param cached  whether FreeType's cache is there, which may know it
 */
static void web_drop(struct web_font *font, bool cached)
{
	struct web_family *family = font->family, **f;
	struct web_font **link = &family->fonts;

	while (*link != font)
		link = &(*link)->next;
	*link = font->next;
	web_forget_known(family);

	while (font->instances != NULL) {
		struct web_instance *i = font->instances;

		font->instances = i->next;
		if (cached)
			FTC_Manager_RemoveFaceID(ft_cmanager,
					(FTC_FaceID) &i->id);
		free(i);
	}
	web_release_file(font->file);
	free(font->ranges);
	free(font);

	if (family->fonts == NULL) {
		for (f = &web_families; *f != family; f = &(*f)->next)
			;
		*f = family->next;
		lwc_string_unref(family->name);
		free(family);
	}
}

/* documented in netsurf/layout.h */
static void fb_font_drop(struct web_font *font)
{
	web_drop(font, true);
}

/* documented in netsurf/layout.h */
static struct web_font *fb_font_declare(const struct web_font_face *face)
{
	struct web_family *family;
	struct web_font *font;
	lwc_string *name;
	bool same = false;

	if (lwc_intern_string(face->name, strlen(face->name), &name) !=
			lwc_error_ok)
		return NULL;
	font = calloc(1, sizeof(*font));
	if (font != NULL && face->n_ranges > 0) {
		font->ranges = malloc(face->n_ranges * sizeof(*font->ranges));
		if (font->ranges == NULL) {
			free(font);
			font = NULL;
		} else {
			memcpy(font->ranges, face->ranges, face->n_ranges *
					sizeof(*font->ranges));
		}
	}
	for (family = web_families; font != NULL && family != NULL;
			family = family->next) {
		if (family->owner == face->owner &&
				lwc_string_caseless_isequal(name, family->name, &same) ==
				lwc_error_ok && same)
			break;
	}
	if (font != NULL && family == NULL) {
		family = calloc(1, sizeof(*family));
		if (family == NULL) {
			free(font->ranges);
			free(font);
			font = NULL;
		} else {
			family->name = lwc_string_ref(name);
			family->owner = face->owner;
			family->next = web_families;
			web_families = family;
		}
	}
	lwc_string_unref(name);
	if (font == NULL)
		return NULL;

	font->face = *face;
	font->face.name = NULL;
	font->face.ranges = NULL;
	if (face->n_ranges > 0)
		font->face.n_ranges = web_order_ranges(font->ranges,
				face->n_ranges);
	if (face->weight_min == 0) {
		/* taken for a normal one until the file says */
		font->own_weights = true;
		font->face.weight_min = font->face.weight_max = 400;
	}
	font->family = family;
	font->next = family->fonts;
	family->fonts = font;
	web_forget_known(family);
	return font;
}

static void web_loaded(struct web_font *font, struct web_file *file)
{
	file->users++;
	font->file = file;
	font->state = WEB_LOADED;
	if (font->own_weights && file->weight_min != 0) {
		font->face.weight_min = file->weight_min;
		font->face.weight_max = file->weight_max;
	}
	web_forget_known(font->family);
}

/* documented in netsurf/layout.h */
static nserror fb_font_give(struct web_font *font, const uint8_t *data,
		size_t len)
{
	struct web_file *file;
	const uint8_t *from = data;
	FT_MM_Var *var = NULL;
	FT_Face face;
	FT_Error error;
	int i, axis;

	error = FT_New_Memory_Face(library, data, (FT_Long) len, 0, &face);
	/* one that does not say which characters its glyphs are is of no use */
	if (error == 0 && (error = FT_Select_Charmap(face,
			FT_ENCODING_UNICODE)) != 0)
		FT_Done_Face(face);
	if (error != 0) {
		NSLOG(netsurf, INFO, "a web font cannot be read (code %d)",
				error);
		return NSERROR_INVALID;
	}
	/* FreeType has unpacked a WOFF or WOFF2, and would each time that its
	 * cache opens it again */
	if (len > 4 && memcmp(data, "wOF", 3) == 0 &&
			face->stream->base != NULL) {
		from = face->stream->base;
		len = face->stream->size;
	}
	file = calloc(1, sizeof(*file));
	if (file != NULL)
		file->data = malloc(len);
	if (file == NULL || file->data == NULL) {
		free(file);
		FT_Done_Face(face);
		return NSERROR_NOMEM;
	}
	memcpy(file->data, from, len);
	file->len = len;
	for (i = 0; i < face->num_charmaps; i++)
		if (face->charmap == face->charmaps[i])
			file->cidx = i;
	if (FT_HAS_MULTIPLE_MASTERS(face) && FT_Get_MM_Var(face, &var) == 0) {
		axis = web_weight_axis(var);
		if (axis >= 0 && var->axis[axis].minimum >= 65536 &&
				var->axis[axis].maximum >=
				var->axis[axis].minimum) {
			file->weight_min = var->axis[axis].minimum / 65536;
			file->weight_max = var->axis[axis].maximum / 65536;
		}
		FT_Done_MM_Var(library, var);
	}
	FT_Done_Face(face);

	web_loaded(font, file);
	return NSERROR_OK;
}

/* documented in netsurf/layout.h */
static void fb_font_fail(struct web_font *font)
{
	font->state = WEB_FAILED;
	web_forget_known(font->family);
}

/* documented in netsurf/layout.h */
static nserror fb_font_share(struct web_font *font, struct web_font *with)
{
	if (with->file == NULL)
		return NSERROR_INVALID;
	web_loaded(font, with->file);
	return NSERROR_OK;
}

/* exported interface documented in framebuffer/font.h */
bool fb_font_finalise(void)
{
	int i, j;

        FTC_Manager_Done(ft_cmanager);
        FT_Done_FreeType(library);

	for (i = 0; i < FB_FACE_COUNT; i++) {
		if (fb_faces[i] == NULL)
			continue;

		/* Unset any faces that duplicate this one */
		for (j = i + 1; j < FB_FACE_COUNT; j++) {
			if (fb_faces[i] == fb_faces[j])
				fb_faces[j] = NULL;
		}

		free(fb_faces[i]->fontfile);
		free(fb_faces[i]);

		fb_faces[i] = NULL;
	}

	/* The pages are gone, and what is left of theirs goes with them */
	while (web_families != NULL)
		web_drop(web_families->fonts, false);

        return true;
}

/**
 * fill freetype scalar
 */
static void fb_fill_scalar(const plot_font_style_t *fstyle, FTC_Scaler srec,
		fb_faceid_t *web)
{
        int selected_face = FB_FACE_DEFAULT;

	if (web != NULL) {
		srec->face_id = (FTC_FaceID)web;
		goto scaled;
	}

	switch (fstyle->family) {
                                
	case PLOT_FONT_FAMILY_SERIF:
		if (fstyle->weight >= BOLD_WEIGHT) {
                        selected_face = FB_FACE_SERIF_BOLD;
		} else {
                        selected_face = FB_FACE_SERIF;
                }
		break;

	case PLOT_FONT_FAMILY_MONOSPACE:
		if (fstyle->weight >= BOLD_WEIGHT) {
			selected_face = FB_FACE_MONOSPACE_BOLD;
		} else {
			selected_face = FB_FACE_MONOSPACE;
                }
		break;

	case PLOT_FONT_FAMILY_CURSIVE:
                selected_face = FB_FACE_CURSIVE;
		break;

	case PLOT_FONT_FAMILY_FANTASY:
                selected_face = FB_FACE_FANTASY;
		break;

	case PLOT_FONT_FAMILY_SANS_SERIF:
	default:
		if ((fstyle->flags & FONTF_ITALIC) || 
		    (fstyle->flags & FONTF_OBLIQUE)) {
			if (fstyle->weight >= BOLD_WEIGHT) {
                                selected_face = FB_FACE_SANS_SERIF_ITALIC_BOLD;
			} else {
                                selected_face = FB_FACE_SANS_SERIF_ITALIC;
			}
		} else {
			if (fstyle->weight >= BOLD_WEIGHT) {
                                selected_face = FB_FACE_SANS_SERIF_BOLD;
                        } else {
                                selected_face = FB_FACE_SANS_SERIF;
			}
                }
	}

        srec->face_id = (FTC_FaceID)fb_faces[selected_face];

scaled:
	srec->width = srec->height = (fstyle->size * 64) / PLOT_STYLE_SCALE;
	srec->pixel = 0;

	srec->x_res = srec->y_res = browser_get_dpi();
}

/* exported interface documented in framebuffer/freetype_font.h */
FT_Glyph fb_getglyph(const plot_font_style_t *fstyle, uint32_t ucs4)
{
        FT_UInt glyph_index;
        FTC_ScalerRec srec;
        FT_Glyph glyph;
        FT_Error error;
        fb_faceid_t *fb_face;

        /* a soft hyphen is not seen: where a line ends at it, layout adds one */
        if (ucs4 == 0xad)
                return NULL;

        fb_face = web_face_for(fstyle, ucs4, true, &glyph_index);
        if (fb_face != NULL) {
                fb_fill_scalar(fstyle, &srec, fb_face);
                error = FTC_ImageCache_LookupScaler(ft_image_cache, &srec,
                                FT_LOAD_RENDER | FT_LOAD_FORCE_AUTOHINT |
                                ft_load_type, glyph_index, &glyph, NULL);
                if (error == 0)
                        return glyph;
                /* a damaged one, or one of pictures: ours then */
        }

        fb_fill_scalar(fstyle, &srec, NULL);
        fb_face = (fb_faceid_t *)srec.face_id;
        glyph_index = FTC_CMapCache_Lookup(ft_cmap_cache, srec.face_id,
                        fb_face->cidx, ucs4);
        error = FTC_ImageCache_LookupScaler(ft_image_cache,
                                            &srec, 
                                            FT_LOAD_RENDER | 
                                            FT_LOAD_FORCE_AUTOHINT | 
                                            ft_load_type, 
                                            glyph_index, 
                                            &glyph, 
                                            NULL);
	if (error != 0)
		return NULL;

        return glyph;
}


/* exported interface documented in framebuffer/freetype_font.h */
nserror
fb_font_width(const plot_font_style_t *fstyle,
                         const char *string, size_t length,
                         int *width)
{
        uint32_t ucs4;
        size_t nxtchr = 0;
        FT_Glyph glyph;

        *width = 0;
        while (nxtchr < length) {
                ucs4 = utf8_to_ucs4(string + nxtchr, length - nxtchr);
                nxtchr = utf8_next(string, length, nxtchr);

                glyph = fb_getglyph(fstyle, ucs4);
                if (glyph == NULL)
                        continue;

                *width += glyph->advance.x >> 16;
        }
	return NSERROR_OK;
}


/* exported interface documented in framebuffer/freetype_font.h */
nserror
fb_font_position(const plot_font_style_t *fstyle,
		const char *string, size_t length,
		int x, size_t *char_offset, int *actual_x)
{
        uint32_t ucs4;
        size_t nxtchr = 0;
        FT_Glyph glyph;
        int prev_x = 0;

        *actual_x = 0;
        while (nxtchr < length) {
                ucs4 = utf8_to_ucs4(string + nxtchr, length - nxtchr);

                glyph = fb_getglyph(fstyle, ucs4);
                if (glyph == NULL) {
                        nxtchr = utf8_next(string, length, nxtchr);
                        continue;
                }

                *actual_x += glyph->advance.x >> 16;
                if (*actual_x > x)
                        break;

                prev_x = *actual_x;
                nxtchr = utf8_next(string, length, nxtchr);
        }

        /* choose nearest of previous and last x */
        if (abs(*actual_x - x) > abs(prev_x - x))
                *actual_x = prev_x;

        *char_offset = nxtchr;
	return NSERROR_OK;
}


/**
 * Find where to split a string to make it fit a width.
 *
 * \param  fstyle       style for this text
 * \param  string       UTF-8 string to measure
 * \param  length       length of string, in bytes
 * \param  x            width available
 * \param  char_offset  updated to offset in string of actual_x, [1..length]
 * \param  actual_x     updated to x coordinate of character closest to x
 * \return  true on success, false on error and error reported
 *
 * On exit, char_offset indicates first character after split point.
 *
 * Note: char_offset of 0 should never be returned.
 *
 *   Returns:
 *     char_offset giving split point closest to x, where actual_x <= x
 *   else
 *     char_offset giving split point closest to x, where actual_x > x
 *
 * Returning char_offset == length means no split possible
 */
static nserror
fb_font_split(const plot_font_style_t *fstyle,
		const char *string, size_t length,
		int x, size_t *char_offset, int *actual_x)
{
        uint32_t ucs4;
        size_t nxtchr = 0;
        int last_space_x = 0;
        int last_space_idx = 0;
        FT_Glyph glyph;

        *actual_x = 0;
        while (nxtchr < length) {
                ucs4 = utf8_to_ucs4(string + nxtchr, length - nxtchr);

                glyph = fb_getglyph(fstyle, ucs4);
                if (glyph == NULL) {
                        nxtchr = utf8_next(string, length, nxtchr);
                        continue;
                }

                if (ucs4 == 0x20) {
                        last_space_x = *actual_x;
                        last_space_idx = nxtchr;
                }

                *actual_x += glyph->advance.x >> 16;
                if (*actual_x > x && last_space_idx != 0) {
                        /* string has exceeded available width and we've
                         * found a space; return previous space */
                        *actual_x = last_space_x;
                        *char_offset = last_space_idx;
                        return NSERROR_OK;
                }

                nxtchr = utf8_next(string, length, nxtchr);
        }

        *char_offset = nxtchr;

	return NSERROR_OK;
}

/* exported through the layout table: the face's own ascender and
 * descender at the style's size */
static nserror
fb_font_metrics(const plot_font_style_t *fstyle, int *ascent, int *descent)
{
	FTC_ScalerRec srec;
	FT_Size size;
	FT_UInt glyph;

	/* its first font is the one that has a space (CSS Fonts 4, 5.3) */
	fb_fill_scalar(fstyle, &srec, web_face_for(fstyle, ' ', false, &glyph));
	if (FTC_Manager_LookupSize(ft_cmanager, &srec, &size) != 0)
		return NSERROR_NOT_FOUND;
	*ascent = (size->metrics.ascender + 32) >> 6;
	*descent = (-size->metrics.descender + 32) >> 6;
	return NSERROR_OK;
}

static struct gui_layout_table layout_table = {
	.width = fb_font_width,
	.position = fb_font_position,
	.split = fb_font_split,
	.declare_font = fb_font_declare,
	.give_font = fb_font_give,
	.share_font = fb_font_share,
	.fail_font = fb_font_fail,
	.drop_font = fb_font_drop,
	.metrics = fb_font_metrics,
};

struct gui_layout_table *framebuffer_layout_table = &layout_table;


struct gui_utf8_table *framebuffer_utf8_table = NULL;

/*
 * Local Variables:
 * c-basic-offset:8
 * End:
 */
