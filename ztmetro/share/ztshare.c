// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Share: where a file can go, as Windows Phone's share list has it, one row
 * an app. ztOS's own first (Messaging, for a picture), then every Android app
 * that takes the file's type, by its name and icon in the app list; tapped,
 * the file goes straight to that app and this closes.
 *
 * The Android apps come from `ztos-android targets FILE`, which asks Android
 * (waking it for the question if it is asleep). With Android not running,
 * one row starts it and lets Android ask which app instead.
 *
 *   ztshare FILE               the list
 *   ztshare --render FILE PNG  the page as a PNG, for checking it (Android's
 *                              rows as they are now)
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"

#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MARGIN ZMC_MARGIN
#define ICON 48
#define MAX_TARGETS 32
enum { ACT_NONE, ACT_MESSAGING, ACT_ANDROID, ACT_ANDROID_ASK };

static char file[PATH_MAX];
static const char *file_name;
static bool picture;		/* Messaging can send it */
static cairo_surface_t *messaging_icon;

static struct target {
	char package[128], name[96], icon_path[PATH_MAX];
	cairo_surface_t *icon;
	bool icon_tried;
} targets[MAX_TARGETS];
static int n_targets;
/* the question to Android: running, then its answer (0 the apps, 3 Android
 * not up, 4 none takes the type) */
static enum { ANDROID_ASKING, ANDROID_LISTED, ANDROID_DOWN, ANDROID_NONE } android = ANDROID_ASKING;
static pid_t asker = -1;
static int asker_fd = -1;
static char answer[8192];
static size_t answer_len;

static cairo_surface_t *from_pixbuf(GdkPixbuf *pb) {
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	int n = gdk_pixbuf_get_n_channels(pb), stride = gdk_pixbuf_get_rowstride(pb);
	bool alpha = gdk_pixbuf_get_has_alpha(pb);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	cairo_surface_flush(s);
	const guchar *src = gdk_pixbuf_read_pixels(pb);
	unsigned char *dst = cairo_image_surface_get_data(s);
	int dstride = cairo_image_surface_get_stride(s);
	for (int y = 0; y < h; y++) {
		const guchar *p = src + (size_t)y * stride;
		uint32_t *q = (uint32_t *)(dst + (size_t)y * dstride);
		for (int x = 0; x < w; x++, p += n) {
			uint32_t a = alpha ? p[3] : 255;
			q[x] = a << 24 | (p[0] * a / 255) << 16 | (p[1] * a / 255) << 8 | (p[2] * a / 255);
		}
	}
	cairo_surface_mark_dirty(s);
	return s;
}

static cairo_surface_t *icon_load(const char *path) {
	if (!path[0] || access(path, R_OK) != 0) return NULL;
	int px = (int)(ICON * (zmc.scale > 0 ? zmc.scale : 1) + 0.5);
	GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(path, px, px, TRUE, NULL);
	if (!pb) return NULL;
	cairo_surface_t *s = from_pixbuf(pb);
	g_object_unref(pb);
	return s;
}

static void icon_draw(cairo_t *cr, cairo_surface_t *s, double x, double y, bool tile) {
	if (tile) {
		/* ztOS's own: its glyph on the accent, as on Start */
		zmc_accent(cr);
		cairo_rectangle(cr, x, y, ICON, ICON);
		cairo_fill(cr);
	}
	if (!s) {
		if (!tile) {
			cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
			cairo_rectangle(cr, x, y, ICON, ICON);
			cairo_fill(cr);
		}
		return;
	}
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	double inset = tile ? 8 : 0, side = ICON - 2 * inset;
	double k = side / (w > h ? w : h);
	cairo_save(cr);
	cairo_translate(cr, x + inset + (side - w * k) / 2, y + inset + (side - h * k) / 2);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* A row: the icon, the app's name, a line under it; tapped: action, arg. */
static double row(cairo_t *cr, double y, cairo_surface_t *icon, bool tile, const char *name,
		const char *detail, int action, int arg) {
	double w = zmc.width - 2 * MARGIN - ICON - 14;
	icon_draw(cr, icon, MARGIN, y + 4, tile);
	zmc_fg(cr);
	zmc_text_line(cr, name, FONT_SEMILIGHT, 22, MARGIN + ICON + 14, detail[0] ? y : y + 10, w);
	if (detail[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text_line(cr, detail, FONT_REGULAR, 13, MARGIN + ICON + 14, y + 30, w);
	}
	if (action) zmc_add_hit(0, y - 2, zmc.width, ICON + 12, action, arg);
	return y + ICON + 16;
}

static double render(cairo_t *cr, int page) {
	(void)page;
	double y = zmc_header(cr, "share");
	double w = zmc.width - 2 * MARGIN;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text_line(cr, file_name, FONT_REGULAR, 15, MARGIN, y, w);
	y += 36;
	bool any = false;
	if (picture) {
		static bool tried;	/* (here: at the screen's scale) */
		if (!tried) {
			tried = true;
			const char *icons[] = { "/usr/local/share/icons/hicolor/scalable/apps/ztmessages.svg",
				"/usr/share/icons/hicolor/scalable/apps/ztmessages.svg" };
			for (int i = 0; i < 2 && !messaging_icon; i++) messaging_icon = icon_load(icons[i]);
		}
		y = row(cr, y, messaging_icon, true, "Messaging", "as a picture message", ACT_MESSAGING, 0);
		any = true;
	}
	switch (android) {
	case ANDROID_ASKING:
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text_line(cr, "Asking Android which of its apps take this...", FONT_REGULAR, 15, MARGIN, y + 6, w);
		y += 40;
		any = true;
		break;
	case ANDROID_LISTED:
		for (int i = 0; i < n_targets; i++) {
			struct target *t = &targets[i];
			if (!t->icon_tried) {
				t->icon_tried = true;
				t->icon = icon_load(t->icon_path);
			}
			y = row(cr, y, t->icon, false, t->name, "Android app", ACT_ANDROID, i);
		}
		any = true;
		break;
	case ANDROID_DOWN:
		y = row(cr, y, NULL, false, "Android app", "starts Android, then it asks which app",
			ACT_ANDROID_ASK, 0);
		any = true;
		break;
	case ANDROID_NONE:
		break;
	}
	if (!any) {
		zmc_fg(cr);
		y += zmc_text(cr, "Nothing on this phone takes this kind of file yet.", FONT_REGULAR, 16, MARGIN, y, w);
	}
	return y + 24;
}

/* (forked twice: nobody here waits for it, and it outlives this) */
static void run_detached(char *const argv[]) {
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			setsid();
			int null = open("/dev/null", O_RDWR | O_CLOEXEC);
			if (null >= 0) { dup2(null, STDIN_FILENO); dup2(null, STDOUT_FILENO); dup2(null, STDERR_FILENO); }
			execvp(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
}

static void activate(int action, int arg) {
	if (action == ACT_MESSAGING) {
		char *const argv[] = { "ztmessages", "--attach", file, NULL };
		run_detached(argv);
	} else if (action == ACT_ANDROID && arg >= 0 && arg < n_targets) {
		char *const argv[] = { "ztos-android", "share", file, "--to", targets[arg].package, NULL };
		run_detached(argv);
	} else if (action == ACT_ANDROID_ASK) {
		char *const argv[] = { "ztos-android", "share", file, NULL };
		run_detached(argv);
	} else {
		return;
	}
	zmc_quit();
}

static void answer_parse(int status) {
	if (status == 3) { android = ANDROID_DOWN; return; }
	if (status != 0) { android = ANDROID_NONE; return; }
	answer[answer_len] = 0;
	n_targets = 0;
	for (char *line = strtok(answer, "\n"); line && n_targets < MAX_TARGETS; line = strtok(NULL, "\n")) {
		char *name = strchr(line, '\t');
		if (!name) continue;
		*name++ = 0;
		char *icon = strchr(name, '\t');
		if (icon) *icon++ = 0;
		struct target *t = &targets[n_targets++];
		snprintf(t->package, sizeof(t->package), "%s", line);
		snprintf(t->name, sizeof(t->name), "%s", name[0] ? name : line);
		snprintf(t->icon_path, sizeof(t->icon_path), "%s", icon ? icon : "");
	}
	android = n_targets ? ANDROID_LISTED : ANDROID_NONE;
}

static void asker_ready(int fd, void *data) {
	(void)data;
	ssize_t n = read(fd, answer + answer_len, sizeof(answer) - 1 - answer_len);
	if (n > 0) {
		answer_len += (size_t)n;
		if (answer_len < sizeof(answer) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	close(fd);
	asker_fd = -1;
	int status = 0;
	if (asker > 0 && waitpid(asker, &status, 0) == asker) {
		status = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
	} else {
		status = 1;
	}
	asker = -1;
	answer_parse(status);
	zmc_turn(1);
	zmc_redraw();
}

static void ask_android(void) {
	int p[2];
	if (pipe2(p, O_CLOEXEC) != 0) { android = ANDROID_DOWN; return; }
	asker = fork();
	if (asker == 0) {
		dup2(p[1], STDOUT_FILENO);
		int null = open("/dev/null", O_RDWR);
		if (null >= 0) { dup2(null, STDIN_FILENO); dup2(null, STDERR_FILENO); }
		execlp("ztos-android", "ztos-android", "targets", file, (char *)NULL);
		_exit(3);
	}
	close(p[1]);
	if (asker < 0) { close(p[0]); android = ANDROID_DOWN; return; }
	asker_fd = p[0];
	zmc_watch_fd(asker_fd, asker_ready, NULL);
}

/* What Messaging can send as a picture message */
static bool is_picture(const char *name) {
	const char *dot = strrchr(name, '.');
	if (!dot) return false;
	static const char *const kinds[] = { ".jpg", ".jpeg", ".png", ".gif", ".webp", ".bmp" };
	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
		if (!strcasecmp(dot, kinds[i])) return true;
	return false;
}

static const struct zmc_app app = {
	.app_id = "ztshare", .title = "Share", .caps = "SHARE",
	.render = render, .activate = activate,
};

int main(int argc, char **argv) {
	bool render_only = argc == 4 && !strcmp(argv[1], "--render");
	const char *arg = render_only ? argv[2] : argc == 2 ? argv[1] : NULL;
	if (!arg || arg[0] == '-') {
		fprintf(stderr, "usage: ztshare FILE | ztshare --render FILE PNG\n");
		return 2;
	}
	struct stat st;
	if (!realpath(arg, file) || stat(file, &st) != 0 || !S_ISREG(st.st_mode)) {
		fprintf(stderr, "ztshare: not a file: %s\n", arg);
		return 1;
	}
	file_name = strrchr(file, '/') ? strrchr(file, '/') + 1 : file;
	picture = is_picture(file_name);
	signal(SIGPIPE, SIG_IGN);
	ask_android();
	if (render_only) {
		/* the answer first: the page as it settles */
		while (asker_fd >= 0) {
			ssize_t n = read(asker_fd, answer + answer_len, sizeof(answer) - 1 - answer_len);
			if (n <= 0) break;
			answer_len += (size_t)n;
		}
		int status = 1;
		zmc_watch_fd(asker_fd, NULL, NULL);
		close(asker_fd);
		asker_fd = -1;
		if (waitpid(asker, &status, 0) == asker) status = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
		answer_parse(status);
		return zmc_render_png(&app, 0, 900, argv[3]);
	}
	return zmc_run(&app, 0);
}
