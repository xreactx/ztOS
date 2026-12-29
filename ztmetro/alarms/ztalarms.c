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

#include <dirent.h>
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
#define ALARM_TONE "Ring01-WP8.wav"	/* unless the settings say otherwise */
#define MAX_TONES 96
#define SOUNDS "/usr/local/share/sounds/ztos/phone/"

enum { P_ALARMS, P_TIMER, P_STOPWATCH, P_EDIT, P_RING, P_SETTINGS, P_PAD, P_WORLD, P_CITY };

enum {
	ACT_ADD = 1, ACT_OPEN, ACT_TOGGLE, ACT_MENU, ACT_MENU_CLOSE,
	ACT_HOUR, ACT_MIN, ACT_DAY, ACT_LABEL, ACT_SAVE, ACT_DELETE,
	ACT_T_H, ACT_T_M, ACT_T_S, ACT_T_START, ACT_T_PAUSE, ACT_T_RESET,
	ACT_SW_GO, ACT_SW_LAP, ACT_SW_RESET,
	ACT_SNOOZE, ACT_DISMISS,
	ACT_SETTINGS, ACT_P_SNOOZE, ACT_P_TONE,
	ACT_PAD, ACT_PAD_KEY, ACT_PAD_ERASE, ACT_PAD_DONE,
	ACT_CITY, ACT_CITY_ADD, ACT_CITY_MENU, ACT_CITY_MENU_CLOSE, ACT_SEARCH, ACT_FOUND,
};

/* the number pad: the alarm's time (4 digits, HH:MM) or the timer's length
 * (6, H:MM:SS), typed in from the right as on a microwave */
static bool pad_timer;
static char pad_digits[8];
static char pad_note[64];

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

static char ring_path[PATH_MAX], ctl_path[PATH_MAX], config_path[PATH_MAX];

/* the settings (~/.config/ztmetro/alarms, which ztalarmd reads for the snooze) */
static const int SNOOZES[] = { 5, 10, 15, 20, 30 };
static const char *const SNOOZE_NAMES[] = { "5 minutes", "10 minutes", "15 minutes", "20 minutes", "30 minutes" };
#define N_SNOOZES 5
static int snooze_min = 10;
static char tone[64] = ALARM_TONE;
static char *tones[MAX_TONES];	/* the ringtones there are, without .wav */
static int n_tones;
static int open_picker;		/* the picker that is open (its action), or 0 */
static pid_t preview_pid;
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

/* ---- the settings ---- */

static void config_load(void) {
	char line[160], word[64];
	int v;
	FILE *f = fopen(config_path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "snooze = %d", &v) == 1 && v >= 1 && v <= 60) snooze_min = v;
		else if (sscanf(line, "tone = %63s", word) == 1 && !strchr(word, '/') && word[0] != '.') {
			snprintf(tone, sizeof(tone), "%s", word);
		}
	}
	if (f) fclose(f);
}

static void config_save(void) {
	char tmp[PATH_MAX + 8], dir[PATH_MAX];
	snprintf(dir, sizeof(dir), "%s/.config/ztmetro", getenv("HOME") ?: "");
	mkdir(dir, 0755);
	snprintf(tmp, sizeof(tmp), "%s.new", config_path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fprintf(f, "snooze = %d\ntone = %s\n", snooze_min, tone);
	fclose(f);
	rename(tmp, config_path);
}

static int tone_cmp(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* the phone's ringtones: not its tones for calls (dtmf, busy, ringback...) */
static void tones_load(void) {
	DIR *d = opendir(SOUNDS);
	struct dirent *e;
	while (d && n_tones < MAX_TONES && (e = readdir(d))) {
		size_t len = strlen(e->d_name);
		if (len < 5 || strcmp(e->d_name + len - 4, ".wav")) continue;
		static const char *const NOT[] = { "dtmf", "ringback", "Busy", "Calldrop", "Callwait", "Disconnct" };
		bool skip = false;
		for (size_t i = 0; i < sizeof(NOT) / sizeof(NOT[0]); i++) {
			if (!strncmp(e->d_name, NOT[i], strlen(NOT[i]))) skip = true;
		}
		if (skip) continue;
		tones[n_tones] = strndup(e->d_name, len - 4);
		if (tones[n_tones]) n_tones++;
	}
	if (d) closedir(d);
	qsort(tones, (size_t)n_tones, sizeof(tones[0]), tone_cmp);
}

static void preview_stop(void) {
	if (preview_pid > 0) {
		kill(preview_pid, SIGTERM);
		waitpid(preview_pid, NULL, 0);
	}
	preview_pid = 0;
}

/* a ringtone chosen: heard once */
static void preview(const char *file) {
	preview_stop();
	char path[512];
	snprintf(path, sizeof(path), "%s%s", SOUNDS, file);
	pid_t pid = fork();
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		execlp("pw-play", "pw-play", "--volume", "0.6", path, (char *)NULL);
		_exit(127);
	}
	if (pid > 0) preview_pid = pid;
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
	preview_stop();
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
	snprintf(path, sizeof(path), "%s%s", SOUNDS, tone);
	if (access(path, R_OK) != 0) snprintf(path, sizeof(path), "%s%s", SOUNDS, ALARM_TONE);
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
	vibe_pid = vibe_start(VIBE_DEFAULT, strrchr(path, '/') + 1, false);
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

/* ---- the world clock: the cities in ~/.local/share/ztmetro/worldclock,
 * a line each, "ZONE<tab>NAME"; the places to add come from tzdata ---- */

#define MAX_CITIES 32
#define MAX_ZONES 700
#define MAX_FOUND 60
#define ZONEINFO "/usr/share/zoneinfo/"

struct city { char tz[64], name[48], country[48]; };
static struct city cities[MAX_CITIES];
static int n_cities;
static char world_path[PATH_MAX];
static int city_menu = -1;
static double city_menu_at = -1;
static struct city *zones;	/* every place there is, by name */
static int n_zones;
static char search[48];
static bool search_focus;
static int found[MAX_FOUND], n_found;
static bool found_more;

/* the big cities that are not a zone's own name */
static const char *const ALIASES[][3] = {
	{ "America/Los_Angeles", "San Francisco", "United States" },
	{ "America/Los_Angeles", "Seattle", "United States" },
	{ "America/Los_Angeles", "San Diego", "United States" },
	{ "America/Los_Angeles", "Las Vegas", "United States" },
	{ "America/New_York", "Washington", "United States" },
	{ "America/New_York", "Boston", "United States" },
	{ "America/New_York", "Atlanta", "United States" },
	{ "America/New_York", "Miami", "United States" },
	{ "America/New_York", "Philadelphia", "United States" },
	{ "America/Chicago", "Dallas", "United States" },
	{ "America/Chicago", "Houston", "United States" },
	{ "America/Chicago", "Austin", "United States" },
	{ "America/Chicago", "New Orleans", "United States" },
	{ "America/Denver", "Salt Lake City", "United States" },
	{ "America/Sao_Paulo", "Rio de Janeiro", "Brazil" },
	{ "Asia/Shanghai", "Beijing", "China" },
	{ "Asia/Kolkata", "Mumbai", "India" },
	{ "Asia/Kolkata", "New Delhi", "India" },
	{ "Asia/Kolkata", "Bangalore", "India" },
	{ "Asia/Tokyo", "Osaka", "Japan" },
	{ "Europe/Zurich", "Geneva", "Switzerland" },
	{ "Europe/Berlin", "Munich", "Germany" },
	{ "Europe/Berlin", "Frankfurt", "Germany" },
	{ "Europe/Madrid", "Barcelona", "Spain" },
	{ "Europe/Rome", "Milan", "Italy" },
	{ "Asia/Dubai", "Abu Dhabi", "United Arab Emirates" },
	{ "Australia/Sydney", "Canberra", "Australia" },
	{ "Pacific/Auckland", "Wellington", "New Zealand" },
	{ "America/Toronto", "Ottawa", "Canada" },
	{ "America/Toronto", "Montreal", "Canada" },
	{ "Asia/Jerusalem", "Tel Aviv", "Israel" },
};

/* "America/Argentina/Buenos_Aires" -> "Buenos Aires" */
static void zone_city(const char *tz, char *out, size_t size) {
	const char *slash = strrchr(tz, '/');
	snprintf(out, size, "%s", slash ? slash + 1 : tz);
	for (char *c = out; *c; c++) if (*c == '_') *c = ' ';
}

static void world_load(void) {
	n_cities = 0;
	char line[256];
	FILE *f = fopen(world_path, "r");
	while (f && n_cities < MAX_CITIES && fgets(line, sizeof(line), f)) {
		struct city *c = &cities[n_cities];
		line[strcspn(line, "\n")] = 0;
		char *tab = strchr(line, '\t');
		if (!tab || tab == line) continue;
		*tab = 0;
		snprintf(c->tz, sizeof(c->tz), "%s", line);
		snprintf(c->name, sizeof(c->name), "%s", tab + 1);
		n_cities++;
	}
	if (f) fclose(f);
}

static void world_save(void) {
	char tmp[PATH_MAX + 8];
	snprintf(tmp, sizeof(tmp), "%s.new", world_path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < n_cities; i++) fprintf(f, "%s\t%s\n", cities[i].tz, cities[i].name);
	if (fclose(f) == 0) rename(tmp, world_path);
}

static int zone_cmp(const void *a, const void *b) {
	return strcasecmp(((const struct city *)a)->name, ((const struct city *)b)->name);
}

static void zones_load(void) {
	if (zones) return;
	zones = calloc(MAX_ZONES, sizeof(*zones));
	if (!zones) return;
	static char cc[400][3], country[400][48];
	int n_cc = 0;
	char line[512];
	FILE *f = fopen(ZONEINFO "iso3166.tab", "r");
	while (f && n_cc < 400 && fgets(line, sizeof(line), f)) {
		if (line[0] == '#' || strlen(line) < 4 || line[2] != '\t') continue;
		line[strcspn(line, "\n")] = 0;
		memcpy(cc[n_cc], line, 2);
		cc[n_cc][2] = 0;
		snprintf(country[n_cc], sizeof(country[0]), "%s", line + 3);
		n_cc++;
	}
	if (f) fclose(f);
	f = fopen(ZONEINFO "zone.tab", "r");
	while (f && n_zones < MAX_ZONES && fgets(line, sizeof(line), f)) {
		if (line[0] == '#') continue;
		line[strcspn(line, "\n")] = 0;
		char *fld[4] = { line };
		int n = 1;
		for (char *p = line; *p && n < 4; p++) if (*p == '\t') { *p = 0; fld[n++] = p + 1; }
		if (n < 3) continue;
		struct city *z = &zones[n_zones++];
		snprintf(z->tz, sizeof(z->tz), "%s", fld[2]);
		zone_city(z->tz, z->name, sizeof(z->name));
		for (int i = 0; i < n_cc; i++) {
			if (!strcmp(cc[i], fld[0])) {
				snprintf(z->country, sizeof(z->country), "%s", country[i]);
				break;
			}
		}
	}
	if (f) fclose(f);
	for (size_t i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]) && n_zones < MAX_ZONES; i++) {
		struct city *z = &zones[n_zones++];
		snprintf(z->tz, sizeof(z->tz), "%s", ALIASES[i][0]);
		snprintf(z->name, sizeof(z->name), "%s", ALIASES[i][1]);
		snprintf(z->country, sizeof(z->country), "%s", ALIASES[i][2]);
	}
	qsort(zones, (size_t)n_zones, sizeof(*zones), zone_cmp);
}

/* a word in the name or the country starts with what is typed */
static bool word_match(const char *s, const char *q) {
	size_t n = strlen(q);
	for (const char *p = s; *p; p++) {
		if ((p == s || p[-1] == ' ' || p[-1] == '(' || p[-1] == '-') && !strncasecmp(p, q, n)) return true;
	}
	return false;
}

static void search_run(void) {
	n_found = 0;
	found_more = false;
	if (!search[0]) return;
	for (int i = 0; i < n_zones; i++) {
		if (!word_match(zones[i].name, search) && !word_match(zones[i].country, search)) continue;
		if (n_found == MAX_FOUND) {
			found_more = true;
			break;
		}
		found[n_found++] = i;
	}
}

/* the time at t in a zone; tz NULL: here */
static void zone_time(const char *tz, time_t t, struct tm *out) {
	if (!tz) {
		localtime_r(&t, out);
		return;
	}
	const char *old = getenv("TZ");
	char keep[128] = "";
	if (old) snprintf(keep, sizeof(keep), "%s", old);
	setenv("TZ", tz, 1);
	tzset();
	localtime_r(&t, out);
	if (old) setenv("TZ", keep, 1); else unsetenv("TZ");
	tzset();
}

/* "tomorrow, 9 hrs ahead" */
static void zone_detail(const struct tm *there, const struct tm *here, char *out, size_t size) {
	int day = there->tm_year != here->tm_year ? (there->tm_year > here->tm_year ? 1 : -1)
		: there->tm_yday - here->tm_yday;
	const char *word = day > 0 ? "tomorrow" : day < 0 ? "yesterday" : "today";
	long mins = (there->tm_gmtoff - here->tm_gmtoff) / 60, a = labs(mins);
	char diff[48];
	if (!mins) snprintf(diff, sizeof(diff), "same time");
	else if (a % 60) snprintf(diff, sizeof(diff), "%ld hr%s %ld min %s", a / 60, a / 60 == 1 ? "" : "s", a % 60,
		mins > 0 ? "ahead" : "behind");
	else snprintf(diff, sizeof(diff), "%ld hr%s %s", a / 60, a / 60 == 1 ? "" : "s", mins > 0 ? "ahead" : "behind");
	snprintf(out, size, "%s, %s", word, diff);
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
	/* the number itself: the number pad, to type the time in */
	zmc_add_hit(cx - 50, y + 40, 100, 76, ACT_PAD, action == ACT_HOUR || action == ACT_MIN ? 0 : 1);
	zmc_fg(cr);
	zmc_text_centred(cr, text, FONT_LIGHT, 64, cx, y + 36);
	chevron(cr, cx, y + 136, false);
	zmc_add_hit(cx - 44, y + 116, 88, 40, action, -1);
	return 156;
}

static double draw_alarms(cairo_t *cr) {
	zmc.pivot_after = "stopwatch";
	double y = zmc_pivot_next(cr, "alarms", "world clock", ZMC_ACT_PIVOT, P_WORLD);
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
	char detail[120], name[64];
	snprintf(name, sizeof(name), "%s", tone);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	snprintf(detail, sizeof(detail), "snooze %d minutes, %s", snooze_min, name);
	y = zmc_entry(cr, y, "settings", detail, ACT_SETTINGS, 0);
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
	zmc.pivot_after = "world clock";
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

/* one place: its name and how it stands to here on the left, its time on the right */
static double world_row(cairo_t *cr, double y, const char *name, const struct tm *there, const char *detail,
	bool here) {
	char t[16];
	snprintf(t, sizeof(t), "%d:%02d", there->tm_hour, there->tm_min);
	double tw = zmc_text_width(t, FONT_LIGHT, 40);
	if (here) zmc_accent(cr); else zmc_fg(cr);
	zmc_text_line(cr, name, FONT_SEMILIGHT, 24, MARGIN, y, zmc.width - 2 * MARGIN - tw - 16);
	grey(cr);
	zmc_text_line(cr, detail, FONT_REGULAR, 14, MARGIN, y + 36, zmc.width - 2 * MARGIN - tw - 16);
	zmc_fg(cr);
	zmc_text(cr, t, FONT_LIGHT, 40, zmc.width - MARGIN - tw, y - 4, 0);
	return y + 80;
}

static double draw_world(cairo_t *cr) {
	zmc.pivot_after = "alarms";
	double y = zmc_pivot_next(cr, "world clock", "timer", ZMC_ACT_PIVOT, P_TIMER);
	time_t now = time(NULL);
	struct tm here, there;
	zone_time(NULL, now, &here);
	char name[64] = "here", detail[96], link[PATH_MAX];
	ssize_t n = readlink("/etc/localtime", link, sizeof(link) - 1);
	if (n > 0) {
		link[n] = 0;
		zone_city(link, name, sizeof(name));
	}
	snprintf(detail, sizeof(detail), "local time%s%s", here.tm_zone ? ", " : "", here.tm_zone ? here.tm_zone : "");
	y = world_row(cr, y, name, &here, detail, true);
	city_menu_at = -1;
	for (int i = 0; i < n_cities; i++) {
		zone_time(cities[i].tz, now, &there);
		zone_detail(&there, &here, detail, sizeof(detail));
		zmc_add_hit(0, y - 4, zmc.width, 76, ACT_CITY, i);
		if (i == city_menu) city_menu_at = y + 72;
		y = world_row(cr, y, cities[i].name, &there, detail, false);
	}
	if (!n_cities) {
		grey(cr);
		y += zmc_text(cr, "Tap add to see the time in another city.", FONT_REGULAR, 16, MARGIN, y + 4,
			zmc.width - 2 * MARGIN) + 24;
	}
	y += 8;
	if (n_cities < MAX_CITIES) {
		zmc_round_button(cr, zmc.width / 2, y, "add", "add", ACT_CITY_ADD, 0);
		y += 90;
	}
	if (city_menu >= 0 && city_menu_at >= 0) {
		static const char *const items[] = { "delete" };
		zmc_menu(cr, city_menu_at, items, 1, ACT_CITY_MENU, ACT_CITY_MENU_CLOSE);
	}
	return y;
}

static double draw_city(cairo_t *cr) {
	double y = zmc_header(cr, "add a city");
	y = zmc_textbox(cr, y, "city or country", search, search_focus, ACT_SEARCH, 0) + 14;
	if (!zones || !n_zones) {
		grey(cr);
		return y + zmc_text(cr, "The phone has no list of time zones (tzdata).", FONT_REGULAR, 16, MARGIN, y,
			zmc.width - 2 * MARGIN) + 24;
	}
	if (!search[0]) {
		grey(cr);
		return y + zmc_text(cr, "Type the name of a city or a country.", FONT_REGULAR, 16, MARGIN, y,
			zmc.width - 2 * MARGIN) + 24;
	}
	if (!n_found) {
		grey(cr);
		return y + zmc_text(cr, "No places match.", FONT_REGULAR, 16, MARGIN, y, zmc.width - 2 * MARGIN) + 24;
	}
	time_t now = time(NULL);
	struct tm here, there;
	zone_time(NULL, now, &here);
	for (int i = 0; i < n_found; i++) {
		const struct city *z = &zones[found[i]];
		char t[16], sub[120];
		zone_time(z->tz, now, &there);
		snprintf(t, sizeof(t), "%d:%02d", there.tm_hour, there.tm_min);
		double tw = zmc_text_width(t, FONT_REGULAR, 18);
		zmc_fg(cr);
		zmc_text_line(cr, z->name, FONT_SEMILIGHT, 22, MARGIN, y, zmc.width - 2 * MARGIN - tw - 16);
		grey(cr);
		snprintf(sub, sizeof(sub), "%s", z->country[0] ? z->country : z->tz);
		zmc_text_line(cr, sub, FONT_REGULAR, 14, MARGIN, y + 32, zmc.width - 2 * MARGIN - tw - 16);
		zmc_text(cr, t, FONT_REGULAR, 18, zmc.width - MARGIN - tw, y + 6, 0);
		zmc_add_hit(0, y - 6, zmc.width, 64, ACT_FOUND, i);
		y += 64;
	}
	if (found_more) {
		grey(cr);
		y += zmc_text(cr, "Type more to see the rest.", FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
	}
	return y + 24;
}

static double draw_settings(cairo_t *cr) {
	double y = zmc_header(cr, "settings");
	int sel = 1;
	for (int i = 0; i < N_SNOOZES; i++) if (SNOOZES[i] == snooze_min) sel = i;
	y = zmc_picker(cr, y, "snooze for", SNOOZE_NAMES, N_SNOOZES, sel, open_picker == ACT_P_SNOOZE, ACT_P_SNOOZE) + 12;
	int t = 0;
	for (int i = 0; i < n_tones; i++) {
		size_t len = strlen(tones[i]);
		if (!strncmp(tone, tones[i], len) && !strcmp(tone + len, ".wav")) t = i;
	}
	if (n_tones) {
		y = zmc_picker(cr, y, "alarm sound", (const char *const *)tones, n_tones, t,
			open_picker == ACT_P_TONE, ACT_P_TONE) + 12;
	}
	grey(cr);
	y += zmc_text(cr, "An alarm rings at the ringer's volume, or half volume if the ringer is lower or off. "
		"Power or a volume key snoozes it.", FONT_REGULAR, 14, MARGIN, y + 8, zmc.width - 2 * MARGIN);
	return y + 40;
}

/* what has been typed, laid into the time's places from the right: places
 * not yet typed show the value as it is, in grey */
static void pad_places(int *out, int n) {
	int len = (int)strlen(pad_digits);
	for (int i = 0; i < n; i++) out[i] = -1;
	for (int i = 0; i < len; i++) out[n - len + i] = pad_digits[i] - '0';
}

static double draw_pad(cairo_t *cr) {
	double y = zmc_header(cr, pad_timer ? "set timer" : "set time");
	double cx = zmc.width / 2;
	int n = pad_timer ? 6 : 4, d[6];
	pad_places(d, n);
	int was[6];
	if (pad_timer) {
		int v[6] = { set_h / 10, set_h % 10, set_m / 10, set_m % 10, set_s / 10, set_s % 10 };
		memcpy(was, v, sizeof(v));
	} else {
		int v[4] = { edit.hh / 10, edit.hh % 10, edit.mm / 10, edit.mm % 10 };
		memcpy(was, v, sizeof(v));
	}
	/* the digits, with their colons: typed ones white, the rest grey */
	const double dw = 40, cw = 18, size = 60;
	double w = n * dw + (n / 2 - 1) * cw, x = cx - w / 2;
	for (int i = 0; i < n; i++) {
		char c[2] = { (char)('0' + (d[i] >= 0 ? d[i] : was[i])), 0 };
		if (d[i] >= 0) zmc_fg(cr); else grey(cr);
		zmc_text_centred(cr, c, FONT_LIGHT, size, x + dw / 2, y);
		x += dw;
		if (i % 2 == 1 && i < n - 1) {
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
	/* the keys: 1-9, then erase, 0, done */
	const double gap = 8, kw = (zmc.width - 2 * MARGIN - 2 * gap) / 3, kh = 64;
	static const char *const LABELS[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "erase", "0", "done" };
	for (int k = 0; k < 12; k++) {
		double kx = MARGIN + (k % 3) * (kw + gap), ky = y + (k / 3) * (kh + gap);
		int action = k == 9 ? ACT_PAD_ERASE : k == 11 ? ACT_PAD_DONE : ACT_PAD_KEY;
		int arg = k == 10 ? 0 : k + 1;
		if (k == 11) {
			zmc_accent(cr);
		} else {
			cairo_set_source_rgb(cr, 0.16, 0.16, 0.16);
		}
		cairo_rectangle(cr, kx, ky, kw, kh);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		bool word = k == 9 || k == 11;
		zmc_text_centred(cr, LABELS[k], word ? FONT_SEMIBOLD : FONT_SEMILIGHT, word ? 18 : 30, kx + kw / 2,
			ky + (word ? 20 : 10));
		zmc_add_hit(kx, ky, kw, kh, action, arg);
	}
	return y + 4 * (kh + gap) + 20;
}

/* the typed time taken, if it is one */
static bool pad_take(void) {
	int n = pad_timer ? 6 : 4, d[6], v[6];
	if (!pad_digits[0]) return true;	/* nothing typed: as it was */
	pad_places(d, n);
	for (int i = 0; i < n; i++) v[i] = d[i] < 0 ? 0 : d[i];
	if (pad_timer) {
		int h = v[0] * 10 + v[1], m = v[2] * 10 + v[3], sec = v[4] * 10 + v[5];
		/* 90 seconds is a minute and a half, as a microwave takes it */
		long total = h * 3600L + m * 60L + sec;
		if (total <= 0) {
			snprintf(pad_note, sizeof(pad_note), "type how long");
			return false;
		}
		if (total >= 24 * 3600L) {
			snprintf(pad_note, sizeof(pad_note), "up to 23:59:59");
			return false;
		}
		set_h = (int)(total / 3600);
		set_m = (int)(total / 60 % 60);
		set_s = (int)(total % 60);
	} else {
		int h = v[0] * 10 + v[1], m = v[2] * 10 + v[3];
		if (h > 23 || m > 59) {
			snprintf(pad_note, sizeof(pad_note), "not a time: up to 23:59");
			return false;
		}
		edit.hh = h;
		edit.mm = m;
	}
	return true;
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
	case P_SETTINGS: return draw_settings(cr);
	case P_PAD: return draw_pad(cr);
	case P_WORLD: return draw_world(cr);
	case P_CITY: return draw_city(cr);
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
	else if (zmc.page == P_WORLD || zmc.page == P_CITY) want = 2000;	/* (the minute turning) */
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
	if (zmc.page == P_WORLD || zmc.page == P_CITY) {
		static time_t shown_min;
		time_t m = time(NULL) / 60;
		if (m == shown_min) return;
		shown_min = m;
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
	if (action != ACT_SEARCH && search_focus) {
		search_focus = false;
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
	case ACT_PAD:
		pad_timer = arg == 1;
		pad_digits[0] = 0;
		pad_note[0] = 0;
		zmc_go(P_PAD, 1);
		break;
	case ACT_PAD_KEY: {
		size_t len = strlen(pad_digits), max = pad_timer ? 6 : 4;
		pad_note[0] = 0;
		if (len < max && arg >= 0 && arg <= 9) {
			if (len == 0 && arg == 0) break;	/* (a leading 0 changes nothing) */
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
	case ACT_PAD_DONE:
		if (pad_take()) zmc_go(pad_timer ? P_TIMER : P_EDIT, -1);
		break;
	case ACT_SETTINGS:
		open_picker = 0;
		zmc_go(P_SETTINGS, 1);
		break;
	case ACT_P_SNOOZE:
	case ACT_P_TONE:
		if (arg < 0) {
			open_picker = open_picker == action ? 0 : action;
			break;
		}
		open_picker = 0;
		if (action == ACT_P_SNOOZE && arg < N_SNOOZES) {
			snooze_min = SNOOZES[arg];
		} else if (action == ACT_P_TONE && arg < n_tones) {
			snprintf(tone, sizeof(tone), "%s.wav", tones[arg]);
			preview(tone);
		}
		config_save();
		break;
	case ACT_CITY:
		break;	/* (held, it can be deleted) */
	case ACT_CITY_MENU:
		if (city_menu >= 0 && city_menu < n_cities) {
			memmove(&cities[city_menu], &cities[city_menu + 1],
				(size_t)(n_cities - city_menu - 1) * sizeof(cities[0]));
			n_cities--;
			world_save();
		}
		city_menu = -1;
		break;
	case ACT_CITY_MENU_CLOSE:
		city_menu = -1;
		break;
	case ACT_CITY_ADD:
		zones_load();
		search[0] = 0;
		search_run();
		search_focus = true;
		zmc_keyboard(true);
		zmc_go(P_CITY, 1);
		break;
	case ACT_SEARCH:
		search_focus = true;
		zmc_keyboard(true);
		break;
	case ACT_FOUND:
		if (arg >= 0 && arg < n_found && n_cities < MAX_CITIES) {
			const struct city *z = &zones[found[arg]];
			bool have = false;
			for (int i = 0; i < n_cities; i++)
				if (!strcmp(cities[i].tz, z->tz) && !strcmp(cities[i].name, z->name)) have = true;
			if (!have) {
				cities[n_cities++] = *z;
				world_save();
			}
			zmc_go(P_WORLD, -1);
		}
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
	if (zmc.page == P_WORLD && action == ACT_CITY && city_menu < 0) {
		city_menu = arg;
		return true;
	}
	return false;
}

static void typed(const char *text) {
	if (search_focus && zmc.page == P_CITY) {
		size_t len = strlen(search);
		if (!strcmp(text, "\b")) {
			while (len > 0 && ((unsigned char)search[len - 1] & 0xc0) == 0x80) len--;
			if (len > 0) len--;
			search[len] = 0;
		} else if (!strcmp(text, "\n")) {
			search_focus = false;
			zmc_keyboard(false);
		} else if ((unsigned char)text[0] >= ' ' && len + strlen(text) < sizeof(search) - 1) {
			strcat(search, text);
		}
		search_run();
		zmc_redraw();
		return;
	}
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
	if (menu_for >= 0 || city_menu >= 0) {
		menu_for = city_menu = -1;
		zmc_redraw();
		return true;
	}
	if (zmc.page == P_CITY) {
		search_focus = false;
		zmc_keyboard(false);
		zmc_go(P_WORLD, -1);
		return true;
	}
	if (zmc.page == P_EDIT) {
		edit_done();
		return true;
	}
	if (zmc.page == P_PAD) {
		zmc_go(pad_timer ? P_TIMER : P_EDIT, -1);	/* (nothing changed) */
		return true;
	}
	if (zmc.page == P_SETTINGS) {
		if (open_picker) {
			open_picker = 0;
			zmc_redraw();
			return true;
		}
		preview_stop();
		zmc_go(P_ALARMS, -1);
		return true;
	}
	return false;
}

static void arrived(int page) {
	if (page == P_ALARMS || page == P_TIMER || page == P_STOPWATCH || page == P_WORLD) zmc_pivot_changed();
	if (page == P_ALARMS) load();
	tick_set();
}

/* the Windows 10 style's menu: the tabs */
static const struct zmc_tab nav_tabs[] = { { "alarms", P_ALARMS, ZMC_ACT_PIVOT }, { "world clock", P_WORLD, ZMC_ACT_PIVOT }, { "timer", P_TIMER, ZMC_ACT_PIVOT }, { "stopwatch", P_STOPWATCH, ZMC_ACT_PIVOT } };

static const struct zmc_app app = {
	.app_id = "ztalarms", .title = "Alarms", .caps = "ALARMS",
	.render = render, .activate = activate, .back = back, .hold = hold, .text = typed, .arrived = arrived,
	.tabs = nav_tabs, .n_tabs = (int)(sizeof(nav_tabs) / sizeof(nav_tabs[0])),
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
	snprintf(world_path, sizeof(world_path), "%s/worldclock", dir);
	snprintf(ring_path, sizeof(ring_path), "%s/ztalarms-ringing", run);
	snprintf(ctl_path, sizeof(ctl_path), "%s/ztalarmd.ctl", run);
	snprintf(config_path, sizeof(config_path), "%s/.config/ztmetro/alarms", home);
	config_load();
	tones_load();
	load();
	sw_load();
	world_load();
	if (argc == 4 && !strcmp(argv[1], "--render")) {
		int page = !strcmp(argv[2], "timer") ? P_TIMER : !strcmp(argv[2], "stopwatch") ? P_STOPWATCH :
			!strcmp(argv[2], "edit") ? P_EDIT : !strcmp(argv[2], "ring") ? P_RING :
			!strcmp(argv[2], "settings") ? P_SETTINGS : !strcmp(argv[2], "pad") ? P_PAD :
			!strcmp(argv[2], "world") ? P_WORLD : !strcmp(argv[2], "city") ? P_CITY : P_ALARMS;
		if (page == P_CITY) {
			zones_load();
			snprintf(search, sizeof(search), "%s", getenv("ZT_SEARCH") ?: "san");
			search_focus = true;
			search_run();
		}
		if (page == P_PAD) {
			edit.hh = 7;
			snprintf(pad_digits, sizeof(pad_digits), "64");
		}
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
