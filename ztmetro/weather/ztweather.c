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
enum { P_MAIN };
enum { ACT_NONE, ACT_REFRESH };

static char path[PATH_MAX];
static time_t loaded_mtime, updated;
static char place[96], unit[4];
static double now_temp;
static int now_code = -1;
static struct { int y, m, d, code, rain; double high, low; } days[MAX_DAYS];
static int n_days;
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
	n_days = 0;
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
					&days[n_days].rain) == 7)
			n_days++;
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

static double render(cairo_t *cr, int page) {
	(void)page;
	load();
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
		struct tm day = { .tm_year = days[i].y - 1900, .tm_mon = days[i].m - 1, .tm_mday = days[i].d, .tm_hour = 12 };
		mktime(&day);
		char name[32], detail[96], rain[24] = "";
		if (i == 0) snprintf(name, sizeof(name), "Today");
		else if (i == 1) snprintf(name, sizeof(name), "Tomorrow");
		else strftime(name, sizeof(name), "%A", &day);
		if (days[i].rain >= 10) snprintf(rain, sizeof(rain), "  ·  %d%% rain", days[i].rain);
		snprintf(detail, sizeof(detail), "%s  ·  %d° / %d°%s", condition(days[i].code),
			(int)lround(days[i].high), (int)lround(days[i].low), rain);
		y = zmc_entry(cr, y, name, detail, ACT_NONE, i);
	}
	y += 16;
	y = zmc_button(cr, MARGIN, y, 160, "refresh", ACT_REFRESH, 0);
	return y + 24;
}

static void activate(int action, int arg) {
	(void)arg;
	if (action == ACT_REFRESH) refresh();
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
	.render = render, .activate = activate,
};

int main(int argc, char **argv) {
	const char *home = getenv("HOME") ?: "";
	snprintf(path, sizeof(path), "%s/.cache/ztweather/forecast", home);
	load();
	if (argc == 3 && !strcmp(argv[1], "--render")) return zmc_render_png(&app, P_MAIN, 712, argv[2]);
	if (now_code < 0 || time(NULL) - updated > 3600) refresh();
	zmc_every(5000, tick);
	return zmc_run(&app, P_MAIN);
}
