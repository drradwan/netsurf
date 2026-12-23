/*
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
 * HTML layout implementation: display: grid (CSS Grid Layout 1).
 *
 * A grid container is a BOX_FLEX or BOX_INLINE_FLEX whose style says grid:
 * the children of both are made into blocks in the same way.
 *
 * Not here: subgrid, baseline alignment (it is as start), and percentages of
 * the height of an area.
 */

#include <stdlib.h>
#include <string.h>

#include "utils/log.h"
#include "utils/utils.h"
#include "netsurf/content.h"

#include "html/box.h"
#include "html/html.h"
#include "html/private.h"
#include "html/box_inspect.h"
#include "html/form_internal.h"
#include "html/layout_internal.h"

/** Sizes of tracks are in 1/64 of a pixel, so that thirds add up */
#define SUB 64
#define PX(sub) (((sub) + SUB / 2) >> 6)
#define FIX_TO_SUB(fixed) ((int) ((fixed) >> (CSS_RADIX_POINT - 6)))

/** No limit to how far a track may grow */
#define INFINITE INT_MAX

/** Safety limit: lines further away are taken to be here, so that a page
 * cannot ask for millions of tracks. Pages have tens. */
#define MAX_LINES 1000

/** Instead of a size that is available */
#define MIN_CONTENT -1
#define MAX_CONTENT -2

struct track {
	css_grid_size min, max;
	int fit;		/**< limit of fit-content(), or INFINITE */
	int base, limit;	/**< the sizes of CSS Grid 1, 12.3 */
	int planned;
	int add;
	int pos;
	bool repeated;		/**< by auto-fit */
	bool collapsed;		/**< and nothing is in it */
};

/** A name of a line, or with a suffix that which an area gives it */
struct line_name {
	const char *name;
	size_t len;
	const char *suffix;
	int line;
};

struct axis {
	struct track *track;
	int count;
	int explicit_count;	/**< how many the style names */
	int before;		/**< how many there are in front of those */
	int gap;
	struct line_name *name;
	int names;
};

struct item {
	struct box *box;
	int32_t order;
	int index;
	int start[2], span[2];
	bool placed[2];
	int min_height, max_height;
};

struct grid_ctx {
	html_content *content;
	struct box *grid;
	struct axis axis[2];
	struct item *item;
	int items;

	/* Which places are taken, for the automatic placement */
	unsigned char *cells;
	int cells_minor, cells_major;
};

/** Where an item is to begin or end, as the style has it */
struct line {
	enum { LINE_AUTO, LINE_NUMBER, LINE_SPAN } type;
	int n;
	const char *name;
	size_t len;
};

/* ── The tracks and names of the style ─────────────────────────────────── */

static struct track *add_track(struct axis *axis)
{
	struct track *track;

	if ((axis->count & (axis->count - 1)) == 0) {
		track = realloc(axis->track, (axis->count == 0 ? 1 :
				axis->count * 2) * sizeof(*track));
		if (track == NULL)
			return NULL;
		axis->track = track;
	}
	track = &axis->track[axis->count++];
	memset(track, 0, sizeof(*track));
	track->min.type = track->max.type = CSS_GRID_SIZE_AUTO;
	track->fit = INFINITE;
	return track;
}

static bool add_name(struct axis *axis, const char *name, size_t len,
		const char *suffix, int line)
{
	struct line_name *more;

	if ((axis->names & (axis->names - 1)) == 0) {
		more = realloc(axis->name, (axis->names == 0 ? 1 :
				axis->names * 2) * sizeof(*more));
		if (more == NULL)
			return false;
		axis->name = more;
	}
	more = &axis->name[axis->names++];
	more->name = name;
	more->len = len;
	more->suffix = suffix;
	more->line = line;
	return true;
}

/** A length or percentage in SUB, AUTO if it is neither or not known */
static int fixed_size(const struct grid_ctx *ctx, const css_grid_size *size,
		int available)
{
	css_fixed px;

	if (css_grid_size_px(ctx->grid->style, &ctx->content->unit_len_ctx,
			available < 0 ? -1 : available / SUB, size, &px) !=
			CSS_OK)
		return AUTO;
	return max(FIX_TO_SUB(px), 0);
}

static void set_track(const struct grid_ctx *ctx, struct track *track,
		const css_grid_entry *entry, int available)
{
	track->min = entry->min;
	track->max = entry->max;
	if (entry->type == CSS_GRID_FIT_CONTENT) {
		int fit = fixed_size(ctx, &entry->max, available);

		track->max.type = CSS_GRID_SIZE_AUTO;
		track->fit = fit == AUTO ? INFINITE : fit;
	}
}

/** How often repeat(auto-fill) has its tracks */
static int repetitions(const struct grid_ctx *ctx, const struct axis *axis,
		lwc_string *list, int available)
{
	css_grid_entry entry;
	int64_t size[2] = { 0, 0 }, gaps[2] = { 0, 0 }, n;
	bool inside = false;
	size_t pos = 0;

	if (available < 0)
		return 1;
	while (css_grid_next(list, &pos, &entry)) {
		if (entry.type == CSS_GRID_REPEAT_FILL ||
				entry.type == CSS_GRID_REPEAT_FIT) {
			inside = true;
		} else if (entry.type == CSS_GRID_REPEAT_END) {
			inside = false;
		} else if (entry.type == CSS_GRID_TRACK) {
			int low = fixed_size(ctx, &entry.min, available);
			int high = fixed_size(ctx, &entry.max, available);

			/* One of them is there, see the parser */
			size[inside] += high == AUTO ? max(low, 0) :
					max(high, low);
			gaps[inside] += axis->gap;
		}
	}
	/* The last track has no gap behind it */
	n = (available + axis->gap - size[0] - gaps[0]) /
			max(size[1] + gaps[1], SUB);
	return min(max(n, 1), MAX_LINES);
}

static bool add_explicit_tracks(const struct grid_ctx *ctx, struct axis *axis,
		lwc_string *list, int available)
{
	css_grid_entry entry;
	size_t pos = 0, again = 0;
	int times = 0;
	bool fit = false;

	while (css_grid_next(list, &pos, &entry)) {
		struct track *track;

		switch (entry.type) {
		case CSS_GRID_REPEAT_FILL:
		case CSS_GRID_REPEAT_FIT:
			times = repetitions(ctx, axis, list, available);
			fit = entry.type == CSS_GRID_REPEAT_FIT;
			again = pos;
			break;
		case CSS_GRID_REPEAT_END:
			if (--times > 0)
				pos = again;
			else
				fit = false;
			break;
		case CSS_GRID_LINE_NAME:
			if (add_name(axis, entry.name, entry.name_len, "",
					axis->count) == false)
				return false;
			break;
		default:
			if (axis->count >= MAX_LINES)
				break;
			track = add_track(axis);
			if (track == NULL)
				return false;
			set_track(ctx, track, &entry, available);
			track->repeated = fit;
			break;
		}
	}
	return true;
}

/** Name the lines around the areas */
static bool add_areas(struct grid_ctx *ctx)
{
	struct axis *columns = &ctx->axis[COLUMNS], *rows = &ctx->axis[ROWS];
	lwc_string *areas;
	const char *text, *end, *cell;
	css_grid_area area;
	unsigned int row = 0, column = 0;
	size_t len;

	if (css_computed_grid_template_areas(ctx->grid->style, &areas) !=
			CSS_GRID_SET)
		return true;
	cell = text = lwc_string_data(areas);
	len = lwc_string_length(areas);
	end = text + len;
	while (cell < end) {
		const char *behind = cell;

		while (behind < end && *behind != ' ' && *behind != '\n')
			behind++;
		/* Each area only once, at its first cell */
		if (*cell != '.' && css_grid_find_area(text, len, cell,
				behind - cell, &area) &&
				area.row_start == row &&
				area.column_start == column &&
				(add_name(rows, cell, behind - cell, "-start",
					area.row_start) == false ||
				add_name(rows, cell, behind - cell, "-end",
					area.row_end) == false ||
				add_name(columns, cell, behind - cell,
					"-start", area.column_start) ==
					false ||
				add_name(columns, cell, behind - cell, "-end",
					area.column_end) == false))
			return false;
		if (behind < end && *behind == '\n') {
			row++;
			column = 0;
		} else {
			column++;
		}
		cell = behind + 1;
	}
	if (css_grid_find_area(text, len, NULL, 0, &area)) {
		rows->explicit_count = min(area.row_end, MAX_LINES);
		columns->explicit_count = min(area.column_end, MAX_LINES);
	}
	return true;
}

/* ── Where the items go ────────────────────────────────────────────────── */

static struct line read_line(uint8_t type, lwc_string *value)
{
	struct line line = { LINE_AUTO, 0, NULL, 0 };
	const char *text, *end;
	char *behind;
	char number[16];
	size_t digits;

	if (type != CSS_GRID_SET)
		return line;
	text = lwc_string_data(value);
	end = text + lwc_string_length(value);
	line.type = LINE_NUMBER;
	if (end - text > 5 && memcmp(text, "span ", 5) == 0) {
		line.type = LINE_SPAN;
		text += 5;
	}
	digits = min((size_t) (end - text), sizeof(number) - 1);
	memcpy(number, text, digits);
	number[digits] = '\0';
	line.n = min(max(strtol(number, &behind, 10), -MAX_LINES), MAX_LINES);
	if (behind != number) {
		text += behind - number;
		if (text < end && *text == ' ')
			text++;
	}
	if (text < end) {
		line.name = text;
		line.len = end - text;
	}
	return line;
}

/** Whether a line has a name, of which the end is given apart */
static bool has_name(const struct axis *axis, int at, const char *name,
		size_t len, const char *suffix)
{
	size_t suffix_len = strlen(suffix);
	int i;

	for (i = 0; i < axis->names; i++) {
		const struct line_name *other = &axis->name[i];
		size_t other_suffix = strlen(other->suffix);
		size_t j;

		if (other->line != at ||
				other->len + other_suffix != len + suffix_len)
			continue;
		for (j = 0; j < len + suffix_len; j++) {
			char a = j < len ? name[j] : suffix[j - len];
			char b = j < other->len ? other->name[j] :
					other->suffix[j - other->len];

			if (a != b)
				break;
		}
		if (j == len + suffix_len)
			return true;
	}
	return false;
}

/**
 * Find the nth line with a name on one side of a line
 *
 * All lines outside of the explicit grid have every name.
 */
static int nth_line(const struct axis *axis, const struct line *line, int from,
		int n, int step)
{
	int at;

	if (line->name == NULL)
		return from + step * (n - 1);
	for (at = from; n > 0; at += step) {
		if (at < 0 || at > axis->explicit_count) {
			if ((step > 0) == (at > 0))
				return at + step * (n - 1);
			continue;
		}
		if (has_name(axis, at, line->name, line->len, "") && --n == 0)
			return at;
	}
	return at;
}

/** The line of a style that does not say span or auto, counted from 0 */
static int find_line(const struct axis *axis, const struct line *line,
		const char *side)
{
	int at;

	if (line->name == NULL)
		return line->n > 0 ? line->n - 1 :
				axis->explicit_count + 1 + line->n;
	if (line->n == 0) {
		for (at = 0; at <= axis->explicit_count; at++) {
			if (has_name(axis, at, line->name, line->len, side))
				return at;
		}
		return nth_line(axis, line, 0, 1, 1);
	}
	if (line->n > 0)
		return nth_line(axis, line, 0, line->n, 1);
	return nth_line(axis, line, axis->explicit_count, -line->n, -1);
}

/** Find the place of an item on an axis, as far as its style says it */
static void place_on_axis(const struct axis *axis, struct item *item, int which,
		struct line start, struct line end)
{
	int from, to;

	item->placed[which] = true;
	if (start.type == LINE_NUMBER && end.type == LINE_NUMBER) {
		from = find_line(axis, &start, "-start");
		to = find_line(axis, &end, "-end");
		if (from > to) {
			int swap = from;

			from = to;
			to = swap;
		}
	} else if (start.type == LINE_NUMBER) {
		from = find_line(axis, &start, "-start");
		to = end.type == LINE_SPAN ? nth_line(axis, &end, from + 1,
				max(end.n, 1), 1) : from + 1;
	} else if (end.type == LINE_NUMBER) {
		to = find_line(axis, &end, "-end");
		from = start.type == LINE_SPAN ? nth_line(axis, &start, to - 1,
				max(start.n, 1), -1) : to - 1;
	} else {
		item->placed[which] = false;
		from = 0;
		to = start.type == LINE_SPAN ? max(start.n, 1) :
				end.type == LINE_SPAN ? max(end.n, 1) : 1;
	}
	from = min(max(from, -MAX_LINES), MAX_LINES - 1);
	to = min(to, MAX_LINES);
	item->start[which] = from;
	item->span[which] = max(to - from, 1);
}

/** Whether places are free; without cells behind the end they are */
static bool is_free(const struct grid_ctx *ctx, int major, int minor,
		int major_span, int minor_span)
{
	int i, j;

	for (i = major; i < major + major_span && i < ctx->cells_major; i++) {
		for (j = minor; j < minor + minor_span &&
				j < ctx->cells_minor; j++) {
			if (ctx->cells[i * ctx->cells_minor + j])
				return false;
		}
	}
	return true;
}

static bool take_place(struct grid_ctx *ctx, struct item *item, int m, int n)
{
	int to = item->start[m] + item->span[m];
	int i, j;

	item->placed[m] = item->placed[n] = true;
	if (to > ctx->cells_major) {
		int more = max(to, ctx->cells_major * 2);
		unsigned char *cells = realloc(ctx->cells,
				(size_t) more * ctx->cells_minor);

		if (cells == NULL)
			return false;
		memset(cells + (size_t) ctx->cells_major * ctx->cells_minor, 0,
				(size_t) (more - ctx->cells_major) *
				ctx->cells_minor);
		ctx->cells = cells;
		ctx->cells_major = more;
	}
	for (i = item->start[m]; i < to; i++) {
		for (j = item->start[n]; j < item->start[n] + item->span[n] &&
				j < ctx->cells_minor; j++)
			ctx->cells[i * ctx->cells_minor + j] = 1;
	}
	return true;
}

/** Place the items whose style leaves that open (CSS Grid 1, 8.5) */
static bool place_items(struct grid_ctx *ctx)
{
	uint8_t flow = css_computed_grid_auto_flow(ctx->grid->style);
	bool dense = flow == CSS_GRID_AUTO_FLOW_ROW_DENSE ||
			flow == CSS_GRID_AUTO_FLOW_COLUMN_DENSE;
	bool by_column = flow == CSS_GRID_AUTO_FLOW_COLUMN ||
			flow == CSS_GRID_AUTO_FLOW_COLUMN_DENSE;
	const int m = by_column ? COLUMNS : ROWS;	/* line after line */
	const int n = by_column ? ROWS : COLUMNS;	/* along a line */
	int i, a, minor, extra = 0, major_at = 0, minor_at = 0;

	/* Tracks in front of the first line, then all count from 0 */
	for (a = 0; a < 2; a++) {
		struct axis *axis = &ctx->axis[a];

		for (i = 0; i < ctx->items; i++) {
			if (ctx->item[i].placed[a])
				axis->before = max(axis->before,
						-ctx->item[i].start[a]);
		}
		for (i = 0; i < ctx->items; i++) {
			if (ctx->item[i].placed[a])
				ctx->item[i].start[a] += axis->before;
		}
	}

	minor = max(ctx->axis[n].before + ctx->axis[n].explicit_count, 1);
	for (i = 0; i < ctx->items; i++) {
		struct item *item = &ctx->item[i];

		if (item->placed[n])
			minor = max(minor, item->start[n] + item->span[n]);
		else
			minor = max(minor, item->span[n]);
		if (item->placed[m] && item->placed[n] == false)
			extra += item->span[n];
	}
	ctx->cells_minor = min(minor + extra, 3 * MAX_LINES);

	for (i = 0; i < ctx->items; i++) {
		struct item *item = &ctx->item[i];

		if (item->placed[m] && item->placed[n] &&
				take_place(ctx, item, m, n) == false)
			return false;
	}
	for (i = 0; i < ctx->items; i++) {
		struct item *item = &ctx->item[i];
		int at = 0, j;

		if (item->placed[m] == false || item->placed[n])
			continue;
		/* Not before one that was placed here in this way */
		for (j = 0; j < i && dense == false; j++) {
			const struct item *other = &ctx->item[j];

			if (other->index < 0 && other->start[m] ==
					item->start[m])
				at = max(at, other->start[n] +
						other->span[n]);
		}
		while (at + item->span[n] < ctx->cells_minor &&
				is_free(ctx, item->start[m], at, item->span[m],
				item->span[n]) == false)
			at++;
		item->start[n] = at;
		item->index = -1;
		minor = max(minor, at + item->span[n]);
		if (take_place(ctx, item, m, n) == false)
			return false;
	}
	for (i = 0; i < ctx->items; i++) {
		struct item *item = &ctx->item[i];

		if (item->placed[m])
			continue;
		if (dense)
			major_at = minor_at = 0;
		if (item->placed[n]) {
			if (item->start[n] < minor_at)
				major_at++;
			minor_at = item->start[n];
			while (is_free(ctx, major_at, minor_at, item->span[m],
					item->span[n]) == false)
				major_at++;
		} else {
			while (minor_at + item->span[n] > minor ||
					is_free(ctx, major_at, minor_at,
						item->span[m], item->span[n])
						== false) {
				minor_at++;
				if (minor_at + item->span[n] > minor) {
					minor_at = 0;
					major_at++;
				}
			}
		}
		item->start[m] = major_at;
		item->start[n] = minor_at;
		if (take_place(ctx, item, m, n) == false)
			return false;
		minor_at += item->span[n];
	}
	return true;
}

static int compare_order(const void *a, const void *b)
{
	const struct item *x = a, *y = b;

	if (x->order != y->order)
		return x->order < y->order ? -1 : 1;
	return x->index - y->index;
}

/** Add tracks around those of the style, with the sizes of grid-auto-... */
static bool add_implicit_tracks(struct grid_ctx *ctx, int which, int available)
{
	struct axis *axis = &ctx->axis[which];
	struct axis whole = *axis, automatic;
	int count = axis->before + axis->explicit_count;
	lwc_string *list;
	uint8_t type;
	int i;

	for (i = 0; i < ctx->items; i++)
		count = max(count, ctx->item[i].start[which] +
				ctx->item[i].span[which]);
	if (count == axis->count)
		return true;

	type = which == COLUMNS ?
			css_computed_grid_auto_columns(ctx->grid->style,
					&list) :
			css_computed_grid_auto_rows(ctx->grid->style, &list);
	memset(&automatic, 0, sizeof(automatic));
	if (type == CSS_GRID_SET && add_explicit_tracks(ctx, &automatic, list,
			available) == false) {
		free(automatic.track);
		return false;
	}

	whole.track = NULL;
	whole.count = 0;
	for (i = 0; i < count; i++) {
		struct track *track = add_track(&whole);
		int at = i - axis->before;

		if (track == NULL) {
			free(whole.track);
			free(automatic.track);
			return false;
		}
		if (at >= 0 && at < axis->count) {
			*track = axis->track[at];
		} else if (automatic.count > 0) {
			/* Areas may have more tracks than the template */
			at = at < 0 ? at : at - axis->count;
			at %= automatic.count;
			*track = automatic.track[at < 0 ?
					at + automatic.count : at];
		}
	}
	free(automatic.track);
	free(axis->track);
	*axis = whole;
	return true;
}

/* ── The sizes of tracks (CSS Grid 1, 12) ──────────────────────────────── */

static bool is_intrinsic(const css_grid_size *size)
{
	return size->type == CSS_GRID_SIZE_AUTO ||
			size->type == CSS_GRID_SIZE_MIN_CONTENT ||
			size->type == CSS_GRID_SIZE_MAX_CONTENT;
}

static bool is_flexible(const struct track *track)
{
	return track->max.type == CSS_GRID_SIZE_FR;
}

/** The sum of the gaps between some tracks */
static int gaps(const struct axis *axis, int start, int span)
{
	int i, n = 0;

	for (i = start; i < start + span; i++)
		n += axis->track[i].collapsed == false;
	return n > 1 ? (n - 1) * axis->gap : 0;
}

static int used(const struct axis *axis)
{
	int i, sum = gaps(axis, 0, axis->count);

	for (i = 0; i < axis->count; i++)
		sum += axis->track[i].base;
	return sum;
}

enum contribution { AS_MINIMUM, AS_MIN_CONTENT, AS_MAX_CONTENT };

/** How wide an item has to be at least, for tracks whose minimum is auto */
static int minimum_width(const struct grid_ctx *ctx, const struct item *item)
{
	const struct box *box = item->box;
	const struct axis *axis = &ctx->axis[COLUMNS];
	int i, fixed = 0, content = box->min_width * SUB, limit;
	float frac = 0;
	css_fixed value = 0;
	css_unit unit = CSS_UNIT_PX;
	int width;

	if (css_computed_width_px(box->style, &ctx->content->unit_len_ctx, -1,
			&width) == CSS_WIDTH_SET)
		return content;

	if (css_computed_min_width_is_auto(box->style) == false ||
			box_overflow_x(box) !=
				CSS_OVERFLOW_VISIBLE) {
		calculate_mbp_width(&ctx->content->unit_len_ctx, box->style,
				LEFT, true, true, true, &fixed, &frac);
		calculate_mbp_width(&ctx->content->unit_len_ctx, box->style,
				RIGHT, true, true, true, &fixed, &frac);
		if (css_computed_min_width(box->style, &value, &unit) ==
				CSS_MIN_WIDTH_SET && unit != CSS_UNIT_PCT) {
			int px = FIXTOINT(css_unit_len2device_px(box->style,
					&ctx->content->unit_len_ctx, value,
					unit));

			if (css_computed_box_sizing(box->style) ==
					CSS_BOX_SIZING_BORDER_BOX) {
				int inner = 0;

				calculate_mbp_width(
						&ctx->content->unit_len_ctx,
						box->style, LEFT, false, true,
						true, &inner, &frac);
				calculate_mbp_width(
						&ctx->content->unit_len_ctx,
						box->style, RIGHT, false, true,
						true, &inner, &frac);
				px = max(px - inner, 0);
			}
			fixed += px;
		}
		return max(fixed, 0) * SUB;
	}

	/* Nor more than tracks with a fixed size have */
	limit = gaps(axis, item->start[COLUMNS], item->span[COLUMNS]);
	for (i = 0; i < item->span[COLUMNS]; i++) {
		const struct track *track = &axis->track[
				item->start[COLUMNS] + i];

		if (is_flexible(track) && item->span[COLUMNS] > 1)
			return 0;
		if (is_flexible(track) || is_intrinsic(&track->max) ||
				track->limit == INFINITE)
			return content;
		limit += track->limit;
	}
	return min(content, limit);
}

static int contribution(const struct grid_ctx *ctx, int which,
		const struct item *item, enum contribution kind)
{
	const struct box *box = item->box;

	if (which == ROWS)
		return max(box->height + lh__delta_outer_height(box), 0) * SUB;
	if (kind == AS_MINIMUM)
		return minimum_width(ctx, item);
	return (kind == AS_MIN_CONTENT ? box->min_width : box->max_width) *
			SUB;
}

/** Whether a track grows in a pass over the items */
typedef bool (*grows_fn)(const struct track *track);

static bool min_is_intrinsic(const struct track *track)
{
	return is_intrinsic(&track->min);
}
static bool min_is_content(const struct track *track)
{
	return track->min.type == CSS_GRID_SIZE_MIN_CONTENT ||
			track->min.type == CSS_GRID_SIZE_MAX_CONTENT;
}
static bool min_is_max_content(const struct track *track)
{
	return track->min.type == CSS_GRID_SIZE_MAX_CONTENT;
}
static bool max_is_intrinsic(const struct track *track)
{
	return is_intrinsic(&track->max);
}
static bool max_is_max_content(const struct track *track)
{
	return track->max.type == CSS_GRID_SIZE_AUTO ||
			track->max.type == CSS_GRID_SIZE_MAX_CONTENT;
}

/**
 * Share what an item needs beyond its tracks among them
 *
 * \param limits    Whether it is their limits that grow
 * \param flexible  Whether only those with fr grow, by their fr
 */
static void share_out(struct axis *axis, const struct item *item, int which,
		int needed, grows_fn grows, bool limits, bool flexible)
{
	struct track *track = &axis->track[item->start[which]];
	const int span = item->span[which];
	int space = needed - gaps(axis, item->start[which], span);
	int64_t factors = 0;
	int i, n = 0, pass;

#define GROWS(t) (grows(t) && (flexible == false || is_flexible(t)) && \
		(t)->collapsed == false)
	for (i = 0; i < span; i++) {
		track[i].add = 0;
		space -= limits && track[i].limit != INFINITE ?
				track[i].limit : track[i].base;
		if (GROWS(&track[i])) {
			n++;
			if (flexible)
				factors += track[i].max.value;
		}
	}
	if (space <= 0 || n == 0)
		return;

	if (flexible && factors > 0) {
		for (i = 0; i < span; i++) {
			if (GROWS(&track[i]))
				track[i].add = (int64_t) space *
						track[i].max.value / factors;
		}
	} else if (limits || flexible) {
		for (i = 0; i < span; i++) {
			if (GROWS(&track[i])) {
				track[i].add = space / n;
				space -= space / n--;
			}
		}
	} else {
		/* Up to their limits, as long as one is below */
		while (space > 0) {
			n = 0;
			for (i = 0; i < span; i++) {
				if (GROWS(&track[i]) && track[i].base +
						track[i].add < min(
						track[i].limit, track[i].fit))
					n++;
			}
			if (n == 0)
				break;
			for (i = 0; i < span && n > 0; i++) {
				int room = min(track[i].limit, track[i].fit);

				if (GROWS(&track[i]) == false ||
						track[i].base + track[i].add >=
						room)
					continue;
				if (room != INFINITE)
					room -= track[i].base + track[i].add;
				room = min(room, (space + n - 1) / n);
				track[i].add += room;
				space -= room;
				n--;
			}
		}
		/* Beyond them, rather where the content may set the limit */
		for (pass = 0; pass < 2 && space > 0; pass++) {
			n = 0;
			for (i = 0; i < span; i++)
				n += GROWS(&track[i]) && (pass == 1 ||
						max_is_intrinsic(&track[i]));
			for (i = 0; i < span && n > 0; i++) {
				if (GROWS(&track[i]) && (pass == 1 ||
						max_is_intrinsic(&track[i]))) {
					int part = space / n--;

					track[i].add += part;
					space -= part;
				}
			}
		}
	}
	for (i = 0; i < span; i++)
		track[i].planned = max(track[i].planned, track[i].add);
#undef GROWS
}

static bool crosses_flexible(const struct axis *axis, const struct item *item,
		int which)
{
	int i;

	for (i = 0; i < item->span[which]; i++) {
		if (is_flexible(&axis->track[item->start[which] + i]))
			return true;
	}
	return false;
}

/** One pass over the items of a span, 0 for those on flexible tracks */
static void grow(struct grid_ctx *ctx, int which, int span,
		enum contribution kind, grows_fn grows, bool limits)
{
	struct axis *axis = &ctx->axis[which];
	int i;

	for (i = 0; i < axis->count; i++)
		axis->track[i].planned = 0;
	for (i = 0; i < ctx->items; i++) {
		const struct item *item = &ctx->item[i];

		if (span != 0 && item->span[which] != span)
			continue;
		if (crosses_flexible(axis, item, which) != (span == 0))
			continue;
		share_out(axis, item, which, contribution(ctx, which, item,
				kind), grows, limits, span == 0);
	}
	for (i = 0; i < axis->count; i++) {
		struct track *track = &axis->track[i];

		if (limits == false) {
			track->base += track->planned;
			track->limit = max(track->limit, track->base);
		} else if (track->planned > 0) {
			track->limit = (track->limit == INFINITE ?
					track->base : track->limit) +
					track->planned;
		}
	}
}

/** The size of 1fr, in SUB / 1024, if some tracks are to fill a space */
static int64_t find_fr(const struct axis *axis, int start, int count,
		int space)
{
	int64_t size = 0;
	int tries;

	space -= gaps(axis, start, count);
	/* Tracks that need more than their part are left out, then again */
	for (tries = 0; tries <= count; tries++) {
		int64_t factors = 0, left = space;
		int64_t next;
		int i;

		for (i = start; i < start + count; i++) {
			const struct track *track = &axis->track[i];

			if (is_flexible(track) && (tries == 0 ||
					((size * track->max.value) >> 20) >=
					track->base))
				factors += track->max.value;
			else
				left -= track->base;
		}
		next = left <= 0 ? 0 : (left << 20) / max(factors,
				(int64_t) F_1);
		if (tries > 0 && next >= size)
			break;
		size = next;
	}
	return size;
}

static void size_flexible(struct grid_ctx *ctx, int which, int available)
{
	struct axis *axis = &ctx->axis[which];
	bool some = false;
	int64_t fr = 0;
	int i;

	for (i = 0; i < axis->count; i++)
		some |= is_flexible(&axis->track[i]);
	if (some == false || available == MIN_CONTENT)
		return;

	if (available >= 0) {
		fr = find_fr(axis, 0, axis->count, available);
	} else {
		for (i = 0; i < axis->count; i++) {
			const struct track *track = &axis->track[i];

			if (is_flexible(track))
				fr = max(fr, ((int64_t) track->base << 20) /
						max(track->max.value, F_1));
		}
		for (i = 0; i < ctx->items; i++) {
			const struct item *item = &ctx->item[i];

			if (crosses_flexible(axis, item, which))
				fr = max(fr, find_fr(axis, item->start[which],
						item->span[which],
						contribution(ctx, which, item,
							AS_MAX_CONTENT)));
		}
	}
	for (i = 0; i < axis->count; i++) {
		struct track *track = &axis->track[i];

		if (is_flexible(track))
			track->base = max(track->base,
					(fr * track->max.value) >> 20);
	}
}

/**
 * Find the sizes of all tracks of an axis
 *
 * \param available  Size of the grid in SUB, MIN_CONTENT or MAX_CONTENT
 * \param stretch    Whether tracks with auto take the rest
 */
static void size_tracks(struct grid_ctx *ctx, int which, int available,
		bool stretch)
{
	struct axis *axis = &ctx->axis[which];
	int i, span, longest = 0, shortest = INT_MAX, left;
	bool flexible = false;

	for (i = 0; i < axis->count; i++) {
		struct track *track = &axis->track[i];
		int low = fixed_size(ctx, &track->min, available);
		int high = fixed_size(ctx, &track->max, available);

		/* A percentage of what is not known yet is auto */
		if (low == AUTO && is_intrinsic(&track->min) == false)
			track->min.type = CSS_GRID_SIZE_AUTO;
		if (high == AUTO && is_intrinsic(&track->max) == false &&
				is_flexible(track) == false)
			track->max.type = CSS_GRID_SIZE_AUTO;
		track->base = low == AUTO ? 0 : low;
		track->limit = high == AUTO ? INFINITE : max(high,
				track->base);
		if (track->collapsed) {
			track->base = track->limit = 0;
			track->min.type = track->max.type =
					CSS_GRID_SIZE_LENGTH;
		}
		flexible |= is_flexible(track);
	}

	for (i = 0; i < ctx->items; i++) {
		longest = max(longest, ctx->item[i].span[which]);
		shortest = min(shortest, ctx->item[i].span[which]);
	}
	for (span = shortest; span <= longest; span++) {
		for (i = 0; i < ctx->items; i++) {
			if (ctx->item[i].span[which] == span)
				break;
		}
		if (i == ctx->items)
			continue;
		grow(ctx, which, span, AS_MINIMUM, min_is_intrinsic, false);
		grow(ctx, which, span, AS_MIN_CONTENT, min_is_content, false);
		grow(ctx, which, span, AS_MAX_CONTENT, min_is_max_content,
				false);
		grow(ctx, which, span, AS_MIN_CONTENT, max_is_intrinsic, true);
		grow(ctx, which, span, AS_MAX_CONTENT, max_is_max_content,
				true);
	}
	if (flexible) {
		grow(ctx, which, 0, AS_MINIMUM, min_is_intrinsic, false);
		grow(ctx, which, 0, AS_MIN_CONTENT, min_is_content, false);
		grow(ctx, which, 0, AS_MAX_CONTENT, min_is_max_content, false);
	}

	for (i = 0; i < axis->count; i++) {
		struct track *track = &axis->track[i];

		if (track->limit == INFINITE)
			track->limit = track->base;
		track->limit = max(track->base, min(track->limit, track->fit));
		if (available == MAX_CONTENT)
			track->base = track->limit;
	}

	/* Up to their limits */
	left = available < 0 ? 0 : available - used(axis);
	while (left > 0) {
		int n = 0;

		for (i = 0; i < axis->count; i++)
			n += axis->track[i].base < axis->track[i].limit;
		if (n == 0)
			break;
		for (i = 0; i < axis->count; i++) {
			struct track *track = &axis->track[i];

			if (track->base < track->limit) {
				int part = min((left + n - 1) / n,
						track->limit - track->base);

				track->base += part;
				left -= part;
				n--;
			}
		}
	}

	size_flexible(ctx, which, available);

	left = available < 0 ? 0 : available - used(axis);
	if (stretch && left > 0) {
		int n = 0;

		for (i = 0; i < axis->count; i++)
			n += axis->track[i].max.type == CSS_GRID_SIZE_AUTO &&
					axis->track[i].fit == INFINITE;
		for (i = 0; i < axis->count && n > 0; i++) {
			struct track *track = &axis->track[i];

			if (track->max.type == CSS_GRID_SIZE_AUTO &&
					track->fit == INFINITE) {
				int part = left / n--;

				track->base += part;
				left -= part;
			}
		}
	}
}

/** Find where the tracks are, with the space that is left around them */
static void position_tracks(struct axis *axis, int available,
		enum css_justify_content_e align)
{
	int left = available - used(axis);
	int i, n = 0, pos = 0, between = 0;
	bool first = true;

	for (i = 0; i < axis->count; i++)
		n += axis->track[i].collapsed == false;
	switch (align) {
	case CSS_JUSTIFY_CONTENT_FLEX_END:
		pos = left;
		break;
	case CSS_JUSTIFY_CONTENT_CENTER:
		pos = left / 2;
		break;
	case CSS_JUSTIFY_CONTENT_SPACE_BETWEEN:
		if (left > 0 && n > 1)
			between = left / (n - 1);
		break;
	case CSS_JUSTIFY_CONTENT_SPACE_AROUND:
		if (left > 0 && n > 0) {
			between = left / n;
			pos = between / 2;
		}
		break;
	case CSS_JUSTIFY_CONTENT_SPACE_EVENLY:
		if (left > 0)
			pos = between = left / (n + 1);
		break;
	default:
		break;
	}
	for (i = 0; i < axis->count; i++) {
		struct track *track = &axis->track[i];

		if (track->collapsed == false) {
			if (first == false)
				pos += axis->gap + between;
			first = false;
		}
		track->pos = pos;
		pos += track->base;
	}
}

/** Where the area of an item is on an axis, in pixels */
static void find_area(const struct axis *axis, const struct item *item,
		int which, int *start, int *size)
{
	const struct track *last = &axis->track[item->start[which] +
			item->span[which] - 1];

	*start = PX(axis->track[item->start[which]].pos);
	*size = PX(last->pos + last->base) - *start;
}

/* ── The whole ─────────────────────────────────────────────────────────── */

static void destroy(struct grid_ctx *ctx)
{
	int i;

	for (i = 0; i < 2; i++) {
		free(ctx->axis[i].track);
		free(ctx->axis[i].name);
	}
	free(ctx->item);
	free(ctx->cells);
}

/** Find all tracks, and the place of each item among them
 *
 * \param width, height  Of the grid in SUB, negative if not known */
static bool prepare(struct grid_ctx *ctx, html_content *content,
		struct box *grid, int width, int height)
{
	struct axis *columns = &ctx->axis[COLUMNS], *rows = &ctx->axis[ROWS];
	const css_computed_style *style = grid->style;
	lwc_string *list = NULL;
	struct box *box;
	int i, j;

	memset(ctx, 0, sizeof(*ctx));
	ctx->content = content;
	ctx->grid = grid;
	columns->gap = SUB * lh__gap(grid, &content->unit_len_ctx, COLUMNS,
			width < 0 ? -1 : width / SUB);
	rows->gap = SUB * lh__gap(grid, &content->unit_len_ctx, ROWS,
			height < 0 ? -1 : height / SUB);

	if ((css_computed_grid_template_columns(style, &list) ==
			CSS_GRID_SET && add_explicit_tracks(ctx, columns,
			list, width) == false) ||
			(css_computed_grid_template_rows(style, &list) ==
			CSS_GRID_SET && add_explicit_tracks(ctx, rows, list,
			height) == false) ||
			add_areas(ctx) == false)
		return false;
	columns->explicit_count = max(columns->explicit_count, columns->count);
	rows->explicit_count = max(rows->explicit_count, rows->count);

	for (box = grid->children; box != NULL; box = box->next)
		ctx->items++;
	ctx->item = calloc(max(ctx->items, 1), sizeof(*ctx->item));
	if (ctx->item == NULL)
		return false;
	ctx->items = 0;
	for (box = grid->children; box != NULL; box = box->next) {
		struct item *item = &ctx->item[ctx->items];
		struct line start, end;

		if (lh__box_is_absolute(box))
			continue;
		item->box = box;
		item->index = ctx->items++;
		css_computed_order(box->style, &item->order);
#define LINE(side) read_line(css_computed_grid_##side(box->style, &list), list)
		list = NULL;
		start = LINE(column_start);
		end = LINE(column_end);
		place_on_axis(columns, item, COLUMNS, start, end);
		start = LINE(row_start);
		end = LINE(row_end);
		place_on_axis(rows, item, ROWS, start, end);
#undef LINE
	}
	qsort(ctx->item, ctx->items, sizeof(*ctx->item), compare_order);

	if (place_items(ctx) == false ||
			add_implicit_tracks(ctx, COLUMNS, width) == false ||
			add_implicit_tracks(ctx, ROWS, height) == false)
		return false;

	for (i = 0; i < 2; i++) {
		struct axis *axis = &ctx->axis[i];

		for (j = 0; j < axis->count; j++)
			axis->track[j].collapsed = axis->track[j].repeated;
		for (j = 0; j < ctx->items; j++) {
			const struct item *item = &ctx->item[j];
			int k;

			for (k = 0; k < item->span[i]; k++)
				axis->track[item->start[i] + k].collapsed =
						false;
		}
	}
	return true;
}

/* Documented in layout_internal.h */
bool layout_minmax_grid(struct box *grid, const html_content *content,
		int *min_width, int *max_width)
{
	struct grid_ctx ctx;
	bool ok = prepare(&ctx, (html_content *) content, grid, -1, -1);

	if (ok) {
		size_tracks(&ctx, COLUMNS, MIN_CONTENT, false);
		*min_width = PX(used(&ctx.axis[COLUMNS]));
		size_tracks(&ctx, COLUMNS, MAX_CONTENT, false);
		*max_width = max(*min_width, PX(used(&ctx.axis[COLUMNS])));
	}
	destroy(&ctx);
	return ok;
}

/** Find the width of an item and lay it out */
static bool layout_item(struct grid_ctx *ctx, struct item *item)
{
	struct box *box = item->box;
	enum css_justify_self_e align = css_computed_justify_self(box->style);
	int x, available, width, max_width, min_width, height;
	bool is_auto;

	if (align == CSS_JUSTIFY_SELF_AUTO)
		align = css_computed_justify_items(ctx->grid->style);
	find_area(&ctx->axis[COLUMNS], item, COLUMNS, &x, &available);

	box->float_container = box->parent;
	layout_find_dimensions(&ctx->content->unit_len_ctx, available, -1, box,
			box->style, &width, &height, &max_width, &min_width,
			&item->max_height, &item->min_height, box->margin,
			box->padding, box->border);
	box->float_container = NULL;

	if (box->object != NULL && (box->flags & REPLACE_DIM) == 0 &&
			content_get_type(box->object) != CONTENT_HTML)
		layout_get_object_dimensions(&ctx->content->unit_len_ctx,
				box, &width, &height, min_width,
				max_width, item->min_height, item->max_height);

	is_auto = width == AUTO;
	if (is_auto) {
		int outer = lh__delta_outer_width(box);
		css_fixed ratio_w, ratio_h;

		if (align == CSS_JUSTIFY_SELF_STRETCH &&
				box->margin[LEFT] != AUTO &&
				box->margin[RIGHT] != AUTO &&
				lh__box_is_replace(box) == false)
			width = available - outer;
		else
			width = min(max(box->min_width, available),
					box->max_width) - outer;
		if (max_width >= 0 && width > max_width)
			width = max_width;
		width = max(width, max(min_width, 0));
		if (height == AUTO && css_computed_aspect_ratio(box->style,
				&ratio_w, &ratio_h) ==
				CSS_ASPECT_RATIO_RATIO && ratio_w > 0 &&
				ratio_h > 0)
			height = (int64_t) width * ratio_h / ratio_w;
	} else {
		if (max_width >= 0 && width > max_width)
			width = max_width;
		width = max(width, min_width);
	}
	box->width = width;
	box->height = height;

	if (layout_item_box(box, width, AUTO, ctx->content) == false)
		return false;
	if (box->height == AUTO)
		box->height = 0;
	if (item->max_height >= 0)
		box->height = min(box->height, item->max_height);
	box->height = max(box->height, item->min_height);

	/* The space beside it */
	available -= box->width + lh__delta_outer_width(box);
	if (box->margin[LEFT] == AUTO || box->margin[RIGHT] == AUTO) {
		bool both = box->margin[LEFT] == box->margin[RIGHT];
		int part = max(available, 0);

		if (both) {
			box->margin[LEFT] = part / 2;
			box->margin[RIGHT] = part - part / 2;
		} else {
			box->margin[box->margin[LEFT] == AUTO ? LEFT :
					RIGHT] = part;
		}
	} else if (align == CSS_JUSTIFY_SELF_FLEX_END) {
		x += available;
	} else if (align == CSS_JUSTIFY_SELF_CENTER) {
		x += available / 2;
	}
	box->x = ctx->grid->padding[LEFT] + x + box->margin[LEFT] +
			box->border[LEFT].width;
	return true;
}

/** Place an item in its rows */
static bool align_item(struct grid_ctx *ctx, struct item *item)
{
	struct box *box = item->box;
	enum css_align_self_e align = lh__box_align_self(ctx->grid, box);
	css_fixed value, ratio;
	css_unit unit;
	int y, available, left;

	find_area(&ctx->axis[ROWS], item, ROWS, &y, &available);
	left = available - box->height - lh__delta_outer_height(box);

	if (box->margin[TOP] == AUTO || box->margin[BOTTOM] == AUTO) {
		int part = max(left, 0);

		if (box->margin[TOP] == box->margin[BOTTOM]) {
			box->margin[TOP] = part / 2;
			box->margin[BOTTOM] = part - part / 2;
		} else {
			box->margin[box->margin[TOP] == AUTO ? TOP : BOTTOM] =
					part;
		}
	} else if (align == CSS_ALIGN_SELF_FLEX_END) {
		y += left;
	} else if (align == CSS_ALIGN_SELF_CENTER) {
		y += left / 2;
	} else if (align == CSS_ALIGN_SELF_STRETCH && left != 0 &&
			box->type != BOX_TABLE &&
			lh__box_is_replace(box) == false &&
			css_computed_height(box->style, &value, &unit) ==
				CSS_HEIGHT_AUTO &&
			css_computed_aspect_ratio(box->style, &value,
				&ratio) != CSS_ASPECT_RATIO_RATIO) {
		int height = max(box->height + left, 0);

		if (item->max_height >= 0)
			height = min(height, item->max_height);
		height = max(height, item->min_height);
		if (height != box->height && layout_stretch_item(box, height,
				ctx->content) == false)
			return false;
	}
	box->y = ctx->grid->padding[TOP] + y + box->margin[TOP] +
			box->border[TOP].width;
	return true;
}

/* Documented in layout_internal.h */
bool layout_grid(struct box *grid, int available_width, int height,
		html_content *content)
{
	enum css_justify_content_e justify;
	enum css_align_content_e align;
	/* By the values of css_align_content_e */
	static const enum css_justify_content_e as_justify[] = {
		CSS_JUSTIFY_CONTENT_NORMAL, CSS_JUSTIFY_CONTENT_NORMAL,
		CSS_JUSTIFY_CONTENT_FLEX_START, CSS_JUSTIFY_CONTENT_FLEX_END,
		CSS_JUSTIFY_CONTENT_CENTER, CSS_JUSTIFY_CONTENT_SPACE_BETWEEN,
		CSS_JUSTIFY_CONTENT_SPACE_AROUND,
		CSS_JUSTIFY_CONTENT_SPACE_EVENLY
	};
	int max_height, min_height, width, rows, i;
	struct grid_ctx ctx;
	struct box *box;
	bool ok;

	layout_find_dimensions(&content->unit_len_ctx, available_width, -1,
			grid, grid->style, NULL, &grid->height, NULL, NULL,
			&max_height, &min_height, grid->margin, grid->padding,
			grid->border);
	if (height != AUTO)
		grid->height = height;
	if (grid->height != AUTO) {
		if (max_height >= 0)
			grid->height = min(grid->height, max_height);
		grid->height = max(grid->height, min_height);
	}
	width = max(min(available_width, grid->width), 0) * SUB;
	rows = grid->height == AUTO ? MAX_CONTENT : grid->height * SUB;

	ok = prepare(&ctx, content, grid, width, rows);
	if (ok == false)
		goto done;

	justify = css_computed_justify_content(grid->style);
	align = css_computed_align_content(grid->style);
	size_tracks(&ctx, COLUMNS, width,
			justify == CSS_JUSTIFY_CONTENT_NORMAL);
	position_tracks(&ctx.axis[COLUMNS], width, justify);
	for (i = 0; i < ctx.items && ok; i++)
		ok = layout_item(&ctx, &ctx.item[i]);
	if (ok == false)
		goto done;

	size_tracks(&ctx, ROWS, rows, align == CSS_ALIGN_CONTENT_STRETCH);
	if (grid->height == AUTO) {
		int natural = PX(used(&ctx.axis[ROWS]));

		grid->height = natural;
		if (max_height >= 0)
			grid->height = min(grid->height, max_height);
		grid->height = max(grid->height, min_height);
		rows = grid->height * SUB;
		/* With a limit in the way the height is known after all */
		if (grid->height != natural)
			size_tracks(&ctx, ROWS, rows,
					align == CSS_ALIGN_CONTENT_STRETCH);
	}
	position_tracks(&ctx.axis[ROWS], rows, as_justify[align]);
	for (i = 0; i < ctx.items && ok; i++)
		ok = align_item(&ctx, &ctx.item[i]);

	for (box = grid->children; box != NULL; box = box->next) {
		if (lh__box_is_absolute(box)) {
			box->x = grid->padding[LEFT];
			box->y = grid->padding[TOP];
		}
	}
done:
	destroy(&ctx);
	return ok;
}
