// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Weather: what ztweatherd last fetched for where the phone is, the weather
 * now, today's high and low, and the week, as its tile has the first of it.
 * It reads ~/.cache/ztweather/forecast (see ztweatherd) and looks again when
 * that changes; "refresh" asks ztweatherd for the weather now (SIGUSR1), and
 * starts it if it is not running.
 *
 *   ztweather                  the weather
 *   ztweather --render FILE    the page as a PNG, for checking it
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MARGIN ZMC_MARGIN
#define MAX_DAYS 8
#define MAX_HOURS 192
enum { P_MAIN, P_DAY };
enum { ACT_NONE, ACT_REFRESH, ACT_DAY };

static char path[PATH_MAX];
static time_t loaded_mtime, updated;
static char place[96], unit[4];
static double now_temp;
static int now_code = -1;
static struct { int y, m, d, code, rain; double high, low; char rise[6], set[6]; int wind; } days[MAX_DAYS];
static int n_days;
/* hour by hour: each hour's date, hour, condition, temperature, chance of rain */
static struct { int y, m, d, h, code, rain; double temp; } hours[MAX_HOURS];
static int n_hours;
static int shown_day;	/* the day the day page is about */
static time_t asked;	/* refresh was tapped then: "getting the weather" until it comes, or a minute */

static const char *condition(int code) {
	switch (code) {
	case 0: return "Clear";
	case 1: return "Mostly clear";
	case 2: return "Partly cloudy";
	case 3: return "Cloudy";
	case 45: case 48: return "Fog";
	case 51: case 53: case 55: return "Drizzle";
	case 56: case 57: return "Freezing drizzle";
	case 61: return "Light rain";
	case 63: return "Rain";
	case 65: return "Heavy rain";
	case 66: case 67: return "Freezing rain";
	case 71: return "Light snow";
	case 73: case 77: return "Snow";
	case 75: return "Heavy snow";
	case 80: case 81: return "Showers";
	case 82: return "Heavy showers";
	case 85: case 86: return "Snow showers";
	case 95: case 96: case 99: return "Thunderstorms";
	default: return "Cloudy";
	}
}

static void load(void) {
	struct stat st;
	if (stat(path, &st) != 0 || st.st_mtime == loaded_mtime) return;
	FILE *f = fopen(path, "r");
	if (!f) return;
	loaded_mtime = st.st_mtime;
	n_days = n_hours = 0;
	place[0] = 0;
	snprintf(unit, sizeof(unit), "F");
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		if (!strncmp(line, "updated=", 8)) updated = (time_t)atoll(line + 8);
		else if (!strncmp(line, "place=", 6)) snprintf(place, sizeof(place), "%s", line + 6);
		else if (!strncmp(line, "unit=", 5)) snprintf(unit, sizeof(unit), "%s", line + 5);
		else if (!strncmp(line, "now=", 4)) now_temp = atof(line + 4);
		else if (!strncmp(line, "code=", 5)) now_code = atoi(line + 5);
		else if (!strncmp(line, "day=", 4) && n_days < MAX_DAYS &&
				sscanf(line + 4, "%d-%d-%d\t%d\t%lf\t%lf\t%d", &days[n_days].y, &days[n_days].m,
					&days[n_days].d, &days[n_days].code, &days[n_days].high, &days[n_days].low,
					&days[n_days].rain) == 7) {
			/* (and, from a newer ztweatherd, sunrise, sunset and the wind) */
			days[n_days].rise[0] = days[n_days].set[0] = 0;
			days[n_days].wind = -1;
			sscanf(line + 4, "%*s\t%*d\t%*f\t%*f\t%*d\t%5s\t%5s\t%d", days[n_days].rise, days[n_days].set,
				&days[n_days].wind);
			n_days++;
		} else if (!strncmp(line, "hour=", 5) && n_hours < MAX_HOURS &&
				sscanf(line + 5, "%d-%d-%dT%d:%*d\t%d\t%lf\t%d", &hours[n_hours].y, &hours[n_hours].m,
					&hours[n_hours].d, &hours[n_hours].h, &hours[n_hours].code, &hours[n_hours].temp,
					&hours[n_hours].rain) == 7)
			n_hours++;
	}
	fclose(f);
	asked = 0;
}

/* ztweatherd: told to fetch now, or started if it is not running */
static void refresh(void) {
	asked = time(NULL);
	if (system("pkill -USR1 -x ztweatherd >/dev/null 2>&1") != 0)
		if (system("setsid -f ztweatherd </dev/null >/dev/null 2>&1") != 0) asked = 0;
}

static void day_name(int i, char *out, size_t n) {
	struct tm day = { .tm_year = days[i].y - 1900, .tm_mon = days[i].m - 1, .tm_mday = days[i].d, .tm_hour = 12 };
	mktime(&day);
	if (i == 0) snprintf(out, n, "Today");
	else if (i == 1) snprintf(out, n, "Tomorrow");
	else strftime(out, n, "%A", &day);
}
/* "06:42" as the phone says a time: "6:42 AM" */
static void clock_text(const char *hhmm, char *out, size_t n) {
	int h, m;
	if (sscanf(hhmm, "%d:%d", &h, &m) != 2) { snprintf(out, n, "-"); return; }
	snprintf(out, n, "%d:%02d %s", (h + 11) % 12 + 1, m, h < 12 ? "AM" : "PM");
}
static void grey(cairo_t *cr, double a) {
	uint32_t c = zmc_fg_color();
	cairo_set_source_rgba(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0, a);
}

/* One day: what it is, its highs and lows, rain, wind, the sun, and its hours
 * (today's from this hour on), a row each. */
static double render_day(cairo_t *cr) {
	int i = shown_day < n_days ? shown_day : 0;
	char name[32], text[128];
	day_name(i, name, sizeof(name));
	for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
	double y = zmc_header(cr, name);
	double w = zmc.width - 2 * MARGIN;
	if (!n_days) return y;
	zmc_fg(cr);
	zmc_text_line(cr, condition(days[i].code), FONT_SEMILIGHT, 26, MARGIN, y, w);
	y += 40;
	snprintf(text, sizeof(text), "%d°", (int)lround(days[i].high));
	zmc_text_line(cr, text, FONT_LIGHT, 56, MARGIN - 2, y - 6, w);
	double hw = zmc_text_width(text, FONT_LIGHT, 56);
	grey(cr, 0.65);
	snprintf(text, sizeof(text), "%d°", (int)lround(days[i].low));
	zmc_text_line(cr, text, FONT_LIGHT, 36, MARGIN + hw + 14, y + 12, w);
	y += 76;
	/* the rest, two to a row */
	char a[4][48], v[4][48];
	int n = 0;
	snprintf(a[n], 48, "rain"); snprintf(v[n++], 48, days[i].rain >= 0 ? "%d%%" : "-", days[i].rain);
	snprintf(a[n], 48, "wind");
	if (days[i].wind >= 0) snprintf(v[n++], 48, "%d %s", days[i].wind, strcmp(unit, "C") ? "mph" : "km/h");
	else snprintf(v[n++], 48, "-");
	snprintf(a[n], 48, "sunrise"); clock_text(days[i].rise, v[n++], 48);
	snprintf(a[n], 48, "sunset"); clock_text(days[i].set, v[n++], 48);
	for (int k = 0; k < n; k++) {
		double x = MARGIN + (k % 2) * (w / 2);
		grey(cr, 0.6);
		zmc_text_line(cr, a[k], FONT_REGULAR, 14, x, y, w / 2 - 8);
		zmc_fg(cr);
		zmc_text_line(cr, v[k], FONT_SEMILIGHT, 20, x, y + 20, w / 2 - 8);
		if (k % 2) y += 58;
	}
	if (n % 2) y += 58;
	y += 10;
	/* hour by hour */
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	int shown = 0;
	bool started = false;
	for (int k = 0; k < n_hours; k++) {
		bool same = hours[k].y == days[i].y && hours[k].m == days[i].m && hours[k].d == days[i].d;
		if (i == 0) {
			/* today: the next 24 hours, from this one, on past midnight */
			if (!started && !(same && hours[k].h >= lt.tm_hour)) continue;
			started = true;
			if (shown >= 24) break;
		} else if (!same) continue;
		if (!shown++) {
			zmc_accent(cr);
			zmc_text_line(cr, "hour by hour", FONT_SEMILIGHT, 22, MARGIN, y, w);
			y += 44;
		}
		char when[16], rain[16] = "";
		if (i == 0 && shown == 1) snprintf(when, sizeof(when), "Now");
		else snprintf(when, sizeof(when), "%d %s", (hours[k].h + 11) % 12 + 1, hours[k].h < 12 ? "AM" : "PM");
		zmc_fg(cr);
		zmc_text_line(cr, when, FONT_SEMILIGHT, 19, MARGIN, y, 76);
		snprintf(text, sizeof(text), "%d°", (int)lround(hours[k].temp));
		zmc_text_line(cr, text, FONT_SEMILIGHT, 19, MARGIN + 84, y, 56);
		if (hours[k].rain >= 10) snprintf(rain, sizeof(rain), "%d%%", hours[k].rain);
		double rw = rain[0] ? zmc_text_width(rain, FONT_REGULAR, 15) : 0;
		grey(cr, 0.65);
		zmc_text_line(cr, condition(hours[k].code), FONT_REGULAR, 15, MARGIN + 146, y + 4, w - 146 - rw - 12);
		if (rain[0]) {
			zmc_accent(cr);
			zmc_text_line(cr, rain, FONT_REGULAR, 15, MARGIN + w - rw, y + 4, rw + 2);
		}
		y += 38;
	}
	return y + 24;
}

static double render(cairo_t *cr, int page) {
	load();
	if (page == P_DAY) return render_day(cr);
	/* the town's name as the title (Metro's lower case), as the tile has it */
	char title[96];
	snprintf(title, sizeof(title), "%s", place[0] ? place : "weather");
	for (char *c = title; *c; c++) *c = (char)tolower((unsigned char)*c);
	double y = zmc_header(cr, title);
	double w = zmc.width - 2 * MARGIN;
	if (now_code < 0) {
		zmc_fg(cr);
		y += zmc_text(cr, asked ? "Getting the weather..." :
			"No weather yet. It comes once the phone is online.", FONT_REGULAR, 16, MARGIN, y, w);
		y += 24;
		y = zmc_button(cr, MARGIN, y, 160, "refresh", ACT_REFRESH, 0);
		return y + 24;
	}
	char text[128];
	zmc_fg(cr);
	snprintf(text, sizeof(text), "%d°", (int)lround(now_temp));
	zmc_text_line(cr, text, FONT_LIGHT, 96, MARGIN - 4, y - 8, w);
	y += 112;
	zmc_text_line(cr, condition(now_code), FONT_SEMILIGHT, 26, MARGIN, y, w);
	y += 36;
	if (n_days) {
		cairo_set_source_rgba(cr, ((zmc_fg_color() >> 16) & 0xff) / 255.0, ((zmc_fg_color() >> 8) & 0xff) / 255.0,
			(zmc_fg_color() & 0xff) / 255.0, 0.65);
		snprintf(text, sizeof(text), "high %d°  low %d°", (int)lround(days[0].high), (int)lround(days[0].low));
		zmc_text_line(cr, text, FONT_REGULAR, 16, MARGIN, y, w);
		y += 26;
	}
	char when[32];
	struct tm tm;
	localtime_r(&updated, &tm);
	strftime(when, sizeof(when), "%-I:%M %p", &tm);
	snprintf(text, sizeof(text), asked ? "getting the weather..." : "updated %s", when);
	cairo_set_source_rgba(cr, ((zmc_fg_color() >> 16) & 0xff) / 255.0, ((zmc_fg_color() >> 8) & 0xff) / 255.0,
		(zmc_fg_color() & 0xff) / 255.0, 0.5);
	zmc_text_line(cr, text, FONT_REGULAR, 13, MARGIN, y, w);
	y += 40;
	zmc_accent(cr);
	zmc_text_line(cr, "this week", FONT_SEMILIGHT, 22, MARGIN, y, w);
	y += 40;
	for (int i = 0; i < n_days; i++) {
		char name[32], detail[96], rain[24] = "";
		day_name(i, name, sizeof(name));
		if (days[i].rain >= 10) snprintf(rain, sizeof(rain), "  ·  %d%% rain", days[i].rain);
		snprintf(detail, sizeof(detail), "%s  ·  %d° / %d°%s", condition(days[i].code),
			(int)lround(days[i].high), (int)lround(days[i].low), rain);
		y = zmc_entry(cr, y, name, detail, ACT_DAY, i);	/* (tapped: its own page) */
	}
	y += 16;
	y = zmc_button(cr, MARGIN, y, 160, "refresh", ACT_REFRESH, 0);
	return y + 24;
}

static void activate(int action, int arg) {
	if (action == ACT_REFRESH) refresh();
	else if (action == ACT_DAY && arg >= 0 && arg < n_days) {
		shown_day = arg;
		zmc_go(P_DAY, 1);
	}
}

static bool back(void) {
	if (zmc.page == P_DAY) {
		zmc_go(P_MAIN, -1);
		return true;
	}
	return false;
}

/* the forecast file changed: what is new shows */
static void tick(void) {
	struct stat st;
	if (stat(path, &st) == 0 && st.st_mtime != loaded_mtime) zmc_redraw();
	else if (asked && time(NULL) - asked > 60) {
		asked = 0;	/* (nothing came: offline) */
		zmc_redraw();
	}
}

static const struct zmc_app app = {
	.app_id = "ztweather", .title = "Weather", .caps = "WEATHER",
	.render = render, .activate = activate, .back = back,
};

int main(int argc, char **argv) {
	const char *home = getenv("HOME") ?: "";
	snprintf(path, sizeof(path), "%s/.cache/ztweather/forecast", home);
	load();
	if (argc == 3 && !strcmp(argv[1], "--render")) return zmc_render_png(&app, P_MAIN, 712, argv[2]);
	if (argc == 4 && !strcmp(argv[1], "--render-day")) {	/* --render-day N FILE */
		shown_day = atoi(argv[2]);
		return zmc_render_png(&app, P_DAY, 1400, argv[3]);
	}
	if (now_code < 0 || time(NULL) - updated > 3600) refresh();
	zmc_every(5000, tick);
	return zmc_run(&app, P_MAIN);
}
