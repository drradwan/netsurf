/*
 * Copyright 2008 Vincent Sanders <vince@simtec.co.uk>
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

#include <time.h>
#include <stdlib.h>

#include "utils/sys_time.h"
#include "utils/log.h"

#include "framebuffer/schedule.h"

/* linked list of scheduled callbacks */
static struct nscallback *schedule_list = NULL;

/**
 * scheduled callback.
 */
struct nscallback
{
        struct nscallback *next;
	struct timeval tv;
	void (*callback)(void *p);
	void *p;
};

/**
 * Unschedule a callback.
 *
 * \param  callback  callback function
 * \param  p         user parameter, passed to callback function
 *
 * All scheduled callbacks matching both callback and p are removed.
 */
static nserror schedule_remove(void (*callback)(void *p), void *p)
{
        struct nscallback *cur_nscb;
        struct nscallback *prev_nscb;        struct nscallback *unlnk_nscb;

	/* check there is something on the list to remove */
        if (schedule_list == NULL) {
                return NSERROR_OK;
	}

	NSLOG(schedule, DEBUG, "removing %p, %p", callback, p);

        cur_nscb = schedule_list;
        prev_nscb = NULL;

        while (cur_nscb != NULL) {
                if ((cur_nscb->callback ==  callback) &&
                    (cur_nscb->p ==  p)) {
                        /* item to remove */

                        NSLOG(schedule, DEBUG,
			      "callback entry %p removing  %p(%p)",
                             cur_nscb, cur_nscb->callback, cur_nscb->p);

                        /* remove callback */
                        unlnk_nscb = cur_nscb;
                        cur_nscb = unlnk_nscb->next;

                        if (prev_nscb == NULL) {
                                schedule_list = cur_nscb;
                        } else {
                                prev_nscb->next = cur_nscb;
                        }
                        free (unlnk_nscb);
                } else {
                        /* move to next element */
                        prev_nscb = cur_nscb;
                        cur_nscb = prev_nscb->next;
                }
        }

	return NSERROR_OK;
}

/* exported function documented in framebuffer/schedule.h */
nserror framebuffer_schedule(int tival, void (*callback)(void *p), void *p)
{
	struct nscallback *nscb;
	struct timeval tv;
	nserror ret;

	/* ensure uniqueness of the callback and context */
	ret = schedule_remove(callback, p);
	if ((tival < 0) || (ret != NSERROR_OK)) {
		return ret;
	}

	NSLOG(schedule, DEBUG, "Adding %p(%p) in %d", callback, p, tival);

        tv.tv_sec = tival / 1000; /* miliseconds to seconds */
        tv.tv_usec = (tival % 1000) * 1000; /* remainder to microseconds */

	nscb = calloc(1, sizeof(struct nscallback));

	gettimeofday(&nscb->tv, NULL);
	timeradd(&nscb->tv, &tv, &nscb->tv);

	nscb->callback = callback;
	nscb->p = p;

        /* add to list front */
        nscb->next = schedule_list;
        schedule_list = nscb;

	return NSERROR_OK;
}

/* exported interface documented in framebuffer/schedule.h */
bool (*schedule_interrupt)(void);

/* exported function documented in framebuffer/schedule.h */
int schedule_run(void)
{
	bool ran = false;
	struct timeval tv;
        struct nscallback *cur_nscb;
        struct nscallback *prev_nscb;

        if (schedule_list == NULL)
                return -1;

	while (schedule_list != NULL) {
		/* The callback whose time has come and is earliest. The list
		 * is newest first, so taking the first one that is due ran
		 * several due callbacks newest first whenever the main loop
		 * polled late; a timer set for later must not run before one
		 * set for sooner. */
		struct nscallback *due_nscb = NULL;
		struct nscallback *due_prev_nscb = NULL;

		gettimeofday(&tv, NULL);

		cur_nscb = schedule_list;
		prev_nscb = NULL;
		while (cur_nscb != NULL) {
			if (timercmp(&tv, &cur_nscb->tv, >) &&
					(due_nscb == NULL ||
					 /* of the same time the older */
					 !timercmp(&cur_nscb->tv,
						  &due_nscb->tv, >))) {
				due_nscb = cur_nscb;
				due_prev_nscb = prev_nscb;
			}
			prev_nscb = cur_nscb;
			cur_nscb = prev_nscb->next;
		}

		if (due_nscb == NULL) {
			/* nothing left that is due */
			break;
		}
		if (ran && schedule_interrupt != NULL && schedule_interrupt()) {
			return 0;
		}
		ran = true;

		if (due_prev_nscb == NULL) {
			schedule_list = due_nscb->next;
		} else {
			due_prev_nscb->next = due_nscb->next;
		}

		due_nscb->callback(due_nscb->p);

		free(due_nscb);
	}

	return schedule_next();
}

/* exported function documented in framebuffer/schedule.h */
int schedule_next(void)
{
	struct timeval now;
	struct timeval nexttime;
	struct timeval rettime;
	struct nscallback *cur_nscb;

	if (schedule_list == NULL) {
		return -1; /* no more callbacks scheduled */
	}

	/* the time of the soonest callback left */
	nexttime = schedule_list->tv;
	for (cur_nscb = schedule_list->next; cur_nscb != NULL;
			cur_nscb = cur_nscb->next) {
		if (timercmp(&nexttime, &cur_nscb->tv, >)) {
			nexttime = cur_nscb->tv;
		}
	}

	gettimeofday(&now, NULL);
	if (timercmp(&nexttime, &now, <)) {
		return 0;
	}

	/* make rettime relative to now */
	timersub(&nexttime, &now, &rettime);

	NSLOG(schedule, DEBUG,
	      "returning time to next event as %ldms",
	      (rettime.tv_sec * 1000) + (rettime.tv_usec / 1000));

	/* next event time in milliseconds (24days max wait), rounded up: it is
	 * not due a moment before */
	return (rettime.tv_sec * 1000) + (rettime.tv_usec + 999) / 1000;
}

void list_schedule(void)
{
	struct timeval tv;
        struct nscallback *cur_nscb;

	gettimeofday(&tv, NULL);

        NSLOG(netsurf, INFO, "schedule list at %ld:%ld", tv.tv_sec,
              tv.tv_usec);

        cur_nscb = schedule_list;

        while (cur_nscb != NULL) {
                NSLOG(netsurf, INFO, "Schedule %p at %ld:%ld", cur_nscb,
                      cur_nscb->tv.tv_sec, cur_nscb->tv.tv_usec);
                cur_nscb = cur_nscb->next;
        }
}


/*
 * Local Variables:
 * c-basic-offset:8
 * End:
 */
