// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The calendar's events, shared by Calendar (calendar/ztcalendar.c), which
 * keeps them, and ztalarmd (alarms/ztalarmd.c), which shows their reminders.
 *
 * ~/.local/share/ztmetro/calendar, one event a line, tab-separated:
 *   ID  YYYY-MM-DD  HH:MM  MINUTES  ALLDAY  REPEAT  REMIND  TITLE  PLACE
 * The date and time are the wall clock's where the phone is (an event at
 * 9:00 stays at 9:00 across a change to summer time). MINUTES is how long it
 * lasts; an all-day event starts at 0:00 and lasts the day. REPEAT: 0 never,
 * 1 every day, 2 every week, 3 every month (on the same date; a month without
 * it is skipped), 4 every year. REMIND: minutes before its start, -1 none.
 * Only Calendar writes it; it tells ztalarmd "calendar" afterwards.
 */
#ifndef ZRNCAL_H
#define ZRNCAL_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CAL_MAX 512

enum { CAL_ONCE, CAL_DAILY, CAL_WEEKLY, CAL_MONTHLY, CAL_YEARLY };

struct cal_event {
	unsigned id;
	int y, mo, d;		/* the first time it happens */
	int hh, mm;
	int minutes;		/* how long */
	bool allday;
	int repeat;
	int remind;		/* minutes before; -1 none */
	char title[96];
	char place[96];
};

static inline void cal_clean(char *s) {
	for (; *s; s++) {
		if ((unsigned char)*s < ' ') *s = ' ';
	}
}

static inline int cal_load(const char *path, struct cal_event *ev, int max) {
	int n = 0;
	char line[512];
	FILE *f = fopen(path, "r");
	while (f && n < max && fgets(line, sizeof(line), f)) {
		struct cal_event *e = &ev[n];
		int allday;
		memset(e, 0, sizeof(*e));
		line[strcspn(line, "\n")] = 0;
		int got = sscanf(line, "%u\t%d-%d-%d\t%d:%d\t%d\t%d\t%d\t%d\t%95[^\t]\t%95[^\n]", &e->id, &e->y, &e->mo,
			&e->d, &e->hh, &e->mm, &e->minutes, &allday, &e->repeat, &e->remind, e->title, e->place);
		if (got < 10 || !e->id || e->mo < 1 || e->mo > 12 || e->d < 1 || e->d > 31 || e->hh < 0 || e->hh > 23 ||
				e->mm < 0 || e->mm > 59 || e->repeat < 0 || e->repeat > CAL_YEARLY) {
			continue;
		}
		e->allday = allday != 0;
		if (e->allday) {
			e->hh = e->mm = 0;
			e->minutes = 24 * 60;
		}
		if (e->minutes < 0) e->minutes = 0;
		if (!strcmp(e->title, " ")) e->title[0] = 0;	/* (an empty field kept its tab) */
		if (!strcmp(e->place, " ")) e->place[0] = 0;
		n++;
	}
	if (f) fclose(f);
	return n;
}

static inline bool cal_save(const char *path, const struct cal_event *ev, int n) {
	char tmp[4200];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return false;
	for (int i = 0; i < n; i++) {
		const struct cal_event *e = &ev[i];
		char title[96], place[96];
		snprintf(title, sizeof(title), "%s", e->title[0] ? e->title : " ");
		snprintf(place, sizeof(place), "%s", e->place[0] ? e->place : " ");
		cal_clean(title);
		cal_clean(place);
		fprintf(f, "%u\t%04d-%02d-%02d\t%02d:%02d\t%d\t%d\t%d\t%d\t%s\t%s\n", e->id, e->y, e->mo, e->d, e->hh,
			e->mm, e->minutes, e->allday, e->repeat, e->remind, title, place);
	}
	if (fflush(f) != 0 || fsync(fileno(f)) != 0) {
		fclose(f);
		unlink(tmp);
		return false;
	}
	fclose(f);
	return rename(tmp, path) == 0;
}

/* The k-th time it happens (0 the first): false if there is none (once,
 * past the first; a month without its date). */
static inline bool cal_occ(const struct cal_event *e, long k, time_t *start) {
	if (k < 0 || (e->repeat == CAL_ONCE && k > 0)) return false;
	struct tm t = { 0 };
	t.tm_year = e->y - 1900;
	t.tm_mon = e->mo - 1;
	t.tm_mday = e->d;
	t.tm_hour = e->allday ? 0 : e->hh;
	t.tm_min = e->allday ? 0 : e->mm;
	t.tm_isdst = -1;
	switch (e->repeat) {
	case CAL_DAILY: t.tm_mday += (int)k; break;
	case CAL_WEEKLY: t.tm_mday += 7 * (int)k; break;
	case CAL_MONTHLY: t.tm_mon += (int)k; break;
	case CAL_YEARLY: t.tm_year += (int)k; break;
	}
	time_t s = mktime(&t);
	if (s == (time_t)-1) return false;
	if ((e->repeat == CAL_MONTHLY || e->repeat == CAL_YEARLY || k == 0) && t.tm_mday != e->d) return false;
	*start = s;
	return true;
}

/* The first time it happens whose start + offset (seconds) is after `from`:
 * offset its length, for what is still on at `from`; minus its reminder, for
 * the next reminder after `from`. False if it never does again. */
static inline bool cal_next(const struct cal_event *e, time_t from, long offset, time_t *start) {
	time_t first;
	long k = 0;
	if (!cal_occ(e, 0, &first)) {
		/* (the first date does not exist, e.g. the 31st of a short month:
		 * a monthly one goes on from the next month that has it) */
		if (e->repeat != CAL_MONTHLY && e->repeat != CAL_YEARLY) return false;
		struct tm t = { 0 };
		t.tm_year = e->y - 1900;
		t.tm_mon = e->mo - 1;
		t.tm_mday = 1;
		t.tm_isdst = -1;
		first = mktime(&t);
	}
	if (from > first + offset) {
		double diff = difftime(from, first + offset);
		switch (e->repeat) {
		case CAL_ONCE: return false;
		case CAL_DAILY: k = (long)(diff / 86400) - 2; break;
		case CAL_WEEKLY: k = (long)(diff / (7 * 86400)) - 2; break;
		case CAL_MONTHLY: k = (long)(diff / (31 * 86400.0)) - 1; break;
		case CAL_YEARLY: k = (long)(diff / (366 * 86400.0)) - 1; break;
		}
		if (k < 0) k = 0;
	}
	for (int i = 0; i < 64; i++, k++) {
		time_t s;
		if (!cal_occ(e, k, &s)) {
			if (e->repeat == CAL_ONCE) return false;
			continue;
		}
		if (s + offset > from) {
			*start = s;
			return true;
		}
	}
	return false;
}

#endif
