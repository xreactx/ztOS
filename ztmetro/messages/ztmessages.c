// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztmessages: Messaging, for ztMETRO.
 *
 *   messaging	the conversations, the newest first: who, the last line and
 *		when. A round button starts a new one. Hold a conversation
 *		for a menu (delete).
 *   (a name)	one conversation: what they said on the left in the accent
 *		colour, what was sent on the right, the time under each;
 *		a box to type the next into and a round button to send it.
 *   new	a number (or a name from People, offered as it is typed),
 *		the message, send. More than one person makes it a group
 *		text: one picture message (MMS) to them all, "mmse A,B - TEXT",
 *		and a conversation of its own, its "number" the numbers
 *		with commas between them.
 *
 * A picture goes with a message from Photos (its --pick mode): a copy of it
 * small enough for the network is kept in ~/.local/share/ztmetro/mms and the
 * daemon sends it as a picture message ("mmse NUMBER FILE TEXT").
 *
 * Sending goes to the modem daemon ("sms NUMBER TEXT" on its control pipe),
 * which does it and writes what came of it into its log; messages coming in
 * are in the same log (comm.h has both formats). What was sent is kept in
 * ~/.local/share/ztmetro/messages, and conversations deleted here are noted
 * in ~/.local/share/ztmetro/messages.hidden so that the daemon's log, which is
 * not ours to rewrite, does not bring them back.
 *
 *	ztmessages			the conversations
 *	ztmessages NUMBER		that conversation, ready to type
 *	ztmessages --attach PICTURE	a new message with that picture (sharing it)
 *	ztmessages --render PAGE FILE	draw a page into a PNG (threads, thread, draft, new)
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <pthread.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "zrnmetrocore.h"
#include "comm.h"

#define MARGIN ZMC_MARGIN
#define MAX_TEXT 1800	/* UTF-8 bytes; the daemon splits long messages */

enum page { P_THREADS, P_THREAD, P_NEW, P_SELECT };

enum action {
	ACT_OPEN = 1,	/* arg: which conversation */
	ACT_NEW,
	ACT_BOX,	/* arg: 0 the message, 1 the number */
	ACT_SEND,
	ACT_PICK,	/* arg: a person offered on the new page */
	ACT_MENU,
	ACT_MENU_CLOSE,
	ACT_CALL,
	ACT_SELECT, ACT_DELETE, ACT_MORE, ACT_DISCARD,
	ACT_RETRY,	/* arg: a message that was not sent */
	ACT_PICTURE,	/* choose a picture to go with it */
	ACT_UNPICK,	/* the chosen picture out again */
	ACT_UNRECIP,	/* arg: a person off the new message's list */
	ACT_BUBBLE,	/* arg: a message; held, its menu */
	ACT_MSG_MENU,	/* arg: copy, or select text */
	ACT_WORD,	/* arg: a word of the message being selected from */
	ACT_COPY_PART, ACT_SELECT_ALL,
};

enum state { M_IN, M_SENT, M_PENDING, M_FAILED };

struct message {
	enum state state;
	time_t at;
	char number[256];	/* a group: the numbers, with commas */
	char text[8192];
	char picture[256];	/* sent with it, if one was */
	int delivered;		/* how many said it reached them (a picture or group message) */
};

static struct message messages[MAX_MSGS];
static int n_messages;

/* a conversation: everything to and from one number */
struct thread {
	char number[256];
	time_t last;
	int last_message;
};
static struct thread threads[100];
static int n_threads;

static char with[256];		/* the number of the conversation that is open */
static char draft[MAX_TEXT + 8], to[32];
#define MAX_RECIPS 10
static char recips[MAX_RECIPS][32];	/* who a new one goes to, besides what is in the box */
static int n_recips;
static int focus = -1;		/* 0 the message, 1 the number */
static int menu_for = -1;
static int msg_menu = -1;	/* the message whose menu is open */
static char menu_call[48], menu_dial[24];	/* a phone number in it: "call ..." and its digits */
/* "select text": a copy of the message, and its words as byte spans */
#define MAX_WORDS 4096
static char sel_text[8192];
static int sel_words, sel_from = -1, sel_to = -1;
static int word_at[MAX_WORDS], word_end[MAX_WORDS];
static char note[80];
static bool selecting, selected[100], more;
static bool dry_run;
static const char *test_log;
static unsigned footer_revision;
static bool sample;		/* drawing a page into a file: made-up messages */
static double box_h = 44;	/* how tall the message box is, for what is in it */
static char attach[PATH_MAX];	/* the picture chosen to go with the next one */
static char pick_path[PATH_MAX];	/* where Photos writes which one was chosen */
#define PIC_STRIP 72		/* the chosen picture, over the box */
#define PIC_W 200		/* a picture in a bubble, at most */
#define PIC_MAX_H 260
#define PIC_SEND_PX 1280	/* the long side of what is sent */
#define PIC_SEND_BYTES 900000

/* the newest bubble rising into place: drawn apart from the page, on the GPU */
#define RISE_MS 260
static int rise_message = -1;
static uint32_t rise_start;
static cairo_surface_t *rise_surface;
static unsigned rise_revision;
static double rise_x, rise_y, rise_w, rise_h;
static void rise_stop(void);
static void box_measure(void);

/* ---- the messages --------------------------------------------------------- */

static void unescape(char *out, size_t size, const char *in) {
	size_t o = 0;
	for (; *in && o + 1 < size; in++) {
		if (in[0] == '\\' && in[1] == 'n') {
			out[o++] = '\n';
			in++;
		} else if (in[0] == '\\' && in[1] == 't') {
			out[o++] = '\t';
			in++;
		} else if (in[0] == '\\' && in[1] == '\\') {
			out[o++] = '\\';
			in++;
		} else {
			out[o++] = *in;
		}
	}
	out[o] = 0;
}

static int by_time(const void *a, const void *b) {
	const struct message *x = a, *y = b;
	return x->at < y->at ? -1 : x->at > y->at;
}

/* A sender with letters in it (a bank, an operator) is its whole name: "Bank1"
 * and "Shop1" share only a digit. same_number looks at digits alone. */
static bool has_letters(const char *s) {
	for (; *s; s++) {
		if (!isdigit((unsigned char)*s) && !strchr("+ ()-.", *s)) return true;
	}
	return false;
}

static bool is_group(const char *s) {
	return strchr(s, ',') != NULL;
}

/* a group's numbers, at most MAX_RECIPS */
static int group_split(const char *s, char out[][32]) {
	int n = 0;
	while (*s && n < MAX_RECIPS) {
		size_t len = strcspn(s, ",");
		snprintf(out[n], 32, "%.*s", (int)(len < 31 ? len : 31), s);
		if (out[n][0]) n++;
		s += len;
		if (*s == ',') s++;
	}
	return n;
}

/* the same people, in any order */
static bool same_group(const char *a, const char *b) {
	char x[MAX_RECIPS][32], y[MAX_RECIPS][32];
	int nx = group_split(a, x), ny = group_split(b, y);
	if (nx != ny) return false;
	for (int i = 0; i < nx; i++) {
		int j;
		for (j = 0; j < ny && !same_number(x[i], y[j]); j++) {
		}
		if (j == ny) return false;
	}
	return true;
}

static bool same_sender(const char *a, const char *b) {
	if (is_group(a) || is_group(b)) return is_group(a) && is_group(b) && same_group(a, b);
	if (has_letters(a) || has_letters(b)) return !strcasecmp(a, b);
	return same_number(a, b) || !strcmp(a, b);
}

/* messages.hidden (deleted here: nothing older is shown) and messages.read:
 * both are read once, not for every row on every look. */
struct mark { char number[256]; time_t at; };
static struct mark hidden_marks[200], read_marks[200];
static int n_hidden, n_read;

static int marks_load(const char *name, struct mark *marks, int cap) {
	char path[500], line[400];
	int n = 0;
	data_path(path, sizeof(path), name);
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *cursor = line, *number = next_field(&cursor);
		time_t at = (time_t)atol(next_field(&cursor));
		int i;
		for (i = 0; i < n && !same_sender(marks[i].number, number); i++) {
		}
		if (i == n) {
			if (n == cap) continue;
			snprintf(marks[n].number, sizeof(marks[n].number), "%.255s", number);
			marks[n++].at = 0;
		}
		if (at > marks[i].at) marks[i].at = at;
	}
	if (f) fclose(f);
	return n;
}

static void marks_reload(void) {
	n_hidden = marks_load("messages.hidden", hidden_marks, 200);
	n_read = marks_load("messages.read", read_marks, 200);
}

static time_t mark_of(const struct mark *marks, int n, const char *number) {
	for (int i = 0; i < n; i++) {
		if (same_sender(marks[i].number, number)) return marks[i].at;
	}
	return 0;
}

static time_t hidden_before(const char *number) { return mark_of(hidden_marks, n_hidden, number); }
static time_t read_before(const char *number) { return mark_of(read_marks, n_read, number); }

static void mark_read(void) {
	if (!with[0] || sample) return;
	time_t had = read_before(with), latest = had;
	for (int i = 0; i < n_messages; i++) {
		if (same_sender(messages[i].number, with) &&
			messages[i].state == M_IN && messages[i].at > latest) latest = messages[i].at;
	}
	if (latest <= had) return;
	char path[500];
	data_path(path, sizeof(path), "messages.read");
	FILE *f = fopen(path, "a");
	if (f) { fprintf(f, "%s\t%ld\n", with, (long)latest); fclose(f); }
	marks_reload();
}

/* How many lines of a file begin with `dir`, to know how many to pass over. */
static int count_dir(const char *path, const char *dir) {
	char line[16512];
	int n = 0;
	size_t len = strlen(dir);
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		n += !strncmp(line, dir, len) && line[len] == '\t';
	}
	if (f) fclose(f);
	return n;
}

/* The newest MAX_MSGS / 2 sent and the same of what came in: the files only
 * grow, and shifting four megabytes per line once they are long is no way to
 * spend the efficiency cores. */
static void load(void) {
	char path[500], line[16512];
	if (sample) {
		return;
	}
	rise_stop();
	marks_reload();
	n_messages = 0;
	/* what was sent from here */
	data_path(path, sizeof(path), "messages");
	int pass = count_dir(path, "out") - MAX_MSGS / 2;
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *cursor = line;
		struct message *m = &messages[n_messages];
		char *dir = next_field(&cursor);
		if (strcmp(dir, "out") || pass-- > 0) continue;
		m->at = (time_t)atol(next_field(&cursor));
		snprintf(m->number, sizeof(m->number), "%s", next_field(&cursor));
		unescape(m->text, sizeof(m->text), next_field(&cursor));
		snprintf(m->picture, sizeof(m->picture), "%s", next_field(&cursor));
		m->state = M_PENDING;
		m->delivered = 0;
		if (m->number[0]) {
			n_messages++;
		}
	}
	if (f) {
		fclose(f);
	}
	int sent = n_messages;
	/* the modem daemon's log: what came in, and what became of each one sent */
	const char *log = test_log ? test_log : SMS_LOG;
	char in_dir[400];
	data_path(in_dir, sizeof(in_dir), "mms-in/");
	pass = count_dir(log, "in") - MAX_MSGS / 2;
	f = fopen(log, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *cursor = line;
		char *dir = next_field(&cursor);
		time_t at = (time_t)atol(next_field(&cursor));
		char *number = next_field(&cursor), *text = next_field(&cursor);
		if (!strcmp(dir, "in")) {
			if (pass-- > 0) continue;
			struct message *m = &messages[n_messages++];
			m->state = M_IN;
			/* a picture message's picture: the modem daemon saved it in our mms-in */
			char *picture = next_field(&cursor);
			if (picture[0] == '/' && !strncmp(picture, in_dir, strlen(in_dir)) && !strstr(picture, "/../"))
				snprintf(m->picture, sizeof(m->picture), "%s", picture);
			else
				m->picture[0] = 0;
			m->delivered = 0;
			m->at = at;
			snprintf(m->number, sizeof(m->number), "%s", number);
			unescape(m->text, sizeof(m->text), text);
		} else if (!strcmp(dir, "delivered")) {
			/* the newest one sent to them (alone or in a group) before this */
			for (int i = sent - 1; i >= 0; i--) {
				struct message *m = &messages[i];
				char each[MAX_RECIPS][32];
				int n = group_split(m->number, each), k;
				for (k = 0; k < n && !same_number(each[k], number); k++) {
				}
				if (m->at <= at + 2 && k < n) {
					if (m->delivered < n) m->delivered++;
					break;
				}
			}
		} else if (!strcmp(dir, "out")) {
			/* the oldest one to that number still waiting, sent before this */
			for (int i = 0; i < sent; i++) {
				struct message *m = &messages[i];
				if (m->state == M_PENDING && m->at <= at + 2 && same_sender(m->number, number)) {
					m->state = !strcmp(text, "ok") ? M_SENT : M_FAILED;
					break;
				}
			}
		}
	}
	if (f) {
		fclose(f);
	}
	/* one that has waited two minutes with no word was not sent */
	/* Long, queued multipart sends may need longer than that original window. */
	time_t now = time(NULL);
	for (int i = 0; i < sent; i++) {
		if (messages[i].state == M_PENDING && now - messages[i].at > 900) {
			messages[i].state = M_FAILED;
		}
	}
	qsort(messages, (size_t)n_messages, sizeof(messages[0]), by_time);
}

static void group(void) {
	n_threads = 0;
	if (!sample) marks_reload();
	for (int i = 0; i < n_messages; i++) {
		struct message *m = &messages[i];
		int t;
		for (t = 0; t < n_threads && !same_sender(threads[t].number, m->number); t++) {
		}
		if (t == n_threads) {
			if (n_threads == 100) {
				continue;
			}
			snprintf(threads[t].number, sizeof(threads[t].number), "%s", m->number);
			threads[t].last = 0;
			n_threads++;
		}
		if (m->at >= threads[t].last && (sample || m->at > hidden_before(m->number))) {
			threads[t].last = m->at;
			threads[t].last_message = i;
		}
	}
	/* the ones with nothing left to show go; the newest first */
	int kept = 0;
	for (int t = 0; t < n_threads; t++) {
		if (threads[t].last) {
			threads[kept++] = threads[t];
		}
	}
	n_threads = kept;
	for (int a = 0; a < n_threads; a++) {
		for (int b = a + 1; b < n_threads; b++) {
			if (threads[b].last > threads[a].last) {
				struct thread swap = threads[a];
				threads[a] = threads[b];
				threads[b] = swap;
			}
		}
	}
}

/* who a conversation is with: a group's names, with commas */
static const char *thread_name(const char *number) {
	if (!is_group(number)) return name_of(number);
	static char out[400];
	char each[MAX_RECIPS][32];
	int n = group_split(number, each);
	out[0] = 0;
	for (int i = 0; i < n; i++) {
		size_t len = strlen(out);
		snprintf(out + len, sizeof(out) - len, "%s%s", i ? ", " : "", name_of(each[i]));
	}
	return out;
}

static bool in_thread(const struct message *m, const char *number) {
	return same_sender(m->number, number);
}

/* ---- pictures ------------------------------------------------------------- */

/* Pictures in bubbles, decoded at the size they show: the last few kept. */
struct pic {
	char path[256];
	int w, h;		/* the file's own size; 0 not looked at, -1 not a picture */
	int sw;			/* the surface's width, pixels */
	cairo_surface_t *s;
	unsigned used;
};
#define PICS 12
static struct pic pics[PICS];
static unsigned pic_clock;
static pthread_mutex_t pic_lock = PTHREAD_MUTEX_INITIALIZER;

static cairo_surface_t *from_pixbuf(GdkPixbuf *pb) {
	int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb);
	int n = gdk_pixbuf_get_n_channels(pb), stride = gdk_pixbuf_get_rowstride(pb);
	bool alpha = gdk_pixbuf_get_has_alpha(pb);
	cairo_surface_t *s = cairo_image_surface_create(alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24, w, h);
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
			uint32_t r = p[0] * a / 255, g = p[1] * a / 255, b = p[2] * a / 255;
			q[x] = a << 24 | r << 16 | g << 8 | b;
		}
	}
	cairo_surface_mark_dirty(s);
	return s;
}

/* (with pic_lock held) */
static struct pic *pic_find(const char *path) {
	struct pic *oldest = &pics[0];
	for (int i = 0; i < PICS; i++) {
		if (!strcmp(pics[i].path, path)) { pics[i].used = ++pic_clock; return &pics[i]; }
		if (pics[i].used < oldest->used) oldest = &pics[i];
	}
	if (oldest->s) cairo_surface_destroy(oldest->s);
	memset(oldest, 0, sizeof(*oldest));
	snprintf(oldest->path, sizeof(oldest->path), "%s", path);
	if (!gdk_pixbuf_get_file_info(path, &oldest->w, &oldest->h) || oldest->w <= 0 || oldest->h <= 0) {
		oldest->w = oldest->h = -1;
	}
	oldest->used = ++pic_clock;
	return oldest;
}

/* How big a picture shows, at most `most` across; false if it cannot. */
static bool pic_size(const char *path, double most, double max_h, double *w, double *h) {
	if (!path[0]) return false;
	pthread_mutex_lock(&pic_lock);
	struct pic *p = pic_find(path);
	bool ok = p->w > 0;
	if (ok) {
		double k = fmin(1.0, fmin(most / p->w, max_h / p->h));
		*w = fmax(24, p->w * k);
		*h = fmax(24, p->h * k);
	}
	pthread_mutex_unlock(&pic_lock);
	return ok;
}

/* The picture drawn into w x h at (x, y); a grey box if it will not decode. */
static void pic_draw(cairo_t *cr, const char *path, double x, double y, double w, double h) {
	int want = (int)ceil(w * zmc.scale);
	pthread_mutex_lock(&pic_lock);
	struct pic *p = pic_find(path);
	if (p->w > 0 && (!p->s || p->sw != want)) {
		if (p->s) cairo_surface_destroy(p->s);
		p->s = NULL;
		GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(path, want, (int)ceil(h * zmc.scale), TRUE, NULL);
		if (pb) { p->s = from_pixbuf(pb); g_object_unref(pb); }
		p->sw = want;
	}
	cairo_save(cr);
	cairo_rectangle(cr, x, y, w, h);
	if (p->s) {
		cairo_clip(cr);
		cairo_translate(cr, x, y);
		cairo_scale(cr, w / cairo_image_surface_get_width(p->s), h / cairo_image_surface_get_height(p->s));
		cairo_set_source_surface(cr, p->s, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
		cairo_paint(cr);
	} else {
		cairo_set_source_rgb(cr, 0.4, 0.4, 0.4);
		cairo_fill(cr);
	}
	cairo_restore(cr);
	pthread_mutex_unlock(&pic_lock);
}

/* A copy of the chosen picture small enough to send, upright, into
 * ~/.local/share/ztmetro/mms; its path in out. */
static bool pic_for_sending(const char *from, char *out, size_t size) {
	char dir[400];
	data_path(dir, sizeof(dir), "mms");
	mkdir(dir, 0700);
	GdkPixbuf *pb = NULL;
	for (int px = PIC_SEND_PX, quality = 82; px >= 480; px = px * 3 / 4, quality -= 6) {
		GdkPixbuf *raw = gdk_pixbuf_new_from_file_at_scale(from, px, px, TRUE, NULL);
		if (!raw) return false;
		pb = gdk_pixbuf_apply_embedded_orientation(raw);
		g_object_unref(raw);
		if (!pb) return false;
		gchar *data = NULL;
		gsize len = 0;
		char q[8];
		snprintf(q, sizeof(q), "%d", quality);
		bool saved = gdk_pixbuf_save_to_buffer(pb, &data, &len, "jpeg", NULL, "quality", q, NULL);
		g_object_unref(pb);
		if (saved && len <= PIC_SEND_BYTES) {
			struct timespec now;
			clock_gettime(CLOCK_REALTIME, &now);
			snprintf(out, size, "%s/%ld%03ld.jpg", dir, (long)now.tv_sec, now.tv_nsec / 1000000);
			FILE *f = fopen(out, "wx");
			bool ok = f && fwrite(data, 1, len, f) == len;
			if (f && fclose(f) != 0) ok = false;
			g_free(data);
			if (!ok) unlink(out);
			return ok;
		}
		g_free(data);
	}
	return false;
}

/* Photos has said which one was chosen (or nothing, for back). */
static void picked(void) {
	FILE *f = fopen(pick_path, "r");
	if (!f) return;
	char line[PATH_MAX];
	if (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		struct stat st;
		if (line[0] == '/' && stat(line, &st) == 0 && S_ISREG(st.st_mode)) {
			snprintf(attach, sizeof(attach), "%s", line);
			note[0] = 0;
		}
	}
	fclose(f);
	unlink(pick_path);
	footer_revision++;
	box_measure();
	if (zmc.page == P_THREAD) zmc_scroll_end();
	zmc_redraw();
}

static void pick_event(int fd, void *data) {
	(void)data;
	char drain[1024];
	while (read(fd, drain, sizeof(drain)) > 0) {
	}
	if (access(pick_path, F_OK) == 0) picked();
}

static void watch_pick(void) {
	const char *run = getenv("XDG_RUNTIME_DIR");
	if (!run) return;
	snprintf(pick_path, sizeof(pick_path), "%s/ztmessages.pick", run);
	unlink(pick_path);
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0) return;
	if (inotify_add_watch(fd, run, IN_MOVED_TO | IN_CLOSE_WRITE) < 0) { close(fd); return; }
	zmc_watch_fd(fd, pick_event, NULL);
}

/* ---- the conversations ---------------------------------------------------- */

static double draw_threads(cairo_t *cr) {
	double y = zmc_header(cr, "threads");
	if (n_threads == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "No messages.", FONT_REGULAR, 14, MARGIN, y,
			zmc.width - 2 * MARGIN) + 20;
		return y;
	}
	double menu_at = -1;
	for (int t = 0; t < n_threads; t++) {
		struct message *m = &messages[threads[t].last_message];
		char when[24], line[120];
		when_text(m->at, when, sizeof(when));
		double when_w = zmc_text_width(when, FONT_REGULAR, 12.5);
		bool unread = m->state == M_IN && m->at > read_before(m->number);
		if (unread) zmc_accent(cr); else zmc_fg(cr);
		const double tile = 56, left = MARGIN + tile + 12;
		const char *name = thread_name(threads[t].number);
		if (selecting) {
			/* the tile makes way for the box that says it is chosen */
			if (selected[t]) zmc_accent(cr); else zmc_fg(cr);
			cairo_set_line_width(cr, 2);
			cairo_rectangle(cr, MARGIN + 14, y + 14, 28, 28);
			if (selected[t]) cairo_fill(cr); else cairo_stroke(cr);
		} else {
			/* who it is: a square with their initial (no photos here yet) */
			char initial[8] = "#";
			if (is_group(threads[t].number)) {
				int people = 1;
				for (const char *c = threads[t].number; *c; c++) people += *c == ',';
				snprintf(initial, sizeof(initial), "%d", people);	/* how many it goes to */
			} else if (has_letters(name)) {
				size_t len = 1;
				while (((unsigned char)name[len] & 0xc0) == 0x80) len++;
				snprintf(initial, sizeof(initial), "%.*s", (int)len, name);
				if (len == 1) initial[0] = (char)toupper((unsigned char)initial[0]);
			}
			zmc_accent(cr);
			cairo_rectangle(cr, MARGIN, y, tile, tile);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			zmc_text_centred(cr, initial, FONT_SEMILIGHT, 26, MARGIN + tile / 2, y + 12);
		}
		cairo_new_path(cr);
		if (unread) zmc_accent(cr); else zmc_fg(cr);
		zmc_text_line(cr, name, unread ? FONT_SEMIBOLD : FONT_SEMILIGHT, 24, left, y - 3, zmc.width - left - MARGIN - when_w - 10);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, when, FONT_REGULAR, 12.5, zmc.width - MARGIN - when_w, y + 8, 0);
		/* its last line, on one line */
		const char *said = m->text[0] || !m->picture[0] ? m->text : "a picture";
		size_t snippet = strlen(said);
		if (snippet > 100) { snippet = 100; while (((unsigned char)said[snippet] & 0xc0) == 0x80) snippet--; }
		snprintf(line, sizeof(line), "%s%.*s", m->state == M_IN ? "" : m->state == M_FAILED ? "not sent: " : "you: ",
			(int)snippet, said);
		for (char *c = line; *c; c++) {
			if (*c == '\n') {
				*c = ' ';
			}
		}
		if (m->state == M_FAILED) {
			zmc_accent(cr);
		} else if (unread) {
			zmc_fg(cr);
		}
		zmc_text_line(cr, line, FONT_REGULAR, 14, left, y + 30, zmc.width - left - MARGIN);
		zmc_add_hit(0, y - 2, zmc.width, 58, ACT_OPEN, t);
		if (t == menu_for) {
			menu_at = y + 56;
		}
		y += 76;
	}
	y += 20;
	if (menu_for >= 0 && menu_at >= 0) {
		static const char *const items[] = { "delete" };
		zmc_menu(cr, menu_at, items, 1, ACT_MENU, ACT_MENU_CLOSE);
	}
	return y + 88;
}

/* ---- one conversation ----------------------------------------------------- */

/* How tall `text` comes out, wrapped to `width`: drawn with nothing, for its size. */
static double text_height(cairo_t *cr, const char *text, const char *font, double size, double width) {
	cairo_save(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	double h = zmc_text(cr, text, font, size, 0, -10000, width);
	cairo_restore(cr);
	return h;
}

/* The box grows with what is typed, to four lines; then the end of it shows. */
#define BOX_FONT_SIZE 16
#define BOX_MAX 104
static const char *box_text(void) {
	static char shown[MAX_TEXT + 16];
	snprintf(shown, sizeof(shown), "%s%s", draft, focus == 0 ? "|" : "");
	return shown;
}

static void box_measure(void) {
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
	cairo_t *cr = cairo_create(s);
	double h = text_height(cr, box_text(), FONT_REGULAR, BOX_FONT_SIZE, zmc.width - 2 * MARGIN - 20) + 22;
	box_h = draft[0] ? fmin(fmax(h, 44), BOX_MAX) : 44;
	cairo_destroy(cr);
	cairo_surface_destroy(s);
}

/* What the network will charge, as the daemon will split it: seven-bit if
 * every character is in the GSM alphabet, otherwise UTF-16. */
static void sms_size(const char *text, int *used, int *of, int *parts) {
	static const char gsm[] = "\xc2\xa3\xc2\xa5\xc3\xa8\xc3\xa9\xc3\xb9\xc3\xac\xc3\xb2\xc3\x87\xc3\x98\xc3\xb8"
		"\xc3\x85\xc3\xa5\xce\x94\xce\xa6\xce\x93\xce\x9b\xce\xa9\xce\xa0\xce\xa8\xce\xa3\xce\x98\xce\x9e"
		"\xc3\x86\xc3\xa6\xc3\x9f\xc3\x89\xc2\xa4\xc2\xa1\xc3\x84\xc3\x96\xc3\x91\xc3\x9c\xc2\xa7\xc2\xbf"
		"\xc3\xa4\xc3\xb6\xc3\xb1\xc3\xbc\xc3\xa0";
	int seven = 0, wide = 0;
	bool is_gsm = true;
	for (const unsigned char *c = (const unsigned char *)text; *c; ) {
		int len = *c < 0x80 ? 1 : *c < 0xe0 ? 2 : *c < 0xf0 ? 3 : 4;
		if (*c < 0x80) {
			if (strchr("^{}[]~|\\`\t", *c)) is_gsm = false;
		} else if (len != 2) {
			is_gsm = false;
		} else {
			char one[3] = { (char)c[0], (char)c[1], 0 };
			bool found = false;
			for (const char *g = gsm; *g; g += 2) found = found || !strncmp(g, one, 2);
			is_gsm = is_gsm && found;
		}
		seven++;
		wide += len == 4 ? 2 : 1;
		for (int i = 0; i < len && *c; i++) c++;
	}
	int length = is_gsm ? seven : wide, limit = is_gsm ? 160 : 70;
	if (length > limit) {
		limit = is_gsm ? 153 : 67;
		*parts = (length + limit - 1) / limit;
		*used = length - (*parts - 1) * limit;
	} else {
		*parts = 1;
		*used = length;
	}
	*of = limit;
}

static void draw_compose(cairo_t *cr, double y, int page) {
	const double pic_h = attach[0] ? PIC_STRIP : 0;
	const double strip = box_h + 94, box_w = zmc.width - 2 * MARGIN;
	bool dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	/* the strip is the page's own background (black in dots, as it was) */
	if (dots) cairo_set_source_rgb(cr, 0, 0, 0);
	else zmc_bg(cr);
	cairo_rectangle(cr, 0, y, zmc.width, pic_h + strip + (more ? 44 : 0));
	cairo_fill(cr);
	if (attach[0]) {
		/* the picture that goes with it, over the box; a tap takes it out */
		double pw = 0, ph = 0, side = PIC_STRIP - 12;
		if (pic_size(attach, side * 1.6, side, &pw, &ph)) pic_draw(cr, attach, MARGIN, y + 8, pw, ph);
		if (dots) cairo_set_source_rgb(cr, 1, 1, 1); else zmc_fg(cr);
		zmc_text(cr, "picture", FONT_REGULAR, 15, MARGIN + fmax(pw, side) + 12, y + 14, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "tap to take it out", FONT_REGULAR, 12, MARGIN + fmax(pw, side) + 12, y + 36, 0);
		cairo_new_path(cr);
		zmc_add_hit(0, y, zmc.width, pic_h, ACT_UNPICK, 0);
		y += pic_h;
	}
	/* Metro's box is pale with dark text; in dots a pale fill would drown
	 * the text, so there it is an outline */
	cairo_rectangle(cr, MARGIN, y + 8, box_w, box_h);
	if (dots) {
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	} else {
		if (focus == 0) cairo_set_source_rgb(cr, 1, 1, 1);
		else cairo_set_source_rgb(cr, 0.82, 0.82, 0.82);
		cairo_fill(cr);
	}
	cairo_new_path(cr);
	if (dots) cairo_set_source_rgb(cr, draft[0] || focus == 0 ? 1 : 0.6, draft[0] || focus == 0 ? 1 : 0.6, draft[0] || focus == 0 ? 1 : 0.6);
	else if (draft[0] || focus == 0) cairo_set_source_rgb(cr, 0, 0, 0);
	else cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
	if (draft[0] || focus == 0) {
		const char *text = box_text();
		double inner = box_w - 20, whole = text_height(cr, text, FONT_REGULAR, BOX_FONT_SIZE, inner);
		cairo_save(cr);
		cairo_rectangle(cr, MARGIN, y + 8, box_w, box_h);
		cairo_clip(cr);
		zmc_text(cr, text, FONT_REGULAR, BOX_FONT_SIZE, MARGIN + 10,
			y + 8 + 11 - fmax(0, whole + 22 - box_h), inner);
		cairo_restore(cr);
	} else {
		zmc_text_line(cr, "type a text message", FONT_REGULAR, BOX_FONT_SIZE,
			MARGIN + 10, y + 19, box_w - 20);
	}
	zmc_add_hit(MARGIN, y + 8, box_w, box_h, ACT_BOX, 0);
	/* Text leaves a current point. Never stroke it with the button paths. */
	cairo_new_path(cr);
	double row = y + box_h + 18;
	bool ready = draft[0] || attach[0];
	double dim = ready ? 1 : 0.45;
	/* the buttons in the page's ink (white on a light strip was nothing) */
	if (ready && !dots) zmc_fg(cr);
	else cairo_set_source_rgb(cr, dim, dim, dim);
	zmc_round_button(cr, 46, row, "send", "send", ACT_SEND, 0);
	cairo_new_path(cr);
	if (dots) cairo_set_source_rgb(cr, 1, 1, 1);
	else zmc_fg(cr);
	zmc_round_button(cr, 118, row, "picture", "picture", ACT_PICTURE, 0);
	cairo_new_path(cr);
	bool calls = page == P_THREAD && !has_letters(with);
	if (calls) {
		zmc_round_button(cr, 190, row, "call", "call", ACT_CALL, 0);
		cairo_new_path(cr);
	}
	zmc_text(cr, "...", FONT_SEMIBOLD, 24, zmc.width - 40, row + 1, 0);
	if (more) {
		if (dots) cairo_set_source_rgb(cr, 1, 1, 1);
		else zmc_fg(cr);
		zmc_text(cr, page == P_THREAD ? "delete conversation" : "discard draft", FONT_REGULAR,
			18, MARGIN, y + strip + 8, zmc.width - 2 * MARGIN);
	}
	double say_x = calls ? 236 : 164, say_w = zmc.width - 54 - say_x;
	if (note[0]) {
		zmc_accent(cr);
		zmc_text(cr, note, FONT_REGULAR, 12, say_x, row + 4, say_w);
	} else if (draft[0]) {
		char count[32];
		int used, of, parts;
		sms_size(draft, &used, &of, &parts);
		if (parts > 1) snprintf(count, sizeof(count), "%d/%d (%d)", used, of, parts);
		else snprintf(count, sizeof(count), "%d/%d", used, of);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, count, FONT_REGULAR, 12, say_x, row + 16, 0);
	}
}

/* The page remains a GPU-scrolled cache; only this small fixed strip changes
 * with the draft. Its touches belong to the strip, never to a row behind it. */
static int footer_height(int page) {
	if (page == P_SELECT) return 0;	/* (its buttons are on the page) */
	return page == P_THREADS ? 76 : (int)box_h + 94 + (more ? 44 : 0) + (attach[0] ? PIC_STRIP : 0);
}

static void draw_footer(cairo_t *cr, int page) {
	if (page != P_THREADS) { draw_compose(cr, 0, page); return; }
	cairo_set_source_rgb(cr, 0.1, 0.1, 0.1);
	cairo_rectangle(cr, 0, 0, zmc.width, 76);	/* a page's render draws it in place */
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_round_button(cr, 62, 8, selecting ? "delete" : "add", selecting ? "delete" : "new",
		selecting ? ACT_DELETE : ACT_NEW, 0);
	zmc_round_button(cr, zmc.width - 62, 8, selecting ? "cancel" : "edit",
		selecting ? "cancel" : "select", ACT_SELECT, 0);
}

static void overlay(int page) {
	static cairo_surface_t *strip;
	static unsigned revision;
	static int width, height;
	int h = footer_height(page);
	/* (a message's menu: the strip goes, so nothing covers the menu) */
	if (page == P_SELECT || msg_menu >= 0) return;
	/* the rising bubble is under the strip, over the page */
	if (rise_message >= 0 && rise_surface && rise_start) {
		double t = fmin(1, (zmc_now_ms() - rise_start) / (double)RISE_MS);
		double e = 1 - (1 - t) * (1 - t) * (1 - t), top = rise_y - zmc.scroll + (1 - e) * 36;
		double corners[4][3] = {{rise_x, top, 0}, {rise_x + rise_w, top, 0},
			{rise_x, top + rise_h, 0}, {rise_x + rise_w, top + rise_h, 0}};
		zmc_gpu_quad(rise_surface, rise_revision, corners, e);
	}
	if (!strip || width != zmc.width || height != h || revision != footer_revision) {
		if (strip) cairo_surface_destroy(strip);
		width = zmc.width; height = h; revision = footer_revision;
		strip = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width * 2, h * 2);
		cairo_t *cr = cairo_create(strip);
		cairo_scale(cr, 2, 2);
		int hits = zmc.n_hits;
		draw_footer(cr, page);
		zmc.n_hits = hits;
		cairo_destroy(cr);
	}
	double top = zmc.height - h;
	double corners[4][3] = {{0, top, 0}, {zmc.width, top, 0},
		{0, zmc.height, 0}, {zmc.width, zmc.height, 0}};
	zmc_gpu_quad(strip, revision + 1, corners, 1);
	if (page != P_THREADS && focus == 0) zmc_osk_box(zmc.height);
}

/* The bubble that rises is drawn here too, once, into its own surface. */
static void bubble(cairo_t *cr, const struct message *m, double x, double y, double w, double h,
		const char *stamp, bool stamp_on_right) {
	const double pad = 10;
	bool in = m->state == M_IN, dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	/* theirs in the accent colour with its tail at the top left; ours
	 * darker, the tail at the bottom right. Filled dots would drown the
	 * text: in that style a bubble is its outline, theirs the accent's */
	if (in || dots) {
		if (in) zmc_accent(cr); else cairo_set_source_rgb(cr, 1, 1, 1);
	} else {
		zmc_set_rgb(cr, ((zmc.accent & 0xfefefe) >> 1));
	}
	cairo_new_path(cr);
	if (in) {
		cairo_move_to(cr, x, y + 8);
		cairo_line_to(cr, x, y);
		cairo_line_to(cr, x + 12, y + 8);
	} else {
		cairo_move_to(cr, x + w, y + 8 + h);
		cairo_line_to(cr, x + w, y + 16 + h);
		cairo_line_to(cr, x + w - 12, y + 8 + h);
	}
	cairo_close_path(cr);
	cairo_fill(cr);
	cairo_rectangle(cr, x, y + 8, w, h);
	if (dots) {
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	} else {
		cairo_fill(cr);
	}
	cairo_new_path(cr);
	double pw, ph, used = 0;
	if (pic_size(m->picture, PIC_W, PIC_MAX_H, &pw, &ph)) {
		pic_draw(cr, m->picture, x + pad, y + 8 + pad, pw, ph);
		used = ph + (m->text[0] ? 8 : 0);
	}
	cairo_set_source_rgb(cr, 1, 1, 1);
	if (m->text[0] || !used) used += zmc_text(cr, m->text, FONT_REGULAR, 15, x + pad, y + 8 + pad + used, w - 2 * pad);
	cairo_new_path(cr);
	/* when, and what became of it, in the foot of the bubble */
	double sw = zmc_text_width(stamp, FONT_REGULAR, 11.5);
	if (m->state == M_FAILED && dots) zmc_accent(cr);
	else if (m->state == M_FAILED) cairo_set_source_rgb(cr, 1, 1, 1);
	else cairo_set_source_rgb(cr, 0.82, 0.82, 0.82);
	zmc_text(cr, stamp, FONT_REGULAR, 11.5, stamp_on_right ? x + w - pad - sw : x + pad, y + 8 + pad + used + 3, 0);
}

/* How big a message's bubble comes out, and the line in its foot. */
static void bubble_size(cairo_t *cr, const struct message *m, char *stamp, size_t size, double *w_out, double *h_out) {
	const double most = zmc.width * 0.78, pad = 10;
	char at[24], got[40] = "";
	when_text(m->at, at, sizeof(at));
	if (m->delivered && is_group(m->number)) {
		int people = 1;
		for (const char *c = m->number; *c; c++) people += *c == ',';
		snprintf(got, sizeof(got), "  delivered to %d of %d", m->delivered, people);
	} else if (m->delivered) {
		snprintf(got, sizeof(got), "  delivered");
	}
	snprintf(stamp, size, "%s%s", at, m->state == M_PENDING ? "  sending..." :
		m->state == M_FAILED ? "  not sent, tap to try again" : got);
	/* as wide as it needs, up to most of the screen */
	double w = most, stamp_w = zmc_text_width(stamp, FONT_REGULAR, 11.5) + 2 * pad;
	if (!strchr(m->text, '\n')) {
		double one = zmc_text_width(m->text, FONT_REGULAR, 15) + 2 * pad + 2;
		if (one < most) w = fmax(one, fmax(stamp_w, 64));
	}
	double pw, ph;
	bool pic = pic_size(m->picture, PIC_W, PIC_MAX_H, &pw, &ph);
	if (pic && !m->text[0]) w = fmax(pw + 2 * pad, stamp_w);
	else if (pic) w = fmax(w, pw + 2 * pad);
	w = fmin(fmax(w, stamp_w), zmc.width - 2 * MARGIN);
	*w_out = w;
	*h_out = (m->text[0] || !pic ? text_height(cr, m->text, FONT_REGULAR, 15, w - 2 * pad) : 0) + 2 * pad + 17 +
		(pic ? ph + (m->text[0] ? 8 : 0) : 0);
}

static double draw_thread(cairo_t *cr) {
	const char *name = thread_name(with);
	double y = zmc_header(cr, "");
	zmc_fg(cr);
	/* (in the header: under the caps line, which is higher in landscape) */
	zmc_text_line(cr, name, FONT_SEMILIGHT, 28, MARGIN, zmc_landscape() ? 22 : 46, zmc.width - 2 * MARGIN);
	cairo_new_path(cr);
	time_t since = sample ? 0 : hidden_before(with);
	double menu_at = -1;
	/* A short conversation sits on the box, not under the title: with the
	 * keyboard up the shell lifts the whole window, and the title goes
	 * off the top. Longer ones reach it anyway, so are not measured twice. */
	int shown = 0;
	double total = 0;
	for (int i = 0; i < n_messages && shown <= 12; i++) {
		shown += in_thread(&messages[i], with) && messages[i].at > since;
	}
	if (shown <= 12) {
		for (int i = 0; i < n_messages; i++) {
			if (!in_thread(&messages[i], with) || messages[i].at <= since) continue;
			double w, h;
			char stamp[64];
			bubble_size(cr, &messages[i], stamp, sizeof(stamp), &w, &h);
			total += h + (messages[i].state == M_IN ? 18 : 26);
		}
		y = fmax(y, zmc.height - footer_height(P_THREAD) - total - 4);
	}
	for (int i = 0; i < n_messages; i++) {
		struct message *m = &messages[i];
		if (!in_thread(m, with) || m->at <= since) {
			continue;
		}
		bool in = m->state == M_IN;
		char stamp[64];
		double w, h;
		bubble_size(cr, m, stamp, sizeof(stamp), &w, &h);
		double x = in ? MARGIN : zmc.width - MARGIN - w;
		if (i == rise_message) {
			if (!rise_surface) {
				double sw = w + 2, sh = h + 18;
				rise_surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)ceil(sw * zmc.scale), (int)ceil(sh * zmc.scale));
				cairo_t *b = cairo_create(rise_surface);
				cairo_scale(b, zmc.scale, zmc.scale);
				int hits = zmc.n_hits;
				bubble(b, m, 1, 0, w, h, stamp, !in);
				zmc.n_hits = hits;
				cairo_destroy(b);
				rise_revision++;
				rise_x = x - 1; rise_w = sw; rise_h = sh;
				rise_start = zmc_now_ms();
			}
			rise_y = y;
		} else {
			bubble(cr, m, x, y, w, h, stamp, !in);
		}
		if (!sample) zmc_add_hit(x, y + 8, w, h, m->state == M_FAILED ? ACT_RETRY : ACT_BUBBLE, i);
		if (i == msg_menu) {
			/* under it, or over it where the screen ends first (as tall as
			 * zmc_menu draws it: 50 a row and 16) */
			double menu_h = (menu_dial[0] ? 3 : 2) * 50 + 16;
			menu_at = y + 8 + h + 4;
			if (menu_at + menu_h > zmc.scroll + zmc.height - 8) menu_at = fmax(zmc.scroll + 8, y - menu_h - 4);
		}
		y += h + (in ? 18 : 26);
	}
	if (msg_menu >= 0 && menu_at >= 0) {
		const char *items[] = { "copy", "select text", menu_call };
		zmc_menu(cr, menu_at, items, menu_dial[0] ? 3 : 2, ACT_MSG_MENU, ACT_MENU_CLOSE);
	}
	return y + footer_height(P_THREAD) + 12;
}

/* A bubble that has just come or gone rises into place. */
static void rise_stop(void) {
	bool was = rise_message >= 0;
	rise_message = -1;
	rise_start = 0;
	if (rise_surface) { cairo_surface_destroy(rise_surface); rise_surface = NULL; }
	if (was) { zmc_on_frame(NULL); zmc_redraw(); }
}

static void rise_step(void) {
	/* never left waiting for a page that was not drawn */
	static uint32_t asked;
	if (!rise_start) {
		if (!asked) asked = zmc_now_ms();
		if (zmc_now_ms() - asked > 500) { asked = 0; rise_stop(); }
		return;
	}
	asked = 0;
	if (zmc_now_ms() - rise_start >= RISE_MS) rise_stop();
}

static void rise_begin(int message) {
	if (sample || !zmc.active || zmc.page != P_THREAD || message < 0) {
		zmc_scroll_end();
		return;
	}
	rise_stop();
	rise_message = message;
	zmc_scroll_end();
	zmc_on_frame(rise_step);
}

/* ---- a new one ------------------------------------------------------------ */

static double draw_new(cairo_t *cr) {
	double y = zmc_header(cr, "new");
	/* the people it goes to so far; a tap takes one off */
	for (int i = 0; i < n_recips; i++) {
		const char *name = name_of(recips[i]);
		y = zmc_entry(cr, y, name, strcmp(name, recips[i]) ? recips[i] : "tap to take off", ACT_UNRECIP, i);
	}
	y = zmc_textbox(cr, y, n_recips ? "To: add another, or type the message" : "To: a number, or a name from People",
		to, focus == 1, ACT_BOX, 1);
	if (n_recips) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, n_recips + (to[0] != 0) > 1 ? "A group text: everyone gets it as one picture message."
			: "Add more people to make it a group text.", FONT_REGULAR, 13, MARGIN, y + 4, zmc.width - 2 * MARGIN) + 8;
	}
	/* While the keyboard is up it covers the strip with the picture, so
	 * one shared from another app shows here too, under the To box */
	if (attach[0] && focus == 1) {
		double pw = 0, ph = 0, side = PIC_STRIP - 12;
		if (pic_size(attach, side * 1.6, side, &pw, &ph)) pic_draw(cr, attach, MARGIN, y + 4, pw, ph);
		zmc_fg(cr);
		double tx = MARGIN + (pw > 0 ? pw : side) + 12;
		zmc_text(cr, "picture", FONT_REGULAR, 15, tx, y + 10, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "goes with the message", FONT_REGULAR, 12, tx, y + 32, 0);
		cairo_new_path(cr);
		y += side + 12;
	}
	/* people whose name or number holds what has been typed */
	int offered = 0;
	for (int i = 0; i < n_contacts && to[0] && offered < 4 && focus == 1; i++) {
		struct contact *c = &contacts[i];
		if (!c->mobile[0] || !(strcasestr(c->name, to) || strstr(c->mobile, to))) {
			continue;
		}
		y = zmc_entry(cr, y, c->name, c->mobile, ACT_PICK, i);
		offered++;
	}
	if (sample) {
		box_measure();
		draw_compose(cr, zmc.height - box_h - 94, P_NEW);
	}
	return y + 150;
}

/* ---- copying ---------------------------------------------------------------- */

/* the system clipboard, through wl-clipboard (as Superscan does) */
static void clip_copy(const char *text, size_t len) {
	if (sample || !len) return;
	FILE *f = popen("wl-copy", "w");
	if (f) {
		fwrite(text, 1, len, f);
		pclose(f);
	}
	zmc_haptic("click");
	snprintf(note, sizeof(note), "Copied.");
	footer_revision++;
}

/* What is on the clipboard, as text: lines kept, other control bytes gone. */
static size_t clip_paste(char *out, size_t size) {
	out[0] = 0;
	if (sample) return 0;
	FILE *f = popen("wl-paste --no-newline --type text 2>/dev/null", "r");
	size_t n = 0;
	if (f) {
		n = fread(out, 1, size - 1, f);
		pclose(f);
	}
	out[n] = 0;
	size_t o = 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)out[i];
		if (c == '\r') continue;
		if (c < 0x20 && c != '\n') c = ' ';
		out[o++] = (char)c;
	}
	out[o] = 0;
	/* cut short: not in the middle of a letter */
	if (n == size - 1) {
		while (o && ((unsigned char)out[o - 1] & 0xc0) == 0x80) o--;
		if (o && ((unsigned char)out[o - 1] & 0x80)) o--;
		out[o] = 0;
	}
	return o;
}

/* Held, a box takes what is on the clipboard, on the end of what is in it. */
static void paste_into(int which) {
	char got[MAX_TEXT + 1];
	if (!clip_paste(got, sizeof(got))) {
		snprintf(note, sizeof(note), "Nothing to paste.");
		footer_revision++;
		return;
	}
	char *into = which == 0 ? draft : to;
	size_t room = which == 0 ? MAX_TEXT : sizeof(to) - 1, len = strlen(into);
	if (which == 1) {	/* a number: one line */
		for (char *c = got; *c; c++) if (*c == '\n') *c = ' ';
	}
	size_t add = strlen(got);
	if (len + add > room) {
		add = len < room ? room - len : 0;
		while (add && ((unsigned char)got[add] & 0xc0) == 0x80) add--;	/* (whole letters) */
	}
	memcpy(into + len, got, add);
	into[len + add] = 0;
	zmc_haptic("click");
	focus = which;
	note[0] = 0;
	zmc_keyboard(true);
	box_measure();
	footer_revision++;
	if (zmc.page == P_THREAD) zmc_scroll_end();
	zmc_redraw();
}

/* The first phone number in a message: as written, and its digits (a + in
 * front kept). Ten digits or more, or seven to nine written with a dash,
 * space or bracket in them: a code such as 482913 is not a number to call. */
static bool find_number(const char *text, char *shown, size_t shown_size, char *dial, size_t dial_size) {
	for (const char *p = text; *p; p++) {
		if (!(isdigit((unsigned char)*p) || ((*p == '+' || *p == '(') && isdigit((unsigned char)p[1]))))
			continue;
		if (p > text && (isalnum((unsigned char)p[-1]) || p[-1] == '+')) continue;	/* (inside a word) */
		const char *e = p;
		int digits = 0;
		bool marks = false;
		while (*e && (isdigit((unsigned char)*e) || strchr("+()-. ", *e))) {
			if (isdigit((unsigned char)*e)) digits++;
			else if (*e != '+') marks = true;
			if (*e == '+' && e != p) break;
			e++;
		}
		while (e > p && !isdigit((unsigned char)e[-1])) e--;	/* (not the space or stop after it) */
		digits = 0;
		size_t o = 0;
		for (const char *c = p; c < e; c++) {
			if (isdigit((unsigned char)*c) || (*c == '+' && c == p)) {
				if (o + 1 < dial_size) dial[o++] = *c;
				digits += *c != '+';
			}
		}
		dial[o] = 0;
		if (digits <= 15 && (digits >= 10 || (digits >= 7 && marks)) && !isalnum((unsigned char)*e)) {
			snprintf(shown, shown_size, "%.*s", (int)(e - p), p);
			return true;
		}
		p = e > p ? e - 1 : p;
	}
	return false;
}

/* The message to choose from, cut into words: their byte spans, so what is
 * copied keeps its own spaces and lines. */
static void select_begin(const char *text) {
	snprintf(sel_text, sizeof(sel_text), "%s", text);
	sel_words = 0;
	for (int i = 0; sel_text[i] && sel_words < MAX_WORDS; ) {
		while (sel_text[i] == ' ' || sel_text[i] == '\n' || sel_text[i] == '\t' || sel_text[i] == '\r') i++;
		if (!sel_text[i]) break;
		word_at[sel_words] = i;
		while (sel_text[i] && sel_text[i] != ' ' && sel_text[i] != '\n' && sel_text[i] != '\t' && sel_text[i] != '\r') i++;
		word_end[sel_words++] = i;
	}
	sel_from = sel_to = -1;
}

/* Each word is a tap: the first picks where it starts, the next where it
 * ends (either way round); a third starts again. */
static double draw_select(cairo_t *cr) {
	double y = zmc_header(cr, "select text");
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, sel_from < 0 ? "Tap the first word, then the last."
		: sel_from == sel_to ? "Now tap the last word." : "Copy it, or tap a word to start again.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 18;
	const double size = 20, line = 34, space = zmc_text_width(" ", FONT_REGULAR, size);
	const double left = MARGIN, right = zmc.width - MARGIN;
	int lo = sel_from < sel_to ? sel_from : sel_to, hi = sel_from < sel_to ? sel_to : sel_from;
	double x = left;
	for (int w = 0; w < sel_words; w++) {
		char word[1024];
		int len = word_end[w] - word_at[w];
		if (len > (int)sizeof(word) - 1) len = sizeof(word) - 1;
		memcpy(word, sel_text + word_at[w], (size_t)len);
		word[len] = 0;
		/* a line the message itself breaks */
		if (w > 0) for (int c = word_end[w - 1]; c < word_at[w]; c++) if (sel_text[c] == '\n') { x = left; y += line; }
		double ww = zmc_text_width(word, FONT_REGULAR, size), wh = line;
		if (x > left && x + ww > right) { x = left; y += line; }
		bool on = lo >= 0 && w >= lo && w <= hi;
		if (ww > right - left) {	/* (a long address): wrapped on its own lines */
			cairo_save(cr);
			cairo_set_source_rgba(cr, 0, 0, 0, 0);
			wh = fmax(line, zmc_text(cr, word, FONT_REGULAR, size, 0, -10000, right - left) + 6);
			cairo_restore(cr);
			ww = right - left;
		}
		if (on) {
			zmc_accent(cr);
			cairo_rectangle(cr, x - 3, y - 2, ww + 6, wh);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
		} else {
			zmc_fg(cr);
		}
		zmc_text(cr, word, FONT_REGULAR, size, x, y, ww >= right - left ? right - left : 0);
		cairo_new_path(cr);
		zmc_add_hit(x - space / 2, y - 2, ww + space, wh, ACT_WORD, w);
		if (wh > line) { y += wh - line; x = right; }
		else x += ww + space;
	}
	y += line + 24;
	double bw = (zmc.width - 2 * MARGIN - 12) / 2;
	zmc_button(cr, MARGIN, y, bw, "copy", ACT_COPY_PART, 0);
	zmc_button(cr, MARGIN + bw + 12, y, bw, "select all", ACT_SELECT_ALL, 0);
	y += 60;
	if (note[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, note, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN);
	}
	return y + 40;
}

static double render(cairo_t *cr, int page) {
	switch (page) {
	case P_THREADS: {
		double y = draw_threads(cr);
		if (sample) { cairo_save(cr); cairo_translate(cr, 0, zmc.height - 76); draw_footer(cr, page); cairo_restore(cr); }
		return y;
	}
	case P_THREAD: {
		double y = draw_thread(cr);
		if (sample) { box_measure(); draw_compose(cr, zmc.height - box_h - 94, P_THREAD); }
		return y;
	}
	case P_NEW: return draw_new(cr);
	case P_SELECT: return draw_select(cr);
	}
	return 0;
}

/* ---- what taps do --------------------------------------------------------- */

/* A number as typed, or a name in full from People, to its digits: 0 if it is
 * neither, -1 if it is a number too short or long to be one. */
static int to_digits(const char *typed, char *digits, size_t size) {
	const char *number = typed;
	size_t o = 0;
	for (int i = 0; i < n_contacts; i++) {
		if (!strcasecmp(contacts[i].name, typed) && contacts[i].mobile[0]) number = contacts[i].mobile;
	}
	if (strspn(number, "+0123456789 ()-.") != strlen(number)) return 0;
	for (const char *c = number; *c && o + 1 < size; c++) {
		if (isdigit((unsigned char)*c) || (*c == '+' && o == 0)) digits[o++] = *c;
	}
	digits[o] = 0;
	if (o < 3 || o > 21 || strspn(digits + (digits[0] == '+'), "0123456789") != strlen(digits + (digits[0] == '+')))
		return -1;
	return 1;
}

/* What is in the To box onto the list of people. */
static bool recip_add(const char *typed) {
	char digits[32];
	if (!typed[0]) return true;
	if (to_digits(typed, digits, sizeof(digits)) != 1) {
		snprintf(note, sizeof(note), "Who to? Type a number, or pick a name.");
		return false;
	}
	for (int i = 0; i < n_recips; i++) if (same_number(recips[i], digits)) return true;
	if (n_recips == MAX_RECIPS) {
		snprintf(note, sizeof(note), "A group text goes to %d people at most.", MAX_RECIPS);
		return false;
	}
	snprintf(recips[n_recips++], sizeof(recips[0]), "%s", digits);
	return true;
}

/* --reply NUMBER: opened from a text's notification only to answer it (the
 * shell's REPLY): that conversation, typing at once, and gone again once the
 * answer is sent or back is pressed, to whatever was in front before. */
static bool reply_mode, reply_typing;
/* --attach PICTURE: a picture shared from another app (ztshare): a new
 * message with it, the keyboard up for who to send it to */
static bool attach_typing;

static void send_draft(void) {
	char digits[256] = "";
	int people = 0;
	if (zmc.page == P_NEW) {
		if (!recip_add(to)) {
			focus = 1;
			return;
		}
		to[0] = 0;
		for (int i = 0; i < n_recips; i++) {
			size_t len = strlen(digits);
			snprintf(digits + len, sizeof(digits) - len, "%s%s", i ? "," : "", recips[i]);
		}
		people = n_recips;
		if (!people) {
			snprintf(note, sizeof(note), "Choose a person or enter a phone number.");
			focus = 1;
			return;
		}
	} else if (is_group(with)) {
		snprintf(digits, sizeof(digits), "%s", with);
		people = 2;
	} else {
		int r = to_digits(with, digits, sizeof(digits));
		if (r != 1) {
			snprintf(note, sizeof(note), r ? "Who to? Type a number, or pick a name." : "This sender cannot take replies.");
			return;
		}
		people = 1;
	}
	size_t o;
	if (!draft[0] && !attach[0]) {
		snprintf(note, sizeof(note), "Nothing to send yet.");
		focus = 0;
		return;
	}
	/* one line in the file and down the pipe: line ends are written as \n */
	char flat[2 * MAX_TEXT + 8];
	o = 0;
	for (const char *c = draft; *c && o + 3 < sizeof(flat); c++) {
		if (*c == '\n' || *c == '\r' || *c == '\t' || *c == '\\') {
			flat[o++] = '\\';
			flat[o++] = *c == '\n' ? 'n' : *c == '\r' ? 'n' : *c == '\t' ? 't' : '\\';
		} else {
			flat[o++] = *c;
		}
	}
	flat[o] = 0;
	if (dry_run) {
		snprintf(note, sizeof(note), "Test send: %zu bytes; modem untouched.", strlen(draft));
		fprintf(stderr, "dry-run sms %s: %zu UTF-8 bytes\n", digits, strlen(draft));
		return;
	}
	char command[MAX_TEXT * 2 + PATH_MAX + 64], picture[256] = "";
	int n;
	if (attach[0]) {
		if (!pic_for_sending(attach, picture, sizeof(picture))) {
			snprintf(note, sizeof(note), "That picture could not be read.");
			return;
		}
		n = snprintf(command, sizeof(command), "mmse %s %s %s\n", digits, picture, flat);
	} else if (people > 1) {
		/* a group text is a picture message, picture or not */
		n = snprintf(command, sizeof(command), "mmse %s - %s\n", digits, flat);
	} else {
		n = snprintf(command, sizeof(command), "smse %s %s\n", digits, flat);
	}
	int fd = open(MODEM_CTL, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	bool sent = fd >= 0 && write(fd, command, (size_t)n) == n;
	if (fd >= 0) close(fd);
	if (!sent) {
		snprintf(note, sizeof(note), "Modem unavailable. Your draft is kept.");
		return;
	} else {
		note[0] = 0;
	}
	if (picture[0]) {
		char path[400];
		data_path(path, sizeof(path), "messages");
		FILE *f = fopen(path, "a");
		if (f) {
			fprintf(f, "out\t%ld\t%s\t%s\t%s\n", (long)time(NULL), digits, flat, picture);
			fclose(f);
		}
	} else {
		message_save_record("out", time(NULL), digits, flat);
	}
	zmc_haptic("click");
	if (reply_mode) {
		/* answered: (its record is saved above; the modem's daemon says how
		 * it went, and Messaging shows it when next opened) */
		zmc_keyboard(false);
		zmc_quit();
		return;
	}
	draft[0] = 0;
	attach[0] = 0;
	n_recips = 0;
	snprintf(with, sizeof(with), "%s", digits);
	load();
	group();
	box_measure();
	if (zmc.page == P_NEW) {
		focus = 0;
		zmc_go(P_THREAD, 1);
		zmc_scroll_end();
	} else {
		rise_begin(n_messages - 1);
	}
}

static void open_thread(const char *number) {
	more = false;
	snprintf(with, sizeof(with), "%s", number);
	draft[0] = 0;
	attach[0] = 0;
	note[0] = 0;
	focus = -1;
	box_h = 44;
	marks_reload();
	mark_read();
}

static void activate(int action, int arg) {
	char command[160];
	footer_revision++;
	switch (action) {
	case ACT_OPEN:
		if (selecting && arg >= 0 && arg < n_threads) { selected[arg] = !selected[arg]; break; }
		if (arg >= 0 && arg < n_threads) {
			open_thread(threads[arg].number);
			zmc_go(P_THREAD, 1);
			zmc_scroll_end();
		}
		break;
	case ACT_NEW:
		more = false;
		to[0] = draft[0] = note[0] = attach[0] = 0;
		n_recips = 0;
		focus = 1;
		zmc_go(P_NEW, 1);
		zmc_keyboard(true);
		break;
	case ACT_BOX:
		focus = arg;
		note[0] = 0;
		zmc_keyboard(true);
		box_measure();
		if (zmc.page == P_THREAD) {
			zmc_scroll_end();
		}
		break;
	case ACT_PICK:
		if (arg >= 0 && arg < n_contacts) {
			to[0] = 0;
			if (recip_add(contacts[arg].mobile)) focus = 0;
		}
		break;
	case ACT_UNRECIP:
		if (arg >= 0 && arg < n_recips) {
			memmove(&recips[arg], &recips[arg + 1], (size_t)(n_recips - arg - 1) * sizeof(recips[0]));
			n_recips--;
		}
		break;
	case ACT_MORE:
		more = !more;
		break;
	case ACT_DISCARD:
		more = false;
		if (zmc.page == P_NEW) { draft[0] = 0; break; }
		for (int i = 0; i < n_threads; i++) if (in_thread(&messages[threads[i].last_message], with)) { menu_for = i; break; }
		activate(ACT_MENU, 0);
		focus = -1; zmc_keyboard(false); zmc_go(P_THREADS, -1);
		break;
	case ACT_RETRY:
		/* back into the box: sending it again is the person's own tap */
		if (arg >= 0 && arg < n_messages && messages[arg].state == M_FAILED) {
			snprintf(draft, sizeof(draft), "%.*s", MAX_TEXT, messages[arg].text);
			if (messages[arg].picture[0] && access(messages[arg].picture, R_OK) == 0)
				snprintf(attach, sizeof(attach), "%s", messages[arg].picture);
			focus = 0;
			snprintf(note, sizeof(note), "Not sent. Send again when ready.");
			zmc_keyboard(true);
			zmc_scroll_end();
		}
		break;
	case ACT_SELECT:
		selecting = !selecting;
		memset(selected, 0, sizeof(selected));
		break;
	case ACT_DELETE:
		if (selecting && !sample) {
			char path[500];
			data_path(path, sizeof(path), "messages.hidden");
			FILE *f = fopen(path, "a");
			if (f) {
				for (int i = 0; i < n_threads; i++) if (selected[i])
					fprintf(f, "%s\t%ld\n", threads[i].number, (long)time(NULL));
				fclose(f);
			}
		}
		selecting = false;
		group();
		break;
	case ACT_SEND:
		send_draft();
		box_measure();
		break;
	case ACT_PICTURE:
		if (pick_path[0] && !sample) {
			char command[PATH_MAX + 64];
			unlink(pick_path);
			snprintf(command, sizeof(command), "ztphotos --pick '%s' ztmessages", pick_path);
			if (!strchr(pick_path, '\'')) run_app(command);
		}
		break;
	case ACT_UNPICK:
		attach[0] = 0;
		box_measure();
		break;
	case ACT_CALL:
		/* a sender's name came from the network: never into a command */
		if (!has_letters(with) && strspn(with, "+0123456789") == strlen(with)) {
			snprintf(command, sizeof(command), "ztphone '%s'", with);
			run_app(command);
		}
		break;
	case ACT_MENU: {
		/* delete: noted, not erased from the daemon's log (see the top) */
		if (menu_for >= 0 && menu_for < n_threads) {
			char path[500];
			data_path(path, sizeof(path), "messages.hidden");
			FILE *f = fopen(path, "a");
			if (f) {
				fprintf(f, "%s\t%ld\n", threads[menu_for].number, (long)time(NULL));
				fclose(f);
			}
			zmc_haptic("click");
			group();
		}
		menu_for = -1;
		break;
	}
	case ACT_MENU_CLOSE:
		menu_for = -1;
		msg_menu = -1;
		break;
	case ACT_MSG_MENU:
		if (msg_menu >= 0 && msg_menu < n_messages) {
			const char *text = messages[msg_menu].text;
			if (arg == 0) {
				clip_copy(text, strlen(text));
			} else if (arg == 2) {
				/* the digits only, and a + in front: nothing else reaches the command */
				if (menu_dial[0] && strspn(menu_dial, "+0123456789") == strlen(menu_dial)) {
					char command[64];
					snprintf(command, sizeof(command), "ztphone --call '%s'", menu_dial);
					run_app(command);
				}
			} else if (text[0]) {
				select_begin(text);
				note[0] = 0;
				focus = -1;
				zmc_keyboard(false);
				zmc_go(P_SELECT, 1);
			}
		}
		msg_menu = -1;
		break;
	case ACT_WORD:
		if (arg < 0 || arg >= sel_words) break;
		note[0] = 0;
		if (sel_from < 0 || sel_from != sel_to) sel_from = sel_to = arg;
		else sel_to = arg;
		break;
	case ACT_SELECT_ALL:
		note[0] = 0;
		if (sel_words) { sel_from = 0; sel_to = sel_words - 1; }
		break;
	case ACT_COPY_PART: {
		if (sel_from < 0) { snprintf(note, sizeof(note), "Tap a word first."); break; }
		int lo = sel_from < sel_to ? sel_from : sel_to, hi = sel_from < sel_to ? sel_to : sel_from;
		size_t len = (size_t)(word_end[hi] - word_at[lo]);
		/* one word, such as a code: without the stop or comma after it */
		while (lo == hi && len > 1 && strchr(".,;:!?)\"'", sel_text[word_at[lo] + len - 1])) len--;
		clip_copy(sel_text + word_at[lo], len);
		break;
	}
	case ACT_BUBBLE:
		break;	/* (held: its menu) */
	}
}

/* A finger held on the message box: after half a second, a paste. */
static int hold_fd = -1;
static bool box_held, box_pasted;

static void hold_arm(bool on) {
	if (hold_fd < 0) return;
	struct itimerspec t = { .it_value = { .tv_sec = 0, .tv_nsec = on ? 500000000L : 0 } };
	timerfd_settime(hold_fd, 0, &t, NULL);
}

static void hold_fired(int fd, void *data) {
	(void)data;
	uint64_t n;
	while (read(fd, &n, sizeof(n)) > 0) {
	}
	if (!box_held || zmc.page == P_THREADS || zmc.page == P_SELECT) return;
	box_pasted = true;
	paste_into(0);
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	static double down_x, down_y, last_x, last_y;
	static int finger;
	double top = zmc.height - footer_height(zmc.page);
	if (phase == 0) {
		if (zmc.page == P_SELECT || msg_menu >= 0 || y < top) return false;
		down_x = last_x = x; down_y = last_y = y; finger = id;
		double box_top = top + (attach[0] ? PIC_STRIP : 0);
		box_held = zmc.page != P_THREADS && y >= box_top && y < box_top + box_h + 14;
		box_pasted = false;
		hold_arm(box_held);
		return true;
	}
	if (id != finger) return true;
	if (phase == 1) {
		last_x = x; last_y = y;
		if (box_held && (fabs(x - down_x) >= 20 || fabs(y - down_y) >= 20)) { box_held = false; hold_arm(false); }
	}
	if (phase == 2) { x = last_x; y = last_y; }
	if (phase >= 2) { box_held = false; hold_arm(false); }
	if (phase == 2 && box_pasted) return true;	/* (the hold was the paste) */
	if (phase == 2 && fabs(x - down_x) < 20 && fabs(y - down_y) < 20) {
		if (zmc.page == P_THREADS) activate(x < zmc.width / 2 ?
			(selecting ? ACT_DELETE : ACT_NEW) : ACT_SELECT, 0);
		else if (attach[0] && y < top + PIC_STRIP) activate(ACT_UNPICK, 0);
		else {
			if (attach[0]) top += PIC_STRIP;
			bool calls = zmc.page == P_THREAD && !has_letters(with);
			if (y >= top + box_h + 94) activate(ACT_DISCARD, 0);
			else if (y < top + box_h + 14) activate(ACT_BOX, 0);
			else if (x >= zmc.width - 54) activate(ACT_MORE, 0);
			else if (x < 82) activate(ACT_SEND, 0);
			else if (x < 154) activate(ACT_PICTURE, 0);
			else if (x < 226 && calls) activate(ACT_CALL, 0);
		}
		zmc_redraw();
	}
	return true;
}

static bool hold(int action, int arg) {
	if (zmc.page == P_THREADS && action == ACT_OPEN && menu_for < 0) {
		menu_for = arg;
		return true;
	}
	if (zmc.page == P_NEW && action == ACT_BOX && arg == 1) {
		paste_into(1);
		return true;
	}
	if (zmc.page == P_THREAD && (action == ACT_BUBBLE || action == ACT_RETRY) && msg_menu < 0 &&
	    arg >= 0 && arg < n_messages && messages[arg].text[0]) {
		msg_menu = arg;
		char shown[40];
		menu_call[0] = menu_dial[0] = 0;
		if (find_number(messages[arg].text, shown, sizeof(shown), menu_dial, sizeof(menu_dial)))
			snprintf(menu_call, sizeof(menu_call), "call %s", shown);
		zmc_haptic("click");
		if (focus >= 0) { focus = -1; zmc_keyboard(false); }	/* (the menu, not the keyboard) */
		return true;
	}
	return false;
}

static void typed(const char *text) {
	if (focus < 0 || zmc.page == P_THREADS) {
		return;
	}
	footer_revision++;
	char *f = focus == 1 ? to : draft;
	size_t len = strlen(f), max = focus == 1 ? sizeof(to) - 1 : MAX_TEXT;
	note[0] = 0;
	if (text[0] == '\b') {
		while (len > 0 && ((unsigned char)f[len - 1] & 0xc0) == 0x80) {
			len--;
		}
		f[len > 0 ? len - 1 : 0] = 0;
	} else if (focus == 1 && (text[0] == ',' || text[0] == ';')) {
		if (recip_add(to)) to[0] = 0;	/* one more person; the next */
	} else if (text[0] == '\n') {
		if (focus == 1) {
			if (recip_add(to)) {
				to[0] = 0;
				focus = 0;	/* from who to what */
			}
		} else if (len < max) {
			f[len] = '\n'; f[len + 1] = 0;
		}
	} else if (len + strlen(text) <= max) {
		strcat(f, text);
	}
	box_measure();
	if (zmc.page == P_THREAD) {
		zmc_scroll_end();
	}
}

static bool back(void) {
	if (reply_mode && zmc.page == P_THREAD && !more && menu_for < 0) {
		zmc_keyboard(false);
		return false;	/* (not to the list: it was only to answer one) */
	}
	if (more) { more = false; footer_revision++; zmc_redraw(); return true; }
	if (menu_for >= 0 || msg_menu >= 0) {
		menu_for = msg_menu = -1;
		zmc_redraw();
		return true;
	}
	if (zmc.page == P_SELECT) {
		note[0] = 0;
		footer_revision++;
		zmc_go(P_THREAD, -1);
		zmc_scroll_end();
		return true;
	}
	if (selecting) { selecting = false; footer_revision++; zmc_redraw(); return true; }
	if (zmc.page != P_THREADS) {
		footer_revision++;
		focus = -1;
		zmc_keyboard(false);
		group();
		zmc_go(P_THREADS, -1);
		return true;
	}
	return false;
}

/* Has either file moved since the last look? */
static bool files_moved(void) {
	static struct stat seen[2];
	char path[500];
	struct stat now[2];
	memset(now, 0, sizeof(now));
	data_path(path, sizeof(path), "messages");
	stat(path, &now[0]);
	stat(test_log ? test_log : SMS_LOG, &now[1]);
	bool moved = false;
	for (int i = 0; i < 2; i++) {
		if (now[i].st_size != seen[i].st_size || now[i].st_mtim.tv_sec != seen[i].st_mtim.tv_sec ||
				now[i].st_mtim.tv_nsec != seen[i].st_mtim.tv_nsec) moved = true;
		seen[i] = now[i];
	}
	return moved;
}

/* What has come in, or become of what was sent, since the last look. Nothing
 * is read until a file has moved, or a message is still waiting for word. */
static void tick(void) {
	static int waiting;
	static time_t newest;
	static bool first = true;
	if (selecting || menu_for >= 0 || msg_menu >= 0) return;
	/* someone looking at it has read it; not if the app is only behind others */
	if (zmc.page == P_THREAD && zmc.active) mark_read();
	if (!files_moved() && !waiting) return;
	int had = n_messages;
	load();
	waiting = 0;
	for (int i = 0; i < n_messages; i++) {
		waiting += messages[i].state == M_PENDING;
	}
	if (zmc.page == P_THREAD && zmc.active) mark_read();
	group();
	const struct message *last = n_messages ? &messages[n_messages - 1] : NULL;
	bool arrived = !first && last && (last->at > newest || n_messages > had);
	first = false;
	if (last) newest = last->at;
	if (arrived && zmc.page == P_THREAD && last->state == M_IN && in_thread(last, with)) {
		rise_begin(n_messages - 1);
	} else {
		zmc_redraw();
	}
}

/* The daemon writes the log: wake for that, not on a timer. The slow tick stays
 * for a sent message that never hears back, and if the folder was not there. */
static void file_event(int fd, void *data) {
	(void)data;
	char drain[1024];
	while (read(fd, drain, sizeof(drain)) > 0) {
	}
	tick();
}

static void watch_files(void) {
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0) return;
	char path[500], *slash;
	snprintf(path, sizeof(path), "%s", test_log ? test_log : SMS_LOG);
	if ((slash = strrchr(path, '/'))) *slash = 0;
	if (inotify_add_watch(fd, path, IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
		close(fd);
		return;
	}
	zmc_watch_fd(fd, file_event, NULL);
}

/* A new size (the phone turned): the box measured again at its new width and
 * the strip under it drawn again; a bubble still rising, drawn at the old
 * width, lands at once; a conversation shows its end again. */
static void resized(void) {
	box_measure();
	footer_revision++;
	if (rise_message >= 0) {
		rise_stop();
	}
	if (zmc.page == P_THREAD) {
		zmc_scroll_end();
	}
}

static void arrived(int page) {
	if (page == P_NEW && attach[0] && !attach_typing) {
		attach_typing = true;
		focus = 1;
		zmc_keyboard(true);
		zmc_redraw();
	}
	if (reply_mode && page == P_THREAD && !reply_typing) {
		reply_typing = true;	/* once: the box, with the keyboard up */
		focus = 0;
		note[0] = 0;
		zmc_keyboard(true);
		box_measure();
		zmc_scroll_end();
		zmc_redraw();
	}
}

static const struct zmc_app messaging = {
	.app_id = "ztmessages", .title = "Messaging", .caps = "MESSAGING",
	.overlay = overlay, .touch = touch, .arrived = arrived,
	.render = render, .activate = activate, .back = back, .text = typed, .hold = hold,
	.resized = resized,
};

int main(int argc, char **argv) {
	dry_run = getenv("ZTMESSAGES_DRY_RUN") != NULL;
	test_log = getenv("ZTMESSAGES_TEST_LOG");
	contacts_load();
	if (argc == 4 && !strcmp(argv[1], "--dry-run")) {
		if (strlen(argv[3]) > MAX_TEXT) return 1;
		dry_run = true; zmc.page = P_NEW;
		snprintf(to, sizeof(to), "%s", argv[2]);
		snprintf(draft, sizeof(draft), "%s", argv[3]);
		send_draft(); puts(note);
		return strncmp(note, "Test send:", 10) != 0;
	}
	if (argc == 4 && !strcmp(argv[1], "--send")) {
		/* the shell's quick reply: one text to one number, sent and kept as
		 * Messaging's own are, with no window */
		char digits[32], flat[2 * MAX_TEXT + 8];
		if (to_digits(argv[2], digits, sizeof(digits)) != 1 || !argv[3][0] || strlen(argv[3]) > MAX_TEXT) return 1;
		size_t o = 0;
		for (const char *c = argv[3]; *c && o + 3 < sizeof(flat); c++) {
			if (*c == '\n' || *c == '\r' || *c == '\t' || *c == '\\') {
				flat[o++] = '\\';
				flat[o++] = *c == '\t' ? 't' : *c == '\\' ? '\\' : 'n';
			} else {
				flat[o++] = *c;
			}
		}
		flat[o] = 0;
		if (dry_run) {
			fprintf(stderr, "dry-run sms %s: %zu UTF-8 bytes\n", digits, strlen(argv[3]));
			return 0;
		}
		char command[2 * MAX_TEXT + 64];
		int n = snprintf(command, sizeof(command), "smse %s %s\n", digits, flat);
		int fd = open(MODEM_CTL, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		bool sent = fd >= 0 && n > 0 && (size_t)n < sizeof(command) && write(fd, command, (size_t)n) == n;
		if (fd >= 0) close(fd);
		if (!sent) return 1;
		message_save_record("out", time(NULL), digits, flat);
		return 0;
	}
	if (argc == 4 && !strcmp(argv[1], "--render")) {
		/* made-up messages: only for looking at the pages */
		static const struct { enum state state; int ago; const char *number, *text; } made[] = {
			{ M_IN, 7200, "0771234567", "Are you coming to the office today?" },
			{ M_SENT, 7000, "0771234567", "Yes, around ten. Do you need anything from the shop on the way?" },
			{ M_IN, 6800, "0771234567", "Bread, if they have it" },
			{ M_SENT, 300, "0771234567", "Got it" },
			{ M_PENDING, 20, "0771234567", "On my way" },
			{ M_FAILED, 10, "0771234567", "See you soon" },
			{ M_IN, 90000, "Dialog", "Your data bundle has been activated. Dial #678# to check the balance." },
			{ M_FAILED, 200000, "0712223334", "Call me when you can" },
			{ M_IN, 400000, "Bank1", "Your statement is ready." },
			{ M_SENT, 3600, "0771234567,0712223334,0759998887", "Dinner at eight on Friday?" },
			{ M_IN, 500000, "Shop1", "\xe0\xb6\xb4\xe0\xb7\x8a\xe2\x80\x8d\xe0\xb6\xbb\xe0\xb6\xb4\xe0\xb7\x8f sale, 20% off" },
		};
		sample = true;
		for (size_t i = 0; i < sizeof(made) / sizeof(made[0]); i++) {
			struct message *m = &messages[n_messages++];
			m->state = made[i].state;
			m->at = time(NULL) - made[i].ago;
			snprintf(m->number, sizeof(m->number), "%s", made[i].number);
			snprintf(m->text, sizeof(m->text), "%s", made[i].text);
			m->delivered = is_group(m->number);	/* (one said it came) */
		}
		qsort(messages, (size_t)n_messages, sizeof(messages[0]), by_time);
		group();
		zmc_config_style();	/* for what the app itself draws differently */
		snprintf(with, sizeof(with), "0771234567");
		/* "draft": the conversation with a long message being typed */
		if (!strcmp(argv[2], "draft")) {
			focus = 0;
			snprintf(draft, sizeof(draft), "This one is long enough to need more than a single text message, so the box grows and the count shows the parts: "
				"two of them, here, and it keeps on going for a good while yet, past four lines of the box, so that only the end of it shows.");
		}
		if (!strcmp(argv[2], "group")) snprintf(with, sizeof(with), "0771234567,0712223334,0759998887");
		if (!strcmp(argv[2], "new") && getenv("ZT_RECIPS")) {
			n_recips = group_split(getenv("ZT_RECIPS"), recips);
			focus = 1;
		}
		/* "select": choosing part of a message, some words of it chosen */
		if (!strcmp(argv[2], "select")) {
			select_begin("Your code is 482913. Meet at https://example.com/a/very/long/address/that/does/not/fit/on/one/line ok?\nSee you there");
			sel_from = 3; sel_to = 4;
			return zmc_render_png(&messaging, P_SELECT, 664, argv[3]);
		}
		if (!strcmp(argv[2], "menu")) {
			for (int i = 0; i < n_messages; i++) if (in_thread(&messages[i], with)) msg_menu = i;	/* (the newest: the menu over it) */
			sample = false;
			int r = zmc_render_png(&messaging, P_THREAD, 664, argv[3]);
			return r;
		}
		int page = !strcmp(argv[2], "thread") || !strcmp(argv[2], "draft") || !strcmp(argv[2], "group") ? P_THREAD
			: !strcmp(argv[2], "new") ? P_NEW : P_THREADS;
		return zmc_render_png(&messaging, page, 664, argv[3]);
	}
	load();
	group();
	files_moved();
	int first = P_THREADS;
	if (argc == 3 && !strcmp(argv[1], "--reply") && argv[2][0] && argv[2][0] != '-') {
		open_thread(argv[2]);
		reply_mode = true;
		first = P_THREAD;
	} else if (argc == 3 && !strcmp(argv[1], "--attach") && argv[2][0] == '/' && access(argv[2], R_OK) == 0) {
		snprintf(attach, sizeof(attach), "%s", argv[2]);
		focus = 1;
		first = P_NEW;
	} else if (argc == 2 && argv[1][0] != '-') {
		open_thread(argv[1]);
		first = P_THREAD;
	}
	watch_files();
	watch_pick();
	hold_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (hold_fd >= 0) zmc_watch_fd(hold_fd, hold_fired, NULL);
	zmc_every(5000, tick);
	return zmc_run(&messaging, first);
}
