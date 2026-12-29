// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Calendar: what is coming up (agenda) and the month, as the two tabs of a
 * pivot; a day's own page; and an event's page, to make one or change it
 * (subject, place, date, all day or a start and a length, a reminder, and
 * whether it repeats).
 *
 * The events are this app's (calendar/zrncal.h: ~/.local/share/ztmetro/
 * calendar); ztalarmd shows their reminders, told "calendar" after a change.
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "zrncal.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <sys/stat.h>

#define MARGIN ZMC_MARGIN
#define AGENDA_DAYS 30

enum { P_AGENDA, P_MONTH, P_DAY, P_EDIT, P_PAD };

enum {
	ACT_ADD = 1, ACT_OPEN, ACT_DAY, ACT_MONTH_PREV, ACT_MONTH_NEXT, ACT_MONTH_NOW,
	ACT_BOX, ACT_E_DAY, ACT_E_MONTH, ACT_E_YEAR, ACT_E_HOUR, ACT_E_MIN, ACT_ALLDAY,
	ACT_P_LENGTH, ACT_P_REMIND, ACT_P_REPEAT, ACT_SAVE, ACT_DELETE,
	ACT_PAD, ACT_PAD_KEY, ACT_PAD_ERASE, ACT_PAD_DONE,
};

static struct cal_event events[CAL_MAX];
static int n_events;
static char cal_path[PATH_MAX], ctl_path[PATH_MAX];

/* the month shown, and the day opened */
static int month_y, month_m;
static int day_y, day_m, day_d;

/* the event being made or changed (id 0: a new one) */
static struct cal_event edit;
static int focus;		/* 1 subject, 2 place, 0 neither */
static int edit_from = P_AGENDA, day_from = P_AGENDA;	/* where back goes */
static int open_picker;
static char pad_digits[8], pad_note[64];

static const char *const MONTHS[12] = { "january", "february", "march", "april", "may", "june", "july",
	"august", "september", "october", "november", "december" };
static const char *const MON3[12] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct",
	"nov", "dec" };
static const char *const WEEKDAYS[7] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday",
	"saturday" };

static const int LENGTHS[] = { 0, 15, 30, 45, 60, 90, 120, 180, 240, 480 };
static const char *const LENGTH_NAMES[] = { "no length", "15 minutes", "30 minutes", "45 minutes", "1 hour",
	"1.5 hours", "2 hours", "3 hours", "4 hours", "8 hours" };
#define N_LENGTHS 10
static const int REMINDS[] = { -1, 0, 5, 15, 30, 60, 120, 1440, 2880, 10080 };
static const char *const REMIND_NAMES[] = { "none", "at the start", "5 minutes before", "15 minutes before",
	"30 minutes before", "1 hour before", "2 hours before", "1 day before", "2 days before", "1 week before" };
#define N_REMINDS 10
static const char *const REPEAT_NAMES[] = { "never", "every day", "every week", "every month", "every year" };
#define N_REPEATS 5

/* ---- the events, and ztalarmd ---- */

static void load(void) {
	n_events = cal_load(cal_path, events, CAL_MAX);
}

static void tell_alarmd(void) {
	int fd = open(ctl_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "ztcalendar: ztalarmd is not running: no reminders until it is\n");
		return;
	}
	if (write(fd, "calendar\n", 9) != 9) fprintf(stderr, "ztcalendar: could not tell ztalarmd\n");
	close(fd);
}

static void save(void) {
	if (!cal_save(cal_path, events, n_events)) fprintf(stderr, "ztcalendar: the calendar was not saved\n");
	tell_alarmd();
}

/* ---- days ---- */

static time_t day_start(int y, int m, int d) {
	struct tm t = { 0 };
	t.tm_year = y - 1900;
	t.tm_mon = m - 1;
	t.tm_mday = d;
	t.tm_isdst = -1;
	return mktime(&t);
}

/* y, m, d moved by `days` (through months and years) */
static void day_add(int *y, int *m, int *d, int days) {
	struct tm t = { 0 };
	t.tm_year = *y - 1900;
	t.tm_mon = *m - 1;
	t.tm_mday = *d + days;
	t.tm_hour = 12;
	t.tm_isdst = -1;
	mktime(&t);
	*y = t.tm_year + 1900;
	*m = t.tm_mon + 1;
	*d = t.tm_mday;
}

static int days_in(int y, int m) {
	static const int N[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
	return N[m - 1];
}

static int weekday(int y, int m, int d) {
	struct tm t = { 0 };
	t.tm_year = y - 1900;
	t.tm_mon = m - 1;
	t.tm_mday = d;
	t.tm_hour = 12;
	t.tm_isdst = -1;
	mktime(&t);
	return t.tm_wday;	/* 0 Sunday */
}

static void today(int *y, int *m, int *d) {
	time_t now = time(NULL);
	struct tm t;
	localtime_r(&now, &t);
	*y = t.tm_year + 1900;
	*m = t.tm_mon + 1;
	*d = t.tm_mday;
}

/* what happens on a day: the events on it then, by their start */
struct item { int ev; time_t start; };

static int item_cmp(const void *a, const void *b) {
	const struct item *x = a, *y = b;
	bool ax = events[x->ev].allday, ay = events[y->ev].allday;
	if (ax != ay) return ax ? -1 : 1;
	return x->start < y->start ? -1 : x->start > y->start;
}

static int day_items(int y, int m, int d, struct item *out, int max) {
	time_t from = day_start(y, m, d);
	int y2 = y, m2 = m, d2 = d;
	day_add(&y2, &m2, &d2, 1);
	time_t to = day_start(y2, m2, d2);
	int n = 0;
	for (int i = 0; i < n_events && n < max; i++) {
		const struct cal_event *e = &events[i];
		time_t s;
		/* on at some time that day: started before its end, ending after its start */
		long len = e->minutes > 0 ? e->minutes * 60L : 1;
		if (cal_next(e, from, len, &s) && s < to) {
			out[n].ev = i;
			out[n].start = s;
			n++;
		}
	}
	qsort(out, (size_t)n, sizeof(out[0]), item_cmp);
	return n;
}

static bool day_has(int y, int m, int d) {
	struct item one[1];
	return day_items(y, m, d, one, 1) > 0;
}

/* ---- drawing ---- */

static void grey(cairo_t *cr) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
}

static void time_text(const struct cal_event *e, time_t start, char *out, size_t size) {
	if (e->allday) {
		snprintf(out, size, "all day");
		return;
	}
	struct tm a;
	localtime_r(&start, &a);
	if (e->minutes > 0) {
		time_t end = start + e->minutes * 60L;
		struct tm b;
		localtime_r(&end, &b);
		snprintf(out, size, "%d:%02d - %d:%02d", a.tm_hour, a.tm_min, b.tm_hour, b.tm_min);
	} else {
		snprintf(out, size, "%d:%02d", a.tm_hour, a.tm_min);
	}
}

/* an event as a row: its time on the left, its subject and place */
static double event_row(cairo_t *cr, double y, int ev, time_t start) {
	const struct cal_event *e = &events[ev];
	char when[48];
	time_text(e, start, when, sizeof(when));
	zmc_accent(cr);
	cairo_rectangle(cr, MARGIN, y + 2, 5, 46);
	cairo_fill(cr);
	zmc_fg(cr);
	zmc_text_line(cr, e->title[0] ? e->title : "(no subject)", FONT_SEMILIGHT, 20, MARGIN + 16, y - 2,
		zmc.width - 2 * MARGIN - 16);
	grey(cr);
	char sub[200];
	snprintf(sub, sizeof(sub), "%s%s%s", when, e->place[0] ? ", " : "", e->place);
	zmc_text_line(cr, sub, FONT_REGULAR, 14, MARGIN + 16, y + 27, zmc.width - 2 * MARGIN - 16);
	zmc_add_hit(0, y - 4, zmc.width, 60, ACT_OPEN, ev);
	return y + 64;
}

static void day_title(int y, int m, int d, char *out, size_t size) {
	int ty, tm, td;
	today(&ty, &tm, &td);
	int y1 = ty, m1 = tm, d1 = td;
	day_add(&y1, &m1, &d1, 1);
	if (y == ty && m == tm && d == td) snprintf(out, size, "today");
	else if (y == y1 && m == m1 && d == d1) snprintf(out, size, "tomorrow");
	else snprintf(out, size, "%s, %s %d", WEEKDAYS[weekday(y, m, d)], MONTHS[m - 1], d);
}

static double draw_agenda(cairo_t *cr) {
	zmc.pivot_after = NULL;
	double y = zmc_pivot_next(cr, "agenda", "month", ZMC_ACT_PIVOT, P_MONTH);
	int dy, dm, dd;
	today(&dy, &dm, &dd);
	bool any = false;
	for (int i = 0; i < AGENDA_DAYS; i++) {
		struct item items[24];
		int n = day_items(dy, dm, dd, items, 24);
		if (n) {
			char title[64];
			day_title(dy, dm, dd, title, sizeof(title));
			zmc_accent(cr);
			zmc_text(cr, title, FONT_SEMILIGHT, 18, MARGIN, y, 0);
			zmc_add_hit(0, y - 4, zmc.width, 30, ACT_DAY, dy * 10000 + dm * 100 + dd);
			y += 34;
			for (int k = 0; k < n; k++) y = event_row(cr, y, items[k].ev, items[k].start);
			y += 10;
			any = true;
		}
		day_add(&dy, &dm, &dd, 1);
	}
	if (!any) {
		grey(cr);
		y += zmc_text(cr, "Nothing in the next 30 days. Tap add to put something in your calendar.", FONT_REGULAR,
			16, MARGIN, y + 4, zmc.width - 2 * MARGIN) + 24;
	}
	y += 8;
	zmc_round_button(cr, zmc.width / 2, y, "add", "add", ACT_ADD, 0);
	return y + 100;
}

static void chevron(cairo_t *cr, double cx, double cy, int dir) {
	/* dir: -1 left, 1 right, 2 up, -2 down */
	zmc_fg(cr);
	cairo_set_line_width(cr, 2.5);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (dir == 1 || dir == -1) {
		double d = dir * 6;
		cairo_move_to(cr, cx - d, cy - 12);
		cairo_line_to(cr, cx + d, cy);
		cairo_line_to(cr, cx - d, cy + 12);
	} else {
		double d = dir > 0 ? -6 : 6;
		cairo_move_to(cr, cx - 12, cy - d);
		cairo_line_to(cr, cx, cy + d);
		cairo_line_to(cr, cx + 12, cy - d);
	}
	cairo_stroke(cr);
}

static double draw_month(cairo_t *cr) {
	zmc.pivot_after = NULL;
	double y = zmc_pivot_next(cr, "month", "agenda", ZMC_ACT_PIVOT, P_AGENDA);
	char title[48];
	snprintf(title, sizeof(title), "%s %d", MONTHS[month_m - 1], month_y);
	chevron(cr, MARGIN + 12, y + 16, -1);
	zmc_add_hit(0, y - 6, 70, 46, ACT_MONTH_PREV, 0);
	chevron(cr, zmc.width - MARGIN - 12, y + 16, 1);
	zmc_add_hit(zmc.width - 70, y - 6, 70, 46, ACT_MONTH_NEXT, 0);
	zmc_fg(cr);
	zmc_text_centred(cr, title, FONT_SEMILIGHT, 22, zmc.width / 2, y + 2);
	zmc_add_hit(80, y - 6, zmc.width - 160, 46, ACT_MONTH_NOW, 0);
	y += 52;
	double cw = (zmc.width - 2 * MARGIN) / 7.0, ch = cw;
	static const char *const LETTERS[7] = { "m", "t", "w", "t", "f", "s", "s" };
	for (int c = 0; c < 7; c++) {
		grey(cr);
		zmc_text_centred(cr, LETTERS[c], FONT_REGULAR, 15, MARGIN + c * cw + cw / 2, y);
	}
	y += 28;
	/* the grid starts on the Monday on or before the first */
	int first_wd = (weekday(month_y, month_m, 1) + 6) % 7;
	int gy = month_y, gm = month_m, gd = 1;
	day_add(&gy, &gm, &gd, -first_wd);
	int ty, tm, td;
	today(&ty, &tm, &td);
	int rows = (first_wd + days_in(month_y, month_m) + 6) / 7;
	for (int r = 0; r < rows; r++) {
		for (int c = 0; c < 7; c++) {
			double x = MARGIN + c * cw, yy = y + r * ch;
			bool in = gm == month_m;
			bool is_today = gy == ty && gm == tm && gd == td;
			if (is_today) {
				zmc_accent(cr);
				cairo_rectangle(cr, x + 2, yy + 2, cw - 4, ch - 4);
				cairo_fill(cr);
			} else {
				cairo_set_source_rgb(cr, in ? 0.15 : 0.07, in ? 0.15 : 0.07, in ? 0.15 : 0.07);
				cairo_rectangle(cr, x + 2, yy + 2, cw - 4, ch - 4);
				cairo_fill(cr);
			}
			char num[4];
			snprintf(num, sizeof(num), "%d", gd);
			if (is_today || in) cairo_set_source_rgb(cr, 1, 1, 1);
			else cairo_set_source_rgb(cr, 0.4, 0.4, 0.4);
			zmc_text(cr, num, FONT_SEMILIGHT, 16, x + 7, yy + 4, 0);
			if (day_has(gy, gm, gd)) {
				if (is_today) cairo_set_source_rgb(cr, 1, 1, 1);
				else zmc_accent(cr);
				cairo_rectangle(cr, x + 7, yy + ch - 12, cw - 14, 4);
				cairo_fill(cr);
			}
			zmc_add_hit(x, yy, cw, ch, ACT_DAY, gy * 10000 + gm * 100 + gd);
			day_add(&gy, &gm, &gd, 1);
		}
	}
	y += rows * ch + 20;
	zmc_round_button(cr, zmc.width / 2, y, "add", "add", ACT_ADD, 0);
	return y + 100;
}

static double draw_day(cairo_t *cr) {
	char title[32];
	snprintf(title, sizeof(title), "%d %s", day_d, MONTHS[day_m - 1]);
	double y = zmc_header(cr, title);
	char sub[64];
	day_title(day_y, day_m, day_d, sub, sizeof(sub));
	if (!strcmp(sub, "today") || !strcmp(sub, "tomorrow")) {
		snprintf(sub + strlen(sub), sizeof(sub) - strlen(sub), ", %s", WEEKDAYS[weekday(day_y, day_m, day_d)]);
	} else {
		snprintf(sub, sizeof(sub), "%s %d", WEEKDAYS[weekday(day_y, day_m, day_d)], day_y);
	}
	grey(cr);
	zmc_text(cr, sub, FONT_REGULAR, 16, MARGIN, y - 6, 0);
	y += 30;
	struct item items[48];
	int n = day_items(day_y, day_m, day_d, items, 48);
	if (!n) {
		grey(cr);
		y += zmc_text(cr, "Nothing on this day.", FONT_REGULAR, 16, MARGIN, y, 0) + 24;
	}
	for (int k = 0; k < n; k++) y = event_row(cr, y, items[k].ev, items[k].start);
	y += 12;
	zmc_round_button(cr, zmc.width / 2, y, "add", "add", ACT_ADD, 1);
	return y + 100;
}

/* a value to set with a chevron over it (+1) and one under it (-1); tapping
 * the value itself gives (pad_action, 0) when pad_action is not 0 */
static double spinner(cairo_t *cr, double cx, double y, const char *text, double size, int action, int pad_action) {
	chevron(cr, cx, y + 16, 2);
	zmc_add_hit(cx - 40, y, 80, 36, action, 1);
	zmc_fg(cr);
	zmc_text_centred(cr, text, FONT_LIGHT, size, cx, y + 40 + (48 - size) / 2);
	if (pad_action) zmc_add_hit(cx - 46, y + 36, 92, 64, pad_action, 0);
	chevron(cr, cx, y + 118, -2);
	zmc_add_hit(cx - 40, y + 100, 80, 36, action, -1);
	return 138;
}

static int index_of(const int *list, int n, int value, int fallback) {
	for (int i = 0; i < n; i++) if (list[i] == value) return i;
	return fallback;
}

static double draw_edit(cairo_t *cr) {
	double y = zmc_header(cr, edit.id ? "edit event" : "new event");
	y = zmc_textbox(cr, y, "subject", edit.title, focus == 1, ACT_BOX, 1) + 8;
	y = zmc_textbox(cr, y, "location", edit.place, focus == 2, ACT_BOX, 2) + 14;
	grey(cr);
	char wd[64];
	snprintf(wd, sizeof(wd), "date: %s", WEEKDAYS[weekday(edit.y, edit.mo, edit.d)]);
	zmc_text(cr, wd, FONT_REGULAR, 14, MARGIN, y, 0);
	y += 20;
	double cx = zmc.width / 2;
	char d[8], yy[8];
	snprintf(d, sizeof(d), "%d", edit.d);
	snprintf(yy, sizeof(yy), "%d", edit.y);
	spinner(cr, cx - 104, y, d, 40, ACT_E_DAY, 0);
	spinner(cr, cx, y, MON3[edit.mo - 1], 40, ACT_E_MONTH, 0);
	y += spinner(cr, cx + 104, y, yy, 40, ACT_E_YEAR, 0) + 8;
	y = zmc_switch(cr, y, "all day", edit.allday, ACT_ALLDAY) + 4;
	if (!edit.allday) {
		grey(cr);
		zmc_text(cr, "starts", FONT_REGULAR, 14, MARGIN, y, 0);
		y += 20;
		char h[8], m[8];
		snprintf(h, sizeof(h), "%d", edit.hh);
		snprintf(m, sizeof(m), "%02d", edit.mm);
		spinner(cr, cx - 60, y, h, 48, ACT_E_HOUR, ACT_PAD);
		zmc_fg(cr);
		zmc_text_centred(cr, ":", FONT_LIGHT, 48, cx, y + 36);
		y += spinner(cr, cx + 60, y, m, 48, ACT_E_MIN, ACT_PAD) + 8;
		y = zmc_picker(cr, y, "how long", LENGTH_NAMES, N_LENGTHS,
			index_of(LENGTHS, N_LENGTHS, edit.minutes, 4), open_picker == ACT_P_LENGTH, ACT_P_LENGTH) + 10;
	}
	y = zmc_picker(cr, y, "reminder", REMIND_NAMES, N_REMINDS, index_of(REMINDS, N_REMINDS, edit.remind, 3),
		open_picker == ACT_P_REMIND, ACT_P_REMIND) + 10;
	y = zmc_picker(cr, y, "repeats", REPEAT_NAMES, N_REPEATS, edit.repeat, open_picker == ACT_P_REPEAT,
		ACT_P_REPEAT) + 16;
	if (edit.id && edit.repeat) {
		grey(cr);
		y += zmc_text(cr, "A change is made to every time it happens.", FONT_REGULAR, 14, MARGIN, y, 0) + 10;
	}
	double bw = (zmc.width - 2 * MARGIN - 12) / 2;
	zmc_button(cr, MARGIN, y, bw, "save", ACT_SAVE, 0);
	if (edit.id) zmc_button(cr, MARGIN + bw + 12, y, bw, "delete", ACT_DELETE, 0);
	return y + 80;
}

/* ---- the number pad, for the start time: typed in from the right ---- */

static double draw_pad(cairo_t *cr) {
	double y = zmc_header(cr, "start time");
	double cx = zmc.width / 2;
	int len = (int)strlen(pad_digits), d[4], was[4] = { edit.hh / 10, edit.hh % 10, edit.mm / 10, edit.mm % 10 };
	for (int i = 0; i < 4; i++) d[i] = -1;
	for (int i = 0; i < len; i++) d[4 - len + i] = pad_digits[i] - '0';
	const double dw = 40, cw = 18, size = 60;
	double x = cx - (4 * dw + cw) / 2;
	for (int i = 0; i < 4; i++) {
		char c[2] = { (char)('0' + (d[i] >= 0 ? d[i] : was[i])), 0 };
		if (d[i] >= 0) zmc_fg(cr); else grey(cr);
		zmc_text_centred(cr, c, FONT_LIGHT, size, x + dw / 2, y);
		x += dw;
		if (i == 1) {
			grey(cr);
			zmc_text_centred(cr, ":", FONT_LIGHT, size, x + cw / 2, y - 4);
			x += cw;
		}
	}
	y += 96;
	if (pad_note[0]) {
		zmc_accent(cr);
		zmc_text_centred(cr, pad_note, FONT_REGULAR, 16, cx, y - 14);
	}
	y += 16;
	const double gap = 8, kw = (zmc.width - 2 * MARGIN - 2 * gap) / 3, kh = 64;
	static const char *const LABELS[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "erase", "0", "done" };
	for (int k = 0; k < 12; k++) {
		double kx = MARGIN + (k % 3) * (kw + gap), ky = y + (k / 3) * (kh + gap);
		int action = k == 9 ? ACT_PAD_ERASE : k == 11 ? ACT_PAD_DONE : ACT_PAD_KEY;
		if (k == 11) zmc_accent(cr); else cairo_set_source_rgb(cr, 0.16, 0.16, 0.16);
		cairo_rectangle(cr, kx, ky, kw, kh);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		bool word = k == 9 || k == 11;
		zmc_text_centred(cr, LABELS[k], word ? FONT_SEMIBOLD : FONT_SEMILIGHT, word ? 18 : 30, kx + kw / 2,
			ky + (word ? 20 : 10));
		zmc_add_hit(kx, ky, kw, kh, action, k == 10 ? 0 : k + 1);
	}
	return y + 4 * (kh + gap) + 20;
}

static double render(cairo_t *cr, int page) {
	switch (page) {
	case P_MONTH: return draw_month(cr);
	case P_DAY: return draw_day(cr);
	case P_EDIT: return draw_edit(cr);
	case P_PAD: return draw_pad(cr);
	default: return draw_agenda(cr);
	}
}

/* ---- what is tapped ---- */

static void keyboard_off(void) {
	if (focus) {
		focus = 0;
		zmc_keyboard(false);
	}
}

static void edit_new(int y, int m, int d) {
	memset(&edit, 0, sizeof(edit));
	edit.y = y;
	edit.mo = m;
	edit.d = d;
	/* the next whole hour today, 9:00 on another day */
	int ty, tm, td;
	today(&ty, &tm, &td);
	time_t now = time(NULL);
	struct tm t;
	localtime_r(&now, &t);
	edit.hh = (y == ty && m == tm && d == td && t.tm_hour < 23) ? t.tm_hour + 1 : 9;
	edit.minutes = 60;
	edit.remind = 15;
	open_picker = 0;
	focus = 0;
}

static void edit_close(void) {
	keyboard_off();
	open_picker = 0;
	zmc_go(edit_from, -1);
}

static int wrap(int v, int lo, int hi) {
	int n = hi - lo + 1;
	return lo + (((v - lo) % n) + n) % n;
}

static void activate(int action, int arg) {
	if (action != ACT_BOX && focus) keyboard_off();
	if (action != ACT_P_LENGTH && action != ACT_P_REMIND && action != ACT_P_REPEAT) open_picker = 0;
	switch (action) {
	case ACT_ADD:
		if (arg == 1) {
			edit_new(day_y, day_m, day_d);
		} else if (zmc.page == P_MONTH) {
			int ty, tm, td;
			today(&ty, &tm, &td);
			if (ty == month_y && tm == month_m) edit_new(ty, tm, td);
			else edit_new(month_y, month_m, 1);
		} else {
			int ty, tm, td;
			today(&ty, &tm, &td);
			edit_new(ty, tm, td);
		}
		edit_from = zmc.page;
		zmc_go(P_EDIT, 1);
		break;
	case ACT_OPEN:
		if (arg >= 0 && arg < n_events) {
			edit = events[arg];
			if (edit.allday) edit.minutes = 60;	/* (if it stops being all day) */
			focus = 0;
			edit_from = zmc.page;
			zmc_go(P_EDIT, 1);
		}
		break;
	case ACT_DAY:
		day_y = arg / 10000;
		day_m = arg / 100 % 100;
		day_d = arg % 100;
		day_from = zmc.page;
		zmc_go(P_DAY, 1);
		break;
	case ACT_MONTH_PREV:
	case ACT_MONTH_NEXT:
		month_m += action == ACT_MONTH_NEXT ? 1 : -1;
		if (month_m > 12) month_m = 1, month_y++;
		if (month_m < 1) month_m = 12, month_y--;
		zmc_turn(action == ACT_MONTH_NEXT ? 1 : -1);
		break;
	case ACT_MONTH_NOW: {
		int td;
		today(&month_y, &month_m, &td);
		break;
	}
	case ACT_BOX:
		focus = arg;
		zmc_keyboard(true);
		break;
	case ACT_E_DAY:
		edit.d = wrap(edit.d + arg, 1, days_in(edit.y, edit.mo));
		break;
	case ACT_E_MONTH:
		edit.mo = wrap(edit.mo + arg, 1, 12);
		if (edit.d > days_in(edit.y, edit.mo)) edit.d = days_in(edit.y, edit.mo);
		break;
	case ACT_E_YEAR:
		edit.y += arg;
		if (edit.y < 1971) edit.y = 1971;
		if (edit.y > 2099) edit.y = 2099;
		if (edit.d > days_in(edit.y, edit.mo)) edit.d = days_in(edit.y, edit.mo);
		break;
	case ACT_E_HOUR: edit.hh = wrap(edit.hh + arg, 0, 23); break;
	case ACT_E_MIN:	/* five minutes at a time (the number pad for any minute) */
		edit.mm = arg > 0 ? (edit.mm / 5 + 1) * 5 : ((edit.mm + 4) / 5 - 1) * 5;
		edit.mm = wrap(edit.mm, 0, 59);
		break;
	case ACT_ALLDAY: edit.allday = !edit.allday; break;
	case ACT_P_LENGTH:
	case ACT_P_REMIND:
	case ACT_P_REPEAT:
		if (arg < 0) {
			open_picker = open_picker == action ? 0 : action;
			break;
		}
		open_picker = 0;
		if (action == ACT_P_LENGTH && arg < N_LENGTHS) edit.minutes = LENGTHS[arg];
		if (action == ACT_P_REMIND && arg < N_REMINDS) edit.remind = REMINDS[arg];
		if (action == ACT_P_REPEAT && arg < N_REPEATS) edit.repeat = arg;
		break;
	case ACT_SAVE: {
		struct cal_event e = edit;
		if (e.allday) {
			e.hh = e.mm = 0;
			e.minutes = 24 * 60;
		}
		cal_clean(e.title);
		cal_clean(e.place);
		load();	/* (what is on disk now: nothing else writes it, but be sure) */
		int at = -1;
		for (int i = 0; i < n_events; i++) if (e.id && events[i].id == e.id) at = i;
		if (at < 0) {
			if (n_events >= CAL_MAX) break;
			unsigned id = 1;
			for (int i = 0; i < n_events; i++) if (events[i].id >= id) id = events[i].id + 1;
			e.id = id;
			at = n_events++;
		}
		events[at] = e;
		save();
		edit_close();
		break;
	}
	case ACT_DELETE:
		load();
		for (int i = 0; i < n_events; i++) {
			if (events[i].id == edit.id) {
				memmove(&events[i], &events[i + 1], (size_t)(n_events - i - 1) * sizeof(events[0]));
				n_events--;
				break;
			}
		}
		save();
		edit_close();
		break;
	case ACT_PAD:
		pad_digits[0] = 0;
		pad_note[0] = 0;
		zmc_go(P_PAD, 1);
		break;
	case ACT_PAD_KEY: {
		size_t len = strlen(pad_digits);
		pad_note[0] = 0;
		if (len < 4 && arg >= 0 && arg <= 9 && !(len == 0 && arg == 0)) {
			pad_digits[len] = (char)('0' + arg);
			pad_digits[len + 1] = 0;
		}
		break;
	}
	case ACT_PAD_ERASE: {
		size_t len = strlen(pad_digits);
		pad_note[0] = 0;
		if (len) pad_digits[len - 1] = 0;
		break;
	}
	case ACT_PAD_DONE: {
		int len = (int)strlen(pad_digits), v[4] = { 0, 0, 0, 0 };
		if (len) {
			for (int i = 0; i < len; i++) v[4 - len + i] = pad_digits[i] - '0';
			int h = v[0] * 10 + v[1], m = v[2] * 10 + v[3];
			if (h > 23 || m > 59) {
				snprintf(pad_note, sizeof(pad_note), "not a time: up to 23:59");
				break;
			}
			edit.hh = h;
			edit.mm = m;
		}
		zmc_go(P_EDIT, -1);
		break;
	}
	}
}

static void typed(const char *text) {
	if (!focus || zmc.page != P_EDIT) return;
	char *f = focus == 1 ? edit.title : edit.place;
	size_t size = focus == 1 ? sizeof(edit.title) : sizeof(edit.place), len = strlen(f);
	if (!strcmp(text, "\b")) {
		while (len > 0 && ((unsigned char)f[len - 1] & 0xc0) == 0x80) len--;
		if (len > 0) len--;
		f[len] = 0;
	} else if (!strcmp(text, "\n")) {
		if (focus == 1) focus = 2;	/* on to the place */
		else keyboard_off();
	} else if ((unsigned char)text[0] >= ' ' && text[0] != '\t' && len + strlen(text) < size - 1) {
		strcat(f, text);
	}
}

static bool back(void) {
	if (open_picker) {
		open_picker = 0;
		zmc_redraw();
		return true;
	}
	if (focus) {
		keyboard_off();
		zmc_redraw();
		return true;
	}
	if (zmc.page == P_PAD) {
		zmc_go(P_EDIT, -1);
		return true;
	}
	if (zmc.page == P_EDIT) {
		edit_close();
		return true;
	}
	if (zmc.page == P_DAY) {
		zmc_go(day_from, -1);
		return true;
	}
	return false;
}

static void arrived(int page) {
	if (page == P_AGENDA || page == P_MONTH || page == P_DAY) load();
}

/* the day turns over at midnight: today moves on the pages */
static void tick(void) {
	static int last_d;
	int y, m, d;
	today(&y, &m, &d);
	if (last_d && d != last_d) zmc_redraw();
	last_d = d;
}

/* the Windows 10 style's menu: the tabs */
static const struct zmc_tab nav_tabs[] = { { "agenda", P_AGENDA, ZMC_ACT_PIVOT }, { "month", P_MONTH, ZMC_ACT_PIVOT } };

static const struct zmc_app app = {
	.app_id = "ztcalendar", .title = "Calendar", .caps = "CALENDAR",
	.render = render, .activate = activate, .back = back, .text = typed, .arrived = arrived,
	.tabs = nav_tabs, .n_tabs = (int)(sizeof(nav_tabs) / sizeof(nav_tabs[0])),
};

int main(int argc, char **argv) {
	const char *home = getenv("HOME") ?: "", *run = getenv("XDG_RUNTIME_DIR") ?: "/run/user/1000";
	char dir[PATH_MAX];
	snprintf(dir, sizeof(dir), "%s/.local/share/ztmetro", home);
	mkdir(dir, 0755);
	snprintf(cal_path, sizeof(cal_path), "%s/calendar", dir);
	snprintf(ctl_path, sizeof(ctl_path), "%s/ztalarmd.ctl", run);
	int td;
	today(&month_y, &month_m, &td);
	today(&day_y, &day_m, &day_d);
	load();
	if (argc == 4 && !strcmp(argv[1], "--render")) {
		int page = !strcmp(argv[2], "month") ? P_MONTH : !strcmp(argv[2], "day") ? P_DAY :
			!strcmp(argv[2], "edit") ? P_EDIT : P_AGENDA;
		if (page == P_EDIT) {
			int ty, tm, tdd;
			today(&ty, &tm, &tdd);
			edit_new(ty, tm, tdd);
			snprintf(edit.title, sizeof(edit.title), "Dentist");
		}
		return zmc_render_png(&app, page, 712, argv[3]);
	}
	zmc_every(30000, tick);
	return zmc_run(&app, P_AGENDA);
}
