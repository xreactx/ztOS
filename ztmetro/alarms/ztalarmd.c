// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztalarmd: the alarms and the timer ring on time, whether Alarms is open or
 * not. The shell starts it (once: it outlives a restart of the shell).
 *
 * It is the only writer of its two files, in ~/.local/share/ztmetro:
 *   alarms        one alarm a line: ID ON HH MM DAYS LABEL, tab-separated;
 *                 DAYS is a bitmask, bit 0 Monday .. bit 6 Sunday, 0 for once
 *   alarms.state  snooze ID EPOCH    an alarm snoozed until then
 *                 timer END          the timer, running, ends then
 *                 paused LEFT        the timer, paused, with LEFT seconds
 * How long a snooze is comes from ~/.config/ztmetro/alarms ("snooze = 10",
 * minutes; Alarms' settings write it), read at each snooze.
 * Alarms (ztalarms) asks for changes on $XDG_RUNTIME_DIR/ztalarmd.ctl, a line
 * at a time:
 *   set ID ON HH MM DAYS LABEL   (ID 0: a new one)   delete ID
 *   snooze   dismiss             (whatever is ringing)
 *   timer start SECONDS | timer pause | timer resume | timer reset
 *
 * When one is due it writes $XDG_RUNTIME_DIR/ztalarms-ringing ("alarm ID HH MM
 * LABEL" or "timer") and tells the shell "screen on" and "alarm_screen": the
 * shell shows Alarms over whatever is in front, over the lock too, and starts
 * it (ztalarms --ring) if it is not running. Alarms plays the sound and the
 * vibration while that file is there. Ten minutes unanswered, it stops by
 * itself.
 *
 * It also shows the calendar's reminders (calendar/zrncal.h): a notification
 * from "Calendar" when one is due, which opens Calendar when tapped; and
 * Calendar's Start tile ($XDG_RUNTIME_DIR/ztos-live/ztcalendar, see
 * TILE-SIGNALS.md): what is on now or next in the coming week. Alarms'
 * own tile (ztos-live/ztalarms) shows the next alarm, and the timer's end
 * while it runs. Calendar says "calendar" on the pipe after
 * a change, and the events are read again. A reminder missed by more than an
 * hour (the phone was off) is not shown late. The time is the wall clock's (CLOCK_REALTIME): a change of the
 * clock or of the time zone is noticed (TFD_TIMER_CANCEL_ON_SET) and the next
 * one worked out again.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include "../calendar/zrncal.h"

#define MAX_ALARMS 64
#define RING_S (10 * 60)

struct alarm {
	unsigned id;
	bool on;
	int hh, mm;
	unsigned days;
	char label[64];
	time_t snooze;		/* 0, or snoozed until then */
	time_t fired;		/* the last time it rang for (in memory only) */
};

static struct alarm alarms[MAX_ALARMS];
static int n_alarms;
static time_t timer_end;	/* 0: not running */
static long timer_left = -1;	/* paused: seconds left; -1 not paused */

/* what is ringing: 0 nothing, an alarm's id, or RING_TIMER */
#define RING_TIMER UINT_MAX
static unsigned ringing;
static time_t ring_since;

static char dir[PATH_MAX], alarms_path[PATH_MAX], state_path[PATH_MAX];
static char ctl_path[PATH_MAX], ring_path[PATH_MAX], shell_path[PATH_MAX];
static char cal_path[PATH_MAX];
static struct cal_event events[CAL_MAX];
static int n_events;
static time_t cal_since;	/* reminders up to this time have been shown */

static char config_path[PATH_MAX];

/* the snooze, in seconds: 10 minutes unless the settings say otherwise */
static int snooze_s(void) {
	int minutes = 10, v;
	char line[128];
	FILE *f = fopen(config_path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "snooze = %d", &v) == 1 && v >= 1 && v <= 60) minutes = v;
	}
	if (f) fclose(f);
	return minutes * 60;
}

static void say(const char *what) {
	fprintf(stderr, "ztalarmd: %s\n", what);
}

static void clean_label(char *s) {
	for (char *c = s; *c; c++) {
		if ((unsigned char)*c < ' ') *c = ' ';
	}
}

/* ---- the files ---- */

static void load(void) {
	n_alarms = 0;
	timer_end = 0;
	timer_left = -1;
	char line[256];
	FILE *f = fopen(alarms_path, "r");
	while (f && n_alarms < MAX_ALARMS && fgets(line, sizeof(line), f)) {
		struct alarm *a = &alarms[n_alarms];
		int on;
		char label[64] = "";
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "%u\t%d\t%d\t%d\t%u\t%63[^\n]", &a->id, &on, &a->hh, &a->mm, &a->days, label) < 5) continue;
		if (a->id == 0 || a->hh < 0 || a->hh > 23 || a->mm < 0 || a->mm > 59) continue;
		a->on = on != 0;
		a->days &= 0x7f;
		snprintf(a->label, sizeof(a->label), "%s", label);
		a->snooze = 0;
		n_alarms++;
	}
	if (f) fclose(f);
	f = fopen(state_path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		unsigned id;
		long long t;
		if (sscanf(line, "snooze\t%u\t%lld", &id, &t) == 2) {
			for (int i = 0; i < n_alarms; i++) {
				if (alarms[i].id == id) alarms[i].snooze = (time_t)t;
			}
		} else if (sscanf(line, "timer\t%lld", &t) == 1) {
			timer_end = (time_t)t;
		} else if (sscanf(line, "paused\t%lld", &t) == 1) {
			timer_left = (long)t;
		}
	}
	if (f) fclose(f);
}

static bool write_file(const char *path, const char *text) {
	char tmp[PATH_MAX + 8];
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return false;
	fputs(text, f);
	if (fflush(f) != 0 || fsync(fileno(f)) != 0) {
		fclose(f);
		unlink(tmp);
		return false;
	}
	fclose(f);
	return rename(tmp, path) == 0;
}

static void save(void) {
	char *text = NULL;
	size_t size = 0;
	FILE *m = open_memstream(&text, &size);
	if (!m) return;
	for (int i = 0; i < n_alarms; i++) {
		struct alarm *a = &alarms[i];
		fprintf(m, "%u\t%d\t%d\t%d\t%u\t%s\n", a->id, a->on, a->hh, a->mm, a->days, a->label);
	}
	fclose(m);
	if (!write_file(alarms_path, text)) say("the alarms were not saved");
	free(text);
	m = open_memstream(&text, &size);
	if (!m) return;
	for (int i = 0; i < n_alarms; i++) {
		if (alarms[i].snooze) fprintf(m, "snooze\t%u\t%lld\n", alarms[i].id, (long long)alarms[i].snooze);
	}
	if (timer_end) fprintf(m, "timer\t%lld\n", (long long)timer_end);
	if (timer_left >= 0) fprintf(m, "paused\t%ld\n", timer_left);
	fclose(m);
	if (!write_file(state_path, text)) say("the state was not saved");
	free(text);
}

/* ---- when ---- */

/* the next time this alarm rings after `now`, or 0 if it is off */
static time_t next_of(const struct alarm *a, time_t now) {
	if (!a->on) return 0;
	if (a->snooze) return a->snooze;
	struct tm day;
	localtime_r(&now, &day);
	for (int d = 0; d < 8; d++) {
		struct tm t = day;
		t.tm_mday += d;
		t.tm_hour = a->hh;
		t.tm_min = a->mm;
		t.tm_sec = 0;
		t.tm_isdst = -1;
		time_t at = mktime(&t);
		if (at <= now) continue;
		struct tm check;
		localtime_r(&at, &check);
		unsigned bit = 1u << ((check.tm_wday + 6) % 7);	/* Monday is bit 0 */
		if (!a->days || (a->days & bit)) return at;
	}
	return 0;
}

/* ---- ringing ---- */

static void tell_shell(const char *line) {
	int fd = open(shell_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	struct stat st;
	if (fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode)) {
		char buf[512];
		int n = snprintf(buf, sizeof(buf), "%s\n", line);
		if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1, buf[n - 1] = '\n';
		if (write(fd, buf, (size_t)n) != n) {
		}
	}
	close(fd);
}

static void ring(unsigned what, time_t now) {
	char text[160];
	if (what == RING_TIMER) {
		snprintf(text, sizeof(text), "timer\n");
	} else {
		const struct alarm *a = NULL;
		for (int i = 0; i < n_alarms; i++) if (alarms[i].id == what) a = &alarms[i];
		if (!a) return;
		snprintf(text, sizeof(text), "alarm\t%u\t%d\t%d\t%s\n", a->id, a->hh, a->mm, a->label);
	}
	if (!write_file(ring_path, text)) {
		say("could not write the ringing file");
	}
	ringing = what;
	ring_since = now;
	fprintf(stderr, "ztalarmd: ringing (%s)\n", what == RING_TIMER ? "the timer" : "an alarm");
	tell_shell("screen on");
	tell_shell("alarm_screen");
}

/* the ring is over: snoozed (an alarm only), or dismissed */
static void ring_end(bool snooze, time_t now) {
	if (!ringing) return;
	if (ringing == RING_TIMER) {
		timer_end = 0;
		timer_left = -1;
	} else {
		for (int i = 0; i < n_alarms; i++) {
			struct alarm *a = &alarms[i];
			if (a->id != ringing) continue;
			if (snooze) {
				a->snooze = now + snooze_s();
			} else {
				a->snooze = 0;
				if (!a->days) a->on = false;	/* a one-time alarm has had its day */
			}
		}
	}
	ringing = 0;
	unlink(ring_path);
	save();
	tell_shell("alarm_screen end");
}

/* ---- commands ---- */

static unsigned new_id(void) {
	unsigned id = 1;
	for (int i = 0; i < n_alarms; i++) if (alarms[i].id >= id) id = alarms[i].id + 1;
	return id;
}

static void command(char *line, time_t now) {
	unsigned id, days;
	int on, hh, mm;
	long seconds;
	char label[64] = "";
	if (sscanf(line, "set %u %d %d %d %u %63[^\n]", &id, &on, &hh, &mm, &days, label) >= 5) {
		if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return;
		clean_label(label);
		struct alarm *a = NULL;
		for (int i = 0; i < n_alarms; i++) if (id && alarms[i].id == id) a = &alarms[i];
		if (!a) {
			if (n_alarms >= MAX_ALARMS) return;
			a = &alarms[n_alarms++];
			memset(a, 0, sizeof(*a));
			a->id = new_id();
		}
		a->on = on != 0;
		a->hh = hh;
		a->mm = mm;
		a->days = days & 0x7f;
		a->snooze = 0;	/* a change starts it afresh */
		snprintf(a->label, sizeof(a->label), "%s", label);
		save();
	} else if (sscanf(line, "delete %u", &id) == 1) {
		for (int i = 0; i < n_alarms; i++) {
			if (alarms[i].id == id) {
				memmove(&alarms[i], &alarms[i + 1], (size_t)(n_alarms - i - 1) * sizeof(alarms[0]));
				n_alarms--;
				break;
			}
		}
		if (ringing == id) {
			ringing = 0;
			unlink(ring_path);
			tell_shell("alarm_screen end");
		}
		save();
	} else if (!strcmp(line, "calendar")) {
		n_events = cal_load(cal_path, events, CAL_MAX);
	} else if (!strcmp(line, "snooze")) {
		ring_end(ringing != RING_TIMER, now);
	} else if (!strcmp(line, "dismiss")) {
		ring_end(false, now);
	} else if (sscanf(line, "timer start %ld", &seconds) == 1) {
		if (seconds <= 0 || seconds > 100L * 3600) return;
		timer_end = now + seconds;
		timer_left = -1;
		save();
	} else if (!strcmp(line, "timer pause")) {
		if (timer_end) {
			timer_left = timer_end > now ? (long)(timer_end - now) : 0;
			timer_end = 0;
			save();
		}
	} else if (!strcmp(line, "timer resume")) {
		if (timer_left > 0) {
			timer_end = now + timer_left;
			timer_left = -1;
			save();
		}
	} else if (!strcmp(line, "timer reset")) {
		timer_end = 0;
		timer_left = -1;
		if (ringing == RING_TIMER) ring_end(false, now);
		save();
	}
}

/* ---- the calendar's reminders ---- */

static void one_line(char *out, size_t size, const char *in) {
	snprintf(out, size, "%s", in);
	for (char *c = out; *c; c++) {
		if (*c == '|' || (unsigned char)*c < ' ') *c = (*c == '|') ? '/' : ' ';
	}
}

static void remind(const struct cal_event *e, time_t start) {
	char title[100], place[100], when[64], line[400];
	one_line(title, sizeof(title), e->title[0] ? e->title : "(no subject)");
	one_line(place, sizeof(place), e->place);
	if (e->allday) {
		snprintf(when, sizeof(when), "all day");
	} else {
		time_t end = start + e->minutes * 60L;
		struct tm a, b;
		localtime_r(&start, &a);
		localtime_r(&end, &b);
		if (e->minutes > 0) snprintf(when, sizeof(when), "%d:%02d - %d:%02d", a.tm_hour, a.tm_min, b.tm_hour, b.tm_min);
		else snprintf(when, sizeof(when), "%d:%02d", a.tm_hour, a.tm_min);
	}
	snprintf(line, sizeof(line), "notifyo ztcalendar|Calendar|%s|%s%s%s", title, when, place[0] ? ", " : "", place);
	tell_shell(line);
	say("a calendar reminder");
}

/* show what has come due since the last look; the next one's time, or 0 */
static time_t reminders(time_t now) {
	time_t next = 0;
	for (int i = 0; i < n_events; i++) {
		const struct cal_event *e = &events[i];
		if (e->remind < 0) continue;
		long before = e->remind * 60L;
		time_t from = cal_since, start;
		for (int guard = 0; guard < 8 && cal_next(e, from, -before, &start); guard++) {
			time_t at = start - before;
			if (at > now) {
				if (!next || at < next) next = at;
				break;
			}
			if (now - at < 3600) remind(e, start);
			from = at;
		}
	}
	cal_since = now;
	return next;
}

/* Calendar's tile: what is on now, or next, in the coming week; written when
 * it changes. Returns when to look again (the event's end, or midnight, when
 * "today" becomes another word). */
static char live_dir[PATH_MAX], live_path[PATH_MAX], alarm_live_path[PATH_MAX];

/* today, tomorrow, or the weekday of `at` */
static void day_word(time_t at, time_t now, char *out, size_t size) {
	static const char *const DAYS[7] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday",
		"saturday" };
	struct tm a, n;
	localtime_r(&at, &a);
	localtime_r(&now, &n);
	a.tm_hour = n.tm_hour = 12;
	a.tm_min = a.tm_sec = n.tm_min = n.tm_sec = 0;
	a.tm_isdst = n.tm_isdst = -1;
	int wday = a.tm_wday;
	long days = lround(difftime(mktime(&a), mktime(&n)) / 86400.0);
	if (days <= 0) snprintf(out, size, "today");
	else if (days == 1) snprintf(out, size, "tomorrow");
	else snprintf(out, size, "%s", DAYS[wday]);
}

/* write a tile's file when what it says has changed (an empty text: none) */
static void tile_write(const char *path, const char *text, char *shown, size_t size, bool *written) {
	if (*written && !strcmp(text, shown)) return;
	if (!text[0]) {
		unlink(path);
	} else {
		mkdir(live_dir, 0700);
		if (!write_file(path, text)) say("could not write a tile");
	}
	snprintf(shown, size, "%s", text);
	*written = true;
}

/* Alarms' tile: the next alarm (or a snoozed one), and the timer running */
static void alarm_tile(time_t now) {
	time_t next = 0;
	const struct alarm *which = NULL;
	for (int i = 0; i < n_alarms; i++) {
		time_t at = next_of(&alarms[i], now);
		if (at && (!next || at < next)) {
			next = at;
			which = &alarms[i];
		}
	}
	char text[400] = "", line[160];
	if (which) {
		char day[24], label[80];
		struct tm t;
		localtime_r(&next, &t);
		day_word(next, now, day, sizeof(day));
		snprintf(label, sizeof(label), "%s", which->label);
		for (char *c = label; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
		snprintf(text, sizeof(text), "title=%s\nline=%d:%02d %s\n", which->snooze ? "snoozed" : "next alarm",
			t.tm_hour, t.tm_min, day);
		if (label[0]) {
			snprintf(line, sizeof(line), "line=%s\n", label);
			strncat(text, line, sizeof(text) - strlen(text) - 1);
		}
	}
	if (timer_end && timer_end > now) {
		struct tm t;
		time_t end = timer_end;
		localtime_r(&end, &t);
		if (!text[0]) snprintf(text, sizeof(text), "title=timer\n");
		snprintf(line, sizeof(line), "line=timer ends %d:%02d\n", t.tm_hour, t.tm_min);
		strncat(text, line, sizeof(text) - strlen(text) - 1);
	}
	static char shown[400];
	static bool written;
	tile_write(alarm_live_path, text, shown, sizeof(shown), &written);
}

static time_t tile(time_t now) {
	static const char *const DAYS[7] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday",
		"saturday" };
	int best = -1;
	time_t best_start = 0;
	bool best_allday = false;
	for (int i = 0; i < n_events; i++) {
		const struct cal_event *e = &events[i];
		time_t s;
		long len = e->minutes > 0 ? e->minutes * 60L : 60;
		if (!cal_next(e, now, len, &s) || s > now + 7 * 86400L) continue;
		/* the earliest start; on the same day a timed event before an
		 * all-day one, which is there all day anyway */
		if (best < 0 || s < best_start || (s == best_start && best_allday && !e->allday)) {
			if (best >= 0 && e->allday && !best_allday) {
				struct tm a, b;
				localtime_r(&s, &a);
				localtime_r(&best_start, &b);
				if (a.tm_yday == b.tm_yday && a.tm_year == b.tm_year) continue;
			}
			best = i;
			best_start = s;
			best_allday = e->allday;
		}
	}
	struct tm t;
	localtime_r(&now, &t);
	t.tm_mday++;
	t.tm_hour = t.tm_min = t.tm_sec = 0;
	t.tm_isdst = -1;
	time_t midnight = mktime(&t);
	char text[600] = "";
	time_t again = midnight;
	if (best >= 0) {
		const struct cal_event *e = &events[best];
		char title[100], place[100], when[40], day[24];
		one_line(title, sizeof(title), e->title[0] ? e->title : "(no subject)");
		one_line(place, sizeof(place), e->place);
		struct tm a;
		localtime_r(&best_start, &a);
		time_t start_day = best_start < now ? now : best_start;
		struct tm sd;
		localtime_r(&start_day, &sd);
		/* how many days from today: the two dates' noons apart */
		struct tm n0;
		localtime_r(&now, &n0);
		n0.tm_hour = sd.tm_hour = 12;
		n0.tm_min = n0.tm_sec = sd.tm_min = sd.tm_sec = 0;
		n0.tm_isdst = sd.tm_isdst = -1;
		long days = lround(difftime(mktime(&sd), mktime(&n0)) / 86400.0);
		if (days <= 0) snprintf(day, sizeof(day), "today");
		else if (days == 1) snprintf(day, sizeof(day), "tomorrow");
		else snprintf(day, sizeof(day), "%s", DAYS[sd.tm_wday]);
		if (e->allday) snprintf(when, sizeof(when), "all day");
		else snprintf(when, sizeof(when), "%d:%02d", a.tm_hour, a.tm_min);
		snprintf(text, sizeof(text), "title=%s\nline=%s %s\n%s%s%s", day, when, title,
			place[0] ? "line=" : "", place, place[0] ? "\n" : "");
		time_t end = best_start + (e->minutes > 0 ? e->minutes * 60L : 60);
		if (end < again) again = end;
	}
	static char shown[600];
	static bool written;
	if (written && !strcmp(text, shown)) return again;
	if (!text[0]) {
		unlink(live_path);
	} else {
		mkdir(live_dir, 0700);
		if (!write_file(live_path, text)) say("could not write the calendar's tile");
	}
	snprintf(shown, sizeof(shown), "%s", text);
	written = true;
	return again;
}

/* ---- the loop ---- */

static void arm(int tfd, time_t at) {
	struct itimerspec it = { 0 };
	it.it_value.tv_sec = at;
	if (!at) it.it_value.tv_sec = time(NULL) + 3600;	/* nothing due: look again in an hour */
	if (timerfd_settime(tfd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL) != 0) {
		say("timerfd_settime failed");
	}
}

/* ring what is due, and arm for the next */
static void step(int tfd) {
	time_t now = time(NULL);
	if (ringing && now - ring_since >= RING_S) {
		say("ten minutes unanswered: stopped");
		ring_end(false, now);
	}
	if (!ringing) {
		if (timer_end && timer_end <= now) {
			ring(RING_TIMER, now);
		} else {
			for (int i = 0; i < n_alarms; i++) {
				/* due within the last minute, and not rung for already (a
				 * dismissal in the same minute would ring it again) */
				time_t at = next_of(&alarms[i], now - 60);
				if (at && at <= now && at != alarms[i].fired) {
					alarms[i].fired = at;
					ring(alarms[i].id, now);
					break;
				}
			}
		}
	}
	time_t next = 0;
	if (ringing) next = ring_since + RING_S;
	if (timer_end && !ringing && (!next || timer_end < next)) next = timer_end;
	for (int i = 0; i < n_alarms && !ringing; i++) {
		time_t at = next_of(&alarms[i], now);
		if (at && (!next || at < next)) next = at;
	}
	time_t r = reminders(now);
	if (r && (!next || r < next)) next = r;
	r = tile(now);
	if (r > now && (!next || r < next)) next = r;
	alarm_tile(now);
	arm(tfd, next);
}

int main(void) {
	const char *home = getenv("HOME"), *run = getenv("XDG_RUNTIME_DIR");
	if (!home || !run) {
		say("needs HOME and XDG_RUNTIME_DIR");
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	snprintf(dir, sizeof(dir), "%s/.local/share/ztmetro", home);
	char parent[PATH_MAX];
	snprintf(parent, sizeof(parent), "%s/.local", home);
	mkdir(parent, 0755);
	snprintf(parent, sizeof(parent), "%s/.local/share", home);
	mkdir(parent, 0755);
	mkdir(dir, 0755);
	snprintf(alarms_path, sizeof(alarms_path), "%s/alarms", dir);
	snprintf(config_path, sizeof(config_path), "%s/.config/ztmetro/alarms", home);
	snprintf(state_path, sizeof(state_path), "%s/alarms.state", dir);
	snprintf(ctl_path, sizeof(ctl_path), "%s/ztalarmd.ctl", run);
	snprintf(ring_path, sizeof(ring_path), "%s/ztalarms-ringing", run);
	snprintf(shell_path, sizeof(shell_path), "%s/ztmetro.ctl", run);
	snprintf(cal_path, sizeof(cal_path), "%s/calendar", dir);
	snprintf(live_dir, sizeof(live_dir), "%s/ztos-live", run);
	snprintf(live_path, sizeof(live_path), "%s/ztcalendar", live_dir);
	snprintf(alarm_live_path, sizeof(alarm_live_path), "%s/ztalarms", live_dir);
	unlink(ring_path);	/* (a ring left by one that died is no longer due) */
	load();
	n_events = cal_load(cal_path, events, CAL_MAX);
	cal_since = time(NULL) - 60;	/* (one due while this started is still shown) */

	unlink(ctl_path);
	if (mkfifo(ctl_path, 0600) != 0) {
		say("cannot make the control pipe");
		return 1;
	}
	int ctl = open(ctl_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	int tfd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
	if (ctl < 0 || tfd < 0) {
		say("cannot open the pipe or the timer");
		return 1;
	}
	say("ready");
	step(tfd);
	char buf[1024];
	size_t have = 0;
	for (;;) {
		struct pollfd p[2] = { { ctl, POLLIN, 0 }, { tfd, POLLIN, 0 } };
		if (poll(p, 2, -1) < 0) {
			if (errno == EINTR) continue;
			return 1;
		}
		if (p[1].revents) {
			uint64_t n;
			if (read(tfd, &n, sizeof(n)) < 0 && errno == ECANCELED) {
				say("the clock was changed");
			}
		}
		if (p[0].revents) {
			ssize_t got = read(ctl, buf + have, sizeof(buf) - 1 - have);
			if (got > 0) {
				have += (size_t)got;
				buf[have] = 0;
				char *line = buf, *nl;
				while ((nl = strchr(line, '\n'))) {
					*nl = 0;
					command(line, time(NULL));
					line = nl + 1;
				}
				have = strlen(line);
				memmove(buf, line, have + 1);
				if (have >= sizeof(buf) - 1) have = 0;
			}
		}
		step(tfd);
	}
}
