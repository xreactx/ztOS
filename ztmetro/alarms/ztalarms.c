// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Alarms: alarms that repeat on the days chosen, a countdown timer and a
 * stopwatch, as three tabs of a pivot; and the page an alarm rings on, with
 * snooze and dismiss.
 *
 * What rings, and when, is ztalarmd's (alarms/ztalarmd.c): it keeps the
 * alarms and the timer and rings them with this app closed. This app reads
 * its files (~/.local/share/ztmetro/alarms and alarms.state) and asks it for
 * every change on its pipe. While $XDG_RUNTIME_DIR/ztalarms-ringing is there
 * this app shows the ringing page and plays the tone and the vibration; the
 * shell brings it to the front over the lock ("alarm_screen"), and starts it
 * with --ring when it is not running.
 *
 * The stopwatch is this app's alone, kept in ~/.local/share/ztmetro/stopwatch
 * so that it runs on while the app is closed.
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "zrnvibe.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MARGIN ZMC_MARGIN
#define MAX_ALARMS 64
#define MAX_LAPS 99
#define ALARM_TONE "Ring01-WP8.wav"
#define SOUNDS "/usr/local/share/sounds/ztos/phone/"

enum { P_ALARMS, P_TIMER, P_STOPWATCH, P_EDIT, P_RING };

enum {
	ACT_ADD = 1, ACT_OPEN, ACT_TOGGLE, ACT_MENU, ACT_MENU_CLOSE,
	ACT_HOUR, ACT_MIN, ACT_DAY, ACT_LABEL, ACT_SAVE, ACT_DELETE,
	ACT_T_H, ACT_T_M, ACT_T_S, ACT_T_START, ACT_T_PAUSE, ACT_T_RESET,
	ACT_SW_GO, ACT_SW_LAP, ACT_SW_RESET,
	ACT_SNOOZE, ACT_DISMISS,
};

struct alarm {
	unsigned id;
	bool on;
	int hh, mm;
	unsigned days;		/* bit 0 Monday .. bit 6 Sunday; 0: once */
	char label[64];
	long long snooze;
};

static struct alarm alarms[MAX_ALARMS];
static int n_alarms;
static long long timer_end;	/* epoch; 0 not running */
static long timer_left = -1;	/* paused */

/* the alarm being edited (id 0: a new one) */
static struct alarm edit;
static bool label_focus;
static int menu_for = -1;
static double menu_at = -1;

/* the timer's length as it is being set */
static int set_h, set_m = 5, set_s;

/* the stopwatch: running since start_ms (with acc_ms before it) */
static long long sw_start_ms, sw_acc_ms;
static bool sw_running;
static long long laps[MAX_LAPS];	/* the total at each lap */
static int n_laps;

/* what rings */
static bool ringing, ring_timer, started_to_ring;
static char ring_label[64];
static int ring_hh, ring_mm;

static char ring_path[PATH_MAX], ctl_path[PATH_MAX];
static char alarms_path[PATH_MAX], state_path[PATH_MAX], sw_path[PATH_MAX];

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- ztalarmd's files, and its pipe ---- */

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
		a->on = on != 0;
		a->snooze = 0;
		snprintf(a->label, sizeof(a->label), "%s", label);
		n_alarms++;
	}
	if (f) fclose(f);
	f = fopen(state_path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		unsigned id;
		long long t;
		if (sscanf(line, "snooze\t%u\t%lld", &id, &t) == 2) {
			for (int i = 0; i < n_alarms; i++) if (alarms[i].id == id) alarms[i].snooze = t;
		} else if (sscanf(line, "timer\t%lld", &t) == 1) {
			timer_end = t;
		} else if (sscanf(line, "paused\t%lld", &t) == 1) {
			timer_left = (long)t;
		}
	}
	if (f) fclose(f);
}

static void tell(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tell(const char *fmt, ...) {
	char line[200];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
	va_end(ap);
	if (n < 0 || n >= (int)sizeof(line) - 1) return;
	line[n++] = '\n';
	int fd = open(ctl_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "ztalarms: ztalarmd is not running\n");
		return;
	}
	if (write(fd, line, (size_t)n) != n) fprintf(stderr, "ztalarms: could not tell ztalarmd\n");
	close(fd);
}

/* ---- the stopwatch's file ---- */

static void sw_save(void) {
	char tmp[PATH_MAX + 8];
	snprintf(tmp, sizeof(tmp), "%s.new", sw_path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fprintf(f, "%d %lld %lld\n", sw_running, sw_start_ms, sw_acc_ms);
	for (int i = 0; i < n_laps; i++) fprintf(f, "%lld\n", laps[i]);
	fclose(f);
	rename(tmp, sw_path);
}

static void sw_load(void) {
	FILE *f = fopen(sw_path, "r");
	if (!f) return;
	int running = 0;
	if (fscanf(f, "%d %lld %lld", &running, &sw_start_ms, &sw_acc_ms) == 3) {
		sw_running = running != 0;
		while (n_laps < MAX_LAPS && fscanf(f, "%lld", &laps[n_laps]) == 1) n_laps++;
	}
	fclose(f);
}

static long long sw_total(void) {
	return sw_acc_ms + (sw_running ? now_ms() - sw_start_ms : 0);
}

/* ---- the tone and the vibration ---- */

static pid_t tone_pid, vibe_pid;

static void tone_stop(void) {
	vibe_stop(&vibe_pid);
	if (tone_pid > 0) {
		kill(-tone_pid, SIGTERM);
		waitpid(tone_pid, NULL, 0);
	}
	tone_pid = 0;
}

static int alarm_volume(void) {
	char path[512], line[160];
	int volume = 70;
	snprintf(path, sizeof(path), "%s/.config/ztmetro/config", getenv("HOME") ?: "");
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		int value;
		if (sscanf(line, "ring_volume = %d", &value) == 1) volume = value;
	}
	if (f) fclose(f);
	/* an alarm wakes: never silent, as on Windows Phone, whatever the ringer is at */
	return volume < 50 ? 50 : volume > 100 ? 100 : volume;
}

static void tone_start(void) {
	if (tone_pid > 0) return;
	char path[512], volume[24];
	snprintf(path, sizeof(path), "%s%s", SOUNDS, ALARM_TONE);
	snprintf(volume, sizeof(volume), "%.2f", alarm_volume() / 100.0);
	if (access(path, R_OK) == 0) {
		pid_t pid = fork();
		if (pid == 0) {
			prctl(PR_SET_PDEATHSIG, SIGTERM);
			setpgid(0, 0);
			for (int i = 0; i < 400; i++) {	/* (ztalarmd stops it at ten minutes anyway) */
				pid_t child = fork();
				if (child == 0) {
					prctl(PR_SET_PDEATHSIG, SIGTERM);
					execlp("pw-play", "pw-play", "--volume", volume, path, (char *)NULL);
					_exit(127);
				}
				int status = 0;
				if (child < 0 || waitpid(child, &status, 0) < 0 || status != 0) break;
			}
			_exit(0);
		}
		if (pid > 0) {
			setpgid(pid, pid);
			tone_pid = pid;
		}
	}
	vibe_pid = vibe_start(VIBE_DEFAULT, ALARM_TONE, false);
}

/* ---- ringing ---- */

/* read the ringing file: is something ringing, and what */
static void ring_read(void) {
	char line[160] = "";
	FILE *f = fopen(ring_path, "r");
	ringing = f != NULL;
	if (f) {
		if (!fgets(line, sizeof(line), f)) line[0] = 0;
		fclose(f);
		line[strcspn(line, "\n")] = 0;
		unsigned id;
		ring_label[0] = 0;
		ring_timer = !strncmp(line, "timer", 5);
		if (!ring_timer) {
			if (sscanf(line, "alarm\t%u\t%d\t%d\t%63[^\n]", &id, &ring_hh, &ring_mm, ring_label) < 3) {
				time_t t = time(NULL);
				struct tm tm;
				localtime_r(&t, &tm);
				ring_hh = tm.tm_hour;
				ring_mm = tm.tm_min;
			}
		}
	}
}

static void ring_check(void) {
	bool was = ringing;
	ring_read();
	if (ringing && !was) {
		menu_for = -1;
		label_focus = false;
		zmc_keyboard(false);
		tone_start();
		if (zmc.page != P_RING) zmc_go(P_RING, 1);
	} else if (!ringing && was) {
		tone_stop();
		if (started_to_ring) {
			zmc_quit();	/* (the shell brings back what it covered) */
			return;
		}
		if (zmc.page == P_RING) zmc_go(ring_timer ? P_TIMER : P_ALARMS, -1);
	}
}

static void changed(int fd, void *data) {
	(void)data;
	char buf[4096] __attribute__((aligned(8)));
	while (read(fd, buf, sizeof(buf)) > 0) {
	}
	load();
	ring_check();
	zmc_redraw();
}

/* ---- drawing ---- */

static const char *const DAY_SHORT[7] = { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" };
static const char *const DAY_LETTER[7] = { "M", "T", "W", "T", "F", "S", "S" };

static void days_text(unsigned days, char *out, size_t size) {
	if (!days) {
		snprintf(out, size, "only once");
	} else if (days == 0x7f) {
		snprintf(out, size, "every day");
	} else if (days == 0x1f) {
		snprintf(out, size, "weekdays");
	} else if (days == 0x60) {
		snprintf(out, size, "weekends");
	} else {
		out[0] = 0;
		for (int d = 0; d < 7; d++) {
			if (days & (1u << d)) {
				size_t len = strlen(out);
				snprintf(out + len, size - len, "%s%s", len ? ", " : "", DAY_SHORT[d]);
			}
		}
	}
}

static void grey(cairo_t *cr) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
}

/* a chevron pointing up or down, centred at cx, cy */
static void chevron(cairo_t *cr, double cx, double cy, bool up) {
	zmc_fg(cr);
	cairo_set_line_width(cr, 2.5);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	double d = up ? -6 : 6;
	cairo_move_to(cr, cx - 12, cy - d);
	cairo_line_to(cr, cx, cy + d);
	cairo_line_to(cr, cx + 12, cy - d);
	cairo_stroke(cr);
}

/* a number to set: a chevron over it adds one, one under it takes one away
 * (the hit's arg: +1 or -1). Returns how tall it is. */
static double spinner(cairo_t *cr, double cx, double y, int value, const char *fmt, int action) {
	char text[16];
	snprintf(text, sizeof(text), fmt, value);
	chevron(cr, cx, y + 18, true);
	zmc_add_hit(cx - 44, y, 88, 40, action, 1);
	zmc_fg(cr);
	zmc_text_centred(cr, text, FONT_LIGHT, 64, cx, y + 36);
	chevron(cr, cx, y + 136, false);
	zmc_add_hit(cx - 44, y + 116, 88, 40, action, -1);
	return 156;
}

static double draw_alarms(cairo_t *cr) {
	zmc.pivot_after = "stopwatch";
	double y = zmc_pivot_next(cr, "alarms", "timer", ZMC_ACT_PIVOT, P_TIMER);
	if (!n_alarms) {
		grey(cr);
		y += zmc_text(cr, "You have no alarms. Tap add to make one.", FONT_REGULAR, 16, MARGIN, y + 4,
			zmc.width - 2 * MARGIN) + 24;
	}
	menu_at = -1;
	for (int i = 0; i < n_alarms; i++) {
		struct alarm *a = &alarms[i];
		char t[16], sub[160], days[64];
		snprintf(t, sizeof(t), "%d:%02d", a->hh, a->mm);
		if (a->on) zmc_fg(cr); else grey(cr);
		zmc_text(cr, t, FONT_LIGHT, 40, MARGIN, y - 4, 0);
		days_text(a->days, days, sizeof(days));
		if (a->snooze && a->on) {
			time_t s = (time_t)a->snooze;
			struct tm tm;
			localtime_r(&s, &tm);
			snprintf(sub, sizeof(sub), "snoozed until %d:%02d", tm.tm_hour, tm.tm_min);
		} else {
			snprintf(sub, sizeof(sub), "%s%s%s", a->label[0] ? a->label : "", a->label[0] ? ", " : "", days);
		}
		grey(cr);
		zmc_text_line(cr, sub, FONT_REGULAR, 14, MARGIN, y + 50, zmc.width - 2 * MARGIN - 70);
		zmc_add_hit(0, y - 4, zmc.width - 80, 76, ACT_OPEN, i);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 22, a->on);
		zmc_add_hit(zmc.width - 80, y - 4, 80, 76, ACT_TOGGLE, i);
		if (i == menu_for) menu_at = y + 72;
		y += 88;
	}
	y += 8;
	zmc_round_button(cr, zmc.width / 2, y, "add", "add", ACT_ADD, 0);
	y += 90;
	if (menu_for >= 0 && menu_at >= 0) {
		static const char *const items[] = { "delete" };
		zmc_menu(cr, menu_at, items, 1, ACT_MENU, ACT_MENU_CLOSE);
	}
	return y;
}

static double draw_edit(cairo_t *cr) {
	double y = zmc_header(cr, edit.id ? "edit alarm" : "new alarm");
	double cx = zmc.width / 2;
	spinner(cr, cx - 70, y, edit.hh, "%d", ACT_HOUR);
	zmc_fg(cr);
	zmc_text_centred(cr, ":", FONT_LIGHT, 64, cx, y + 32);
	y += spinner(cr, cx + 70, y, edit.mm, "%02d", ACT_MIN) + 14;
	grey(cr);
	zmc_text(cr, "repeats on", FONT_REGULAR, 14, MARGIN, y, 0);
	y += 24;
	double w = (zmc.width - 2 * MARGIN) / 7.0;
	for (int d = 0; d < 7; d++) {
		bool on = edit.days & (1u << d);
		double x = MARGIN + d * w;
		if (on) {
			zmc_accent(cr);
			cairo_rectangle(cr, x + 2, y, w - 4, w - 4);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
		} else {
			zmc_fg(cr);
			cairo_set_line_width(cr, 2);
			cairo_rectangle(cr, x + 3, y + 1, w - 6, w - 6);
			cairo_stroke(cr);
		}
		zmc_text_centred(cr, DAY_LETTER[d], FONT_SEMIBOLD, 16, x + w / 2, y + (w - 4) / 2 - 11);
		zmc_add_hit(x, y - 4, w, w + 4, ACT_DAY, d);
	}
	y += w + 4;
	char days[64];
	days_text(edit.days, days, sizeof(days));
	grey(cr);
	zmc_text(cr, days, FONT_REGULAR, 14, MARGIN, y, 0);
	y += 30;
	y = zmc_textbox(cr, y, "name", edit.label, label_focus, ACT_LABEL, 0) + 12;
	double bw = (zmc.width - 2 * MARGIN - 12) / 2;
	zmc_button(cr, MARGIN, y, bw, "save", ACT_SAVE, 0);
	if (edit.id) zmc_button(cr, MARGIN + bw + 12, y, bw, "delete", ACT_DELETE, 0);
	return y + 70;
}

static void hms(long s, char *out, size_t size) {
	if (s < 0) s = 0;
	if (s >= 3600) snprintf(out, size, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
	else snprintf(out, size, "%ld:%02ld", s / 60, s % 60);
}

static double draw_timer(cairo_t *cr) {
	zmc.pivot_after = "alarms";
	double y = zmc_pivot_next(cr, "timer", "stopwatch", ZMC_ACT_PIVOT, P_STOPWATCH);
	double cx = zmc.width / 2;
	double bw = (zmc.width - 2 * MARGIN - 12) / 2;
	if (timer_end || timer_left >= 0) {
		long left = timer_end ? (long)(timer_end - time(NULL)) : timer_left;
		char t[32];
		hms(left, t, sizeof(t));
		if (timer_end) zmc_fg(cr); else grey(cr);
		zmc_text_centred(cr, t, FONT_LIGHT, 72, cx, y + 30);
		y += 150;
		if (timer_end) {
			time_t at = (time_t)timer_end;
			struct tm tm;
			localtime_r(&at, &tm);
			char when[48];
			snprintf(when, sizeof(when), "rings at %d:%02d", tm.tm_hour, tm.tm_min);
			grey(cr);
			zmc_text_centred(cr, when, FONT_REGULAR, 16, cx, y - 40);
		} else {
			grey(cr);
			zmc_text_centred(cr, "paused", FONT_REGULAR, 16, cx, y - 40);
		}
		zmc_button(cr, MARGIN, y, bw, timer_end ? "pause" : "resume", ACT_T_PAUSE, 0);
		zmc_button(cr, MARGIN + bw + 12, y, bw, "reset", ACT_T_RESET, 0);
		return y + 70;
	}
	double gap = 104;
	spinner(cr, cx - gap, y, set_h, "%d", ACT_T_H);
	spinner(cr, cx, y, set_m, "%02d", ACT_T_M);
	y += spinner(cr, cx + gap, y, set_s, "%02d", ACT_T_S);
	grey(cr);
	zmc_text_centred(cr, "hours", FONT_REGULAR, 14, cx - gap, y - 6);
	zmc_text_centred(cr, "minutes", FONT_REGULAR, 14, cx, y - 6);
	zmc_text_centred(cr, "seconds", FONT_REGULAR, 14, cx + gap, y - 6);
	y += 30;
	zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN, "start", ACT_T_START, 0);
	return y + 70;
}

static void sw_text(long long ms, char *out, size_t size) {
	if (ms < 0) ms = 0;
	long long s = ms / 1000;
	if (s >= 3600)
		snprintf(out, size, "%lld:%02lld:%02lld.%lld", s / 3600, s / 60 % 60, s % 60, ms / 100 % 10);
	else
		snprintf(out, size, "%02lld:%02lld.%lld", s / 60, s % 60, ms / 100 % 10);
}

static double draw_stopwatch(cairo_t *cr) {
	zmc.pivot_after = "timer";
	double y = zmc_pivot_next(cr, "stopwatch", "alarms", ZMC_ACT_PIVOT, P_ALARMS);
	double cx = zmc.width / 2;
	char t[32];
	long long total = sw_total();
	sw_text(total, t, sizeof(t));
	zmc_fg(cr);
	zmc_text_centred(cr, t, FONT_LIGHT, 64, cx, y + 20);
	y += 120;
	double bw = (zmc.width - 2 * MARGIN - 12) / 2;
	zmc_button(cr, MARGIN, y, bw, sw_running ? "stop" : total ? "go on" : "start", ACT_SW_GO, 0);
	if (sw_running) zmc_button(cr, MARGIN + bw + 12, y, bw, "lap", ACT_SW_LAP, 0);
	else if (total) zmc_button(cr, MARGIN + bw + 12, y, bw, "reset", ACT_SW_RESET, 0);
	y += 64;
	for (int i = n_laps - 1; i >= 0; i--) {
		char lap[40], split[32], tot[32];
		snprintf(lap, sizeof(lap), "lap %d", i + 1);
		sw_text(laps[i] - (i ? laps[i - 1] : 0), split, sizeof(split));
		sw_text(laps[i], tot, sizeof(tot));
		grey(cr);
		zmc_text(cr, lap, FONT_REGULAR, 16, MARGIN, y, 0);
		zmc_fg(cr);
		zmc_text(cr, split, FONT_SEMILIGHT, 20, MARGIN + 90, y - 3, 0);
		grey(cr);
		zmc_text(cr, tot, FONT_REGULAR, 16, zmc.width - MARGIN - zmc_text_width(tot, FONT_REGULAR, 16), y, 0);
		y += 34;
	}
	return y + 30;
}

static double draw_ring(cairo_t *cr) {
	double cx = zmc.width / 2, y = 90;
	zmc_fg(cr);
	if (ring_timer) {
		zmc_text_centred(cr, "timer", FONT_LIGHT, 34, cx, y);
		grey(cr);
		zmc_text_centred(cr, "time is up", FONT_REGULAR, 18, cx, y + 56);
	} else {
		char t[16];
		snprintf(t, sizeof(t), "%d:%02d", ring_hh, ring_mm);
		zmc_text_centred(cr, t, FONT_LIGHT, 96, cx, y - 20);
		grey(cr);
		zmc_text_centred(cr, ring_label[0] ? ring_label : "alarm", FONT_REGULAR, 22, cx, y + 110);
	}
	y = zmc.height - 200;
	if (!ring_timer) {
		zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN, "snooze", ACT_SNOOZE, 0);
		y += 64;
	}
	zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN, "dismiss", ACT_DISMISS, 0);
	return zmc.height - zmc_header_h();
}

static double render(cairo_t *cr, int page) {
	switch (page) {
	case P_TIMER: return draw_timer(cr);
	case P_STOPWATCH: return draw_stopwatch(cr);
	case P_EDIT: return draw_edit(cr);
	case P_RING: return draw_ring(cr);
	default: return draw_alarms(cr);
	}
}

/* ---- the clock: the timer counts down, the stopwatch up ---- */

static int ticking_ms;

static void tick(void);

static void tick_set(void) {
	int want = 0;
	if (zmc.page == P_STOPWATCH && sw_running) want = 100;
	else if (zmc.page == P_TIMER && timer_end) want = 250;
	else if (zmc.page == P_ALARMS) want = 20000;	/* (a snooze running out) */
	if (want != ticking_ms) {
		ticking_ms = want;
		zmc_every(want, want ? tick : NULL);
	}
}

static void tick(void) {
	if (zmc.page == P_TIMER) {
		static long shown = -1;
		long left = timer_end ? (long)(timer_end - time(NULL)) : -1;
		if (left == shown) return;
		shown = left;
	}
	if (zmc.page == P_ALARMS) load();
	zmc_redraw();
}

/* ---- what is tapped ---- */

static int wrap(int v, int n) {
	return ((v % n) + n) % n;
}

static void edit_done(void) {
	label_focus = false;
	zmc_keyboard(false);
	zmc_go(P_ALARMS, -1);
}

static void activate(int action, int arg) {
	if (action != ACT_LABEL && label_focus) {
		label_focus = false;
		zmc_keyboard(false);
	}
	switch (action) {
	case ACT_ADD: {
		memset(&edit, 0, sizeof(edit));
		time_t t = time(NULL);
		struct tm tm;
		localtime_r(&t, &tm);
		edit.hh = tm.tm_hour;
		edit.mm = tm.tm_min;
		edit.on = true;
		zmc_go(P_EDIT, 1);
		break;
	}
	case ACT_OPEN:
		if (arg >= 0 && arg < n_alarms) {
			edit = alarms[arg];
			zmc_go(P_EDIT, 1);
		}
		break;
	case ACT_TOGGLE:
		if (arg >= 0 && arg < n_alarms) {
			struct alarm *a = &alarms[arg];
			a->on = !a->on;	/* (shown at once; the file follows) */
			a->snooze = 0;
			tell("set %u %d %d %d %u %s", a->id, a->on, a->hh, a->mm, a->days, a->label);
		}
		break;
	case ACT_MENU:
		if (menu_for >= 0 && menu_for < n_alarms) tell("delete %u", alarms[menu_for].id);
		menu_for = -1;
		break;
	case ACT_MENU_CLOSE:
		menu_for = -1;
		break;
	case ACT_HOUR: edit.hh = wrap(edit.hh + arg, 24); break;
	case ACT_MIN: edit.mm = wrap(edit.mm + arg, 60); break;
	case ACT_DAY: edit.days ^= 1u << arg; break;
	case ACT_LABEL:
		label_focus = true;
		zmc_keyboard(true);
		break;
	case ACT_SAVE:
		/* a saved alarm is on: that is what saving one is for */
		tell("set %u 1 %d %d %u %s", edit.id, edit.hh, edit.mm, edit.days, edit.label);
		edit_done();
		break;
	case ACT_DELETE:
		tell("delete %u", edit.id);
		edit_done();
		break;
	case ACT_T_H: set_h = wrap(set_h + arg, 24); break;
	case ACT_T_M: set_m = wrap(set_m + arg, 60); break;
	case ACT_T_S: set_s = wrap(set_s + arg, 60); break;
	case ACT_T_START: {
		long s = set_h * 3600L + set_m * 60L + set_s;
		if (s > 0) {
			tell("timer start %ld", s);
			timer_end = time(NULL) + s;	/* (until the file says so) */
		}
		break;
	}
	case ACT_T_PAUSE:
		if (timer_end) {
			tell("timer pause");
			timer_left = (long)(timer_end - time(NULL));
			timer_end = 0;
		} else {
			tell("timer resume");
			timer_end = time(NULL) + timer_left;
			timer_left = -1;
		}
		break;
	case ACT_T_RESET:
		tell("timer reset");
		timer_end = 0;
		timer_left = -1;
		break;
	case ACT_SW_GO:
		if (sw_running) {
			sw_acc_ms += now_ms() - sw_start_ms;
			sw_running = false;
		} else {
			sw_start_ms = now_ms();
			sw_running = true;
		}
		sw_save();
		break;
	case ACT_SW_LAP:
		if (n_laps < MAX_LAPS) laps[n_laps++] = sw_total();
		sw_save();
		break;
	case ACT_SW_RESET:
		sw_running = false;
		sw_acc_ms = 0;
		n_laps = 0;
		sw_save();
		break;
	case ACT_SNOOZE:
		tone_stop();
		tell("snooze");
		break;
	case ACT_DISMISS:
		tone_stop();
		tell("dismiss");
		break;
	}
	tick_set();
}

static bool hold(int action, int arg) {
	if (zmc.page == P_ALARMS && (action == ACT_OPEN || action == ACT_TOGGLE) && menu_for < 0) {
		menu_for = arg;
		return true;
	}
	return false;
}

static void typed(const char *text) {
	if (!label_focus || zmc.page != P_EDIT) return;
	size_t len = strlen(edit.label);
	if (!strcmp(text, "\b")) {
		while (len > 0 && ((unsigned char)edit.label[len - 1] & 0xc0) == 0x80) len--;
		if (len > 0) len--;
		edit.label[len] = 0;
	} else if (!strcmp(text, "\n")) {
		label_focus = false;
		zmc_keyboard(false);
	} else if ((unsigned char)text[0] >= ' ' && len + strlen(text) < sizeof(edit.label) - 1) {
		strcat(edit.label, text);
	}
}

static bool back(void) {
	if (zmc.page == P_RING) return true;	/* (it rings until it is answered) */
	if (menu_for >= 0) {
		menu_for = -1;
		zmc_redraw();
		return true;
	}
	if (zmc.page == P_EDIT) {
		edit_done();
		return true;
	}
	return false;
}

static void arrived(int page) {
	if (page == P_ALARMS || page == P_TIMER || page == P_STOPWATCH) zmc_pivot_changed();
	if (page == P_ALARMS) load();
	tick_set();
}

static const struct zmc_app app = {
	.app_id = "ztalarms", .title = "Alarms", .caps = "ALARMS",
	.render = render, .activate = activate, .back = back, .hold = hold, .text = typed, .arrived = arrived,
};

int main(int argc, char **argv) {
	atexit(tone_stop);
	signal(SIGPIPE, SIG_IGN);
	const char *home = getenv("HOME") ?: "", *run = getenv("XDG_RUNTIME_DIR") ?: "/run/user/1000";
	char dir[PATH_MAX];
	snprintf(dir, sizeof(dir), "%s/.local/share/ztmetro", home);
	snprintf(alarms_path, sizeof(alarms_path), "%s/alarms", dir);
	snprintf(state_path, sizeof(state_path), "%s/alarms.state", dir);
	snprintf(sw_path, sizeof(sw_path), "%s/stopwatch", dir);
	snprintf(ring_path, sizeof(ring_path), "%s/ztalarms-ringing", run);
	snprintf(ctl_path, sizeof(ctl_path), "%s/ztalarmd.ctl", run);
	load();
	sw_load();
	if (argc == 4 && !strcmp(argv[1], "--render")) {
		int page = !strcmp(argv[2], "timer") ? P_TIMER : !strcmp(argv[2], "stopwatch") ? P_STOPWATCH :
			!strcmp(argv[2], "edit") ? P_EDIT : !strcmp(argv[2], "ring") ? P_RING : P_ALARMS;
		if (page == P_RING) {
			ringing = true;
			ring_hh = 7;
			ring_mm = 30;
			snprintf(ring_label, sizeof(ring_label), "wake up");
		}
		if (page == P_EDIT) {
			edit.hh = 7;
			edit.mm = 30;
			edit.days = 0x1f;
		}
		return zmc_render_png(&app, page, 712, argv[3]);
	}
	started_to_ring = argc == 2 && !strcmp(argv[1], "--ring");

	/* ztalarmd's files change, and the ring comes and goes */
	int in = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (in >= 0) {
		mkdir(dir, 0755);
		inotify_add_watch(in, dir, IN_MOVED_TO | IN_CLOSE_WRITE);
		inotify_add_watch(in, run, IN_CREATE | IN_MOVED_TO | IN_DELETE | IN_CLOSE_WRITE);
		zmc_watch_fd(in, changed, NULL);
	}
	int first = P_ALARMS;
	if (access(ring_path, F_OK) == 0) {
		first = P_RING;
		ring_read();
		tone_start();
	} else if (started_to_ring) {
		return 0;	/* answered already */
	}
	return zmc_run(&app, first);
}
