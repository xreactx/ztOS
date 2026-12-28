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
 * WhatsApp (the store's zrn-whatsapp) takes anything: a picture as a photo,
 * everything else as a document. Its row turns to a page of the chats, asked
 * of its engine over the engine's own socket; a chat tapped, the engine is
 * given the file and WhatsApp opens on that chat, as its notifications do.
 *
 *   ztshare FILE               the list
 *   ztshare --render FILE PNG  the page as a PNG, for checking it (Android's
 *                              rows as they are now)
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "../store/json.h"

#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define MARGIN ZMC_MARGIN
#define ICON 48
#define MAX_TARGETS 32
enum { ACT_NONE, ACT_MESSAGING, ACT_ANDROID, ACT_ANDROID_ASK, ACT_WHATSAPP, ACT_WA_CHAT };
enum { P_LIST, P_WHATSAPP };
#define MAX_CHATS 40

static char file[PATH_MAX];
static const char *file_name;
static bool picture;		/* Messaging can send it */
static bool picture_photo;	/* WhatsApp sends it as a photo (else a document) */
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

/* WhatsApp: the command its tile runs, its icon, and the chats it gave */
static char wa_exec[2 * PATH_MAX], wa_icon_path[PATH_MAX], wa_error[200];
static cairo_surface_t *wa_icon;
static struct wa_chat {
	char id[128], name[96], last[160];
} wa_chats[MAX_CHATS];
static int n_wa_chats;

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

static double render_whatsapp(cairo_t *cr) {
	double y = zmc_header(cr, "whatsapp");
	double w = zmc.width - 2 * MARGIN;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text_line(cr, file_name, FONT_REGULAR, 15, MARGIN, y, w);
	y += 36;
	if (wa_error[0]) {
		zmc_fg(cr);
		y += zmc_text(cr, wa_error, FONT_REGULAR, 16, MARGIN, y, w) + 12;
	}
	for (int i = 0; i < n_wa_chats; i++)
		y = zmc_entry(cr, y, wa_chats[i].name, wa_chats[i].last, ACT_WA_CHAT, i);
	return y + 24;
}

static double render(cairo_t *cr, int page) {
	if (page == P_WHATSAPP) return render_whatsapp(cr);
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
	if (wa_exec[0]) {
		static bool tried;
		if (!tried) { tried = true; wa_icon = icon_load(wa_icon_path); }
		y = row(cr, y, wa_icon, false, "WhatsApp", picture_photo ? "to a chat, as a photo" : "to a chat, as a document",
			ACT_WHATSAPP, 0);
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

/* ---- WhatsApp -------------------------------------------------------------- */

/* Its desktop entry, from the store: the command its tile runs */
static void wa_find(void) {
	const char *home = getenv("HOME");
	const char *data = getenv("XDG_DATA_HOME");
	char path[PATH_MAX];
	if (data && data[0]) snprintf(path, sizeof(path), "%s/applications/zrn-whatsapp.desktop", data);
	else snprintf(path, sizeof(path), "%s/.local/share/applications/zrn-whatsapp.desktop", home ? home : "");
	FILE *f = fopen(path, "r");
	if (!f) return;
	char line[sizeof(wa_exec)];
	while (fgets(line, sizeof(line), f)) {
		if (strncmp(line, "Exec=", 5)) continue;
		line[strcspn(line, "\r\n")] = 0;
		/* (no field codes: the shell runs it as it is) */
		char *code = strstr(line + 5, " %");
		if (code) *code = 0;
		snprintf(wa_exec, sizeof(wa_exec), "%s", line + 5);
		break;
	}
	fclose(f);
	if (data && data[0]) snprintf(wa_icon_path, sizeof(wa_icon_path), "%s/icons/hicolor/scalable/apps/zrn-whatsapp.svg", data);
	else snprintf(wa_icon_path, sizeof(wa_icon_path), "%s/.local/share/icons/hicolor/scalable/apps/zrn-whatsapp.svg", home ? home : "");
}

static void run_path(char *out, size_t size, const char *name) {
	const char *run = getenv("XDG_RUNTIME_DIR");
	snprintf(out, size, "%s/%s", run && run[0] ? run : "/tmp", name);
}

/* s as a JSON string, quotes and all */
static void json_quote(char *out, size_t size, const char *s) {
	size_t o = 0;
	if (size < 3) { if (size) out[0] = 0; return; }
	out[o++] = '"';
	for (; *s && o + 7 < size; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') { out[o++] = '\\'; out[o++] = (char)c; }
		else if (c < 0x20) o += (size_t)snprintf(out + o, size - o, "\\u%04x", c);
		else out[o++] = (char)c;
	}
	out[o++] = '"';
	out[o] = 0;
}

/* One question to the engine (newline-delimited JSON over its socket):
 * its whole answer, or NULL with why in wa_error. The events it sends to
 * every client (hello, connection, pairing...) are passed over. */
static struct json *wa_ask(const char *request, int id) {
	static const char *const down = "WhatsApp's engine isn't running. Open WhatsApp, then try again.";
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	run_path(sa.sun_path, sizeof(sa.sun_path), "ztwhatsapp.sock");
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) { snprintf(wa_error, sizeof(wa_error), "%s", down); return NULL; }
	struct timeval tv = { .tv_sec = 6 };
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
		close(fd);
		snprintf(wa_error, sizeof(wa_error), "%s", down);
		return NULL;
	}
	size_t len = strlen(request);
	if (write(fd, request, len) != (ssize_t)len || write(fd, "\n", 1) != 1) {
		close(fd);
		snprintf(wa_error, sizeof(wa_error), "%s", down);
		return NULL;
	}
	size_t cap = 1 << 16, have = 0;
	char *buf = malloc(cap);
	struct json *got = NULL;
	while (buf && !got) {
		if (have + 4096 > cap) {
			if (cap >= (8u << 20)) break;	/* (the engine's lines are 4 MiB at most) */
			char *more = realloc(buf, cap *= 2);
			if (!more) break;
			buf = more;
		}
		ssize_t n = read(fd, buf + have, cap - have - 1);
		if (n <= 0) break;
		have += (size_t)n;
		char *nl;
		while (!got && (nl = memchr(buf, '\n', have))) {
			struct json *j = json_parse(buf, (size_t)(nl - buf));
			size_t used = (size_t)(nl - buf) + 1;
			memmove(buf, nl + 1, have - used);
			have -= used;
			if (j && j->type == J_OBJ && json_get(j, "id") && (int)json_num(j, "id") == id) got = j;
			else if (j) json_free(j);
		}
	}
	free(buf);
	close(fd);
	if (!got) {
		snprintf(wa_error, sizeof(wa_error), "WhatsApp didn't answer. Try again in a moment.");
		return NULL;
	}
	struct json *ok = json_get(got, "ok");
	if (!ok || ok->type != J_BOOL || !ok->num) {
		const char *code = json_str(got, "error");
		if (code && !strcmp(code, "not_paired"))
			snprintf(wa_error, sizeof(wa_error), "WhatsApp isn't linked to your account yet. Open WhatsApp to link it.");
		else if (code && !strcmp(code, "bad_request") && id == 2)
			snprintf(wa_error, sizeof(wa_error), "WhatsApp can't send this file (too big: at most %s).",
				picture_photo ? "16 MB for a photo" : "100 MB");
		else
			snprintf(wa_error, sizeof(wa_error), "WhatsApp said no (%s). Try again.", code ? code : "no reason");
		json_free(got);
		return NULL;
	}
	return got;
}

/* the chats, newest first (pinned ones first), as WhatsApp lists them */
static void wa_list(void) {
	wa_error[0] = 0;
	n_wa_chats = 0;
	struct json *j = wa_ask("{\"id\":1,\"cmd\":\"chats\",\"limit\":40}", 1);
	if (!j) return;
	struct json *r = json_get(j, "result");
	struct json *chats = r ? json_get(r, "chats") : NULL;
	for (int i = 0; chats && chats->type == J_ARR && i < chats->n && n_wa_chats < MAX_CHATS; i++) {
		const struct json *c = chats->items[i];
		const char *id = json_str(c, "id"), *name = json_str(c, "name"), *last = json_str(c, "last_text");
		struct json *archived = json_get(c, "archived");
		if (!id || !id[0] || (archived && archived->type == J_BOOL && archived->num)) continue;
		struct wa_chat *w = &wa_chats[n_wa_chats++];
		snprintf(w->id, sizeof(w->id), "%s", id);
		snprintf(w->name, sizeof(w->name), "%s", name && name[0] ? name : id);
		snprintf(w->last, sizeof(w->last), "%s", last ? last : "");
	}
	json_free(j);
	if (!n_wa_chats) snprintf(wa_error, sizeof(wa_error), "No chats yet. Start one in WhatsApp, then share again.");
}

/* A photo's size and a small JPEG of it, which the other phone shows while
 * the photo itself downloads */
static void wa_photo_fields(char *out, size_t size) {
	out[0] = 0;
	int w = 0, h = 0;
	if (!gdk_pixbuf_get_file_info(file, &w, &h) || w <= 0 || h <= 0) return;
	int o = snprintf(out, size, ",\"width\":%d,\"height\":%d", w, h);
	GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(file, 96, 96, TRUE, NULL);
	if (!pb) return;
	gchar *jpeg = NULL;
	gsize n = 0;
	if (gdk_pixbuf_save_to_buffer(pb, &jpeg, &n, "jpeg", NULL, "quality", "60", NULL) && n) {
		gchar *b64 = g_base64_encode((const guchar *)jpeg, n);
		if (b64 && strlen(b64) + (size_t)o + 20 < size) snprintf(out + o, size - (size_t)o, ",\"thumb_b64\":\"%s\"", b64);
		g_free(b64);
	}
	g_free(jpeg);
	g_object_unref(pb);
}

/* the file to that chat; then WhatsApp on it */
static bool wa_send(const struct wa_chat *c) {
	wa_error[0] = 0;
	static char chat[300], path[2 * PATH_MAX + 8], extra[32768], request[sizeof(chat) + sizeof(path) + sizeof(extra) + 64];
	json_quote(chat, sizeof(chat), c->id);
	json_quote(path, sizeof(path), file);
	if (picture_photo) wa_photo_fields(extra, sizeof(extra));
	else extra[0] = 0;
	snprintf(request, sizeof(request), "{\"id\":2,\"cmd\":\"send_media\",\"chat\":%s,\"kind\":\"%s\",\"path\":%s%s}",
		chat, picture_photo ? "image" : "document", path, extra);
	struct json *j = wa_ask(request, 2);
	if (!j) return false;
	json_free(j);
	/* as its notifications do: the chat in ztwhatsapp.open, then the shell
	 * starts WhatsApp or brings it forward, and it opens that chat */
	char open_path[PATH_MAX], tmp[PATH_MAX + 8];
	run_path(open_path, sizeof(open_path), "ztwhatsapp.open");
	snprintf(tmp, sizeof(tmp), "%s.new", open_path);
	FILE *f = fopen(tmp, "w");
	if (f) {
		fprintf(f, "%s\n", c->id);
		if (fclose(f) == 0) rename(tmp, open_path);
		else unlink(tmp);
	}
	char ctl[PATH_MAX];
	run_path(ctl, sizeof(ctl), "ztmetro.ctl");
	int fd = open(ctl, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		char line[sizeof(wa_exec) + 16];
		int n = snprintf(line, sizeof(line), "launch %s\n", wa_exec);
		if (n > 0 && write(fd, line, (size_t)n) < 0) { /* (the shell busy: the file is sent anyway) */ }
		close(fd);
	}
	return true;
}

static bool back(void) {
	if (zmc.page == P_WHATSAPP) {
		zmc_go(P_LIST, -1);
		return true;
	}
	return false;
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
	if (action == ACT_WHATSAPP) {
		wa_list();
		zmc_go(P_WHATSAPP, 1);
		return;
	}
	if (action == ACT_WA_CHAT) {
		if (arg >= 0 && arg < n_wa_chats && wa_send(&wa_chats[arg])) zmc_quit();
		else zmc_redraw();
		return;
	}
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
	.render = render, .activate = activate, .back = back,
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
	{
		const char *dot = strrchr(file_name, '.');
		picture_photo = dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".png"));
	}
	wa_find();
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
		if (getenv("ZTSHARE_RENDER_WHATSAPP")) {
			wa_list();
			return zmc_render_png(&app, P_WHATSAPP, 900, argv[3]);
		}
		return zmc_render_png(&app, P_LIST, 900, argv[3]);
	}
	return zmc_run(&app, 0);
}
