// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztmsgtiled: Messaging's Start tile, kept whether or not Messaging is open.
 *
 * The front carries how many messages have not been read; the back who sent
 * the newest of them and what it says, and how many other conversations wait.
 * With nothing unread the tile is left plain (the file is taken away).
 *
 * What is unread is what Messaging would show as unread: a message that came
 * in (the modem daemon's log, comm.h) after the conversation was last read
 * (messages.read) and not deleted here (messages.hidden), both in
 * ~/.local/share/ztmetro. Both places are watched with inotify; nothing polls.
 *
 * The tile is $XDG_RUNTIME_DIR/ztos-live/ztmessages (TILE-SIGNALS.md). The
 * shell starts this once, beside itself.
 */
#define _GNU_SOURCE
#include <limits.h>
#include <poll.h>
#include <sys/inotify.h>

#include "comm.h"

#define MAX_MARKS 400
#define MAX_UNREAD_THREADS 64

struct mark { char number[256]; time_t at; };
static struct mark reads[MAX_MARKS], hides[MAX_MARKS];
static int n_reads, n_hides;
static char live_path[PATH_MAX], live_dir[PATH_MAX];
static const char *log_path = SMS_LOG;	/* ZTMSGTILED_TEST_LOG, to try it */

static bool has_letters(const char *s) {
	for (; *s; s++) {
		if (!isdigit((unsigned char)*s) && !strchr("+ ()-.", *s)) return true;
	}
	return false;
}

/* as Messaging has it: a name with letters is itself, a number its digits */
static bool same_sender(const char *a, const char *b) {
	if (strchr(a, ',') || strchr(b, ',')) return !strcmp(a, b);
	if (has_letters(a) || has_letters(b)) return !strcasecmp(a, b);
	return same_number(a, b) || !strcmp(a, b);
}

static int marks_load(const char *name, struct mark *marks) {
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
			if (n == MAX_MARKS) continue;
			snprintf(marks[n].number, sizeof(marks[n].number), "%.255s", number);
			marks[n++].at = 0;
		}
		if (at > marks[i].at) marks[i].at = at;
	}
	if (f) fclose(f);
	return n;
}

static time_t mark_of(const struct mark *marks, int n, const char *number) {
	for (int i = 0; i < n; i++) {
		if (same_sender(marks[i].number, number)) return marks[i].at;
	}
	return 0;
}

/* the log's text on one line: its \n (and \t) as spaces */
static void flatten(char *out, size_t size, const char *in) {
	size_t o = 0;
	for (; *in && o + 1 < size; in++) {
		if (in[0] == '\\' && (in[1] == 'n' || in[1] == 't')) {
			out[o++] = ' ';
			in++;
		} else if (in[0] == '\\' && in[1] == '\\') {
			out[o++] = '\\';
			in++;
		} else if ((unsigned char)*in >= ' ' && *in != '|') {
			out[o++] = *in;
		}
	}
	out[o] = 0;
}

static void update(void) {
	static char shown[4096] = "-";
	char line[16512], newest_from[64] = "", newest_text[200] = "";
	char threads[MAX_UNREAD_THREADS][32];
	int n_threads = 0, unread = 0;
	time_t newest = 0;

	n_reads = marks_load("messages.read", reads);
	n_hides = marks_load("messages.hidden", hides);
	FILE *f = fopen(log_path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *cursor = line, *dir = next_field(&cursor);
		if (strcmp(dir, "in")) continue;
		time_t at = (time_t)atol(next_field(&cursor));
		char *number = next_field(&cursor), *text = next_field(&cursor);
		if (at <= mark_of(reads, n_reads, number) || at <= mark_of(hides, n_hides, number)) continue;
		unread++;
		int t;
		for (t = 0; t < n_threads && !same_sender(threads[t], number); t++) {
		}
		if (t == n_threads && n_threads < MAX_UNREAD_THREADS)
			snprintf(threads[n_threads++], sizeof(threads[0]), "%.31s", number);
		if (at >= newest) {
			newest = at;
			snprintf(newest_from, sizeof(newest_from), "%.63s", number);
			flatten(newest_text, sizeof(newest_text), text);
		}
	}
	if (f) fclose(f);

	char tile[4096];
	if (unread) {
		contacts_load();	/* (a name added since) */
		int others = n_threads - 1;
		char more[64] = "";
		if (others > 0)
			snprintf(more, sizeof(more), "line=and %d more conversation%s\n", others, others == 1 ? "" : "s");
		snprintf(tile, sizeof(tile), "title=Messaging\nline=%s\nline=%s\n%scount=%d\n",
			name_of(newest_from), newest_text[0] ? newest_text : "a message", more, unread);
	} else {
		tile[0] = 0;
	}
	if (!strcmp(tile, shown)) return;	/* (the tile turns only when it changes) */
	snprintf(shown, sizeof(shown), "%s", tile);
	if (!tile[0]) {
		unlink(live_path);
		return;
	}
	mkdir(live_dir, 0700);
	char tmp[PATH_MAX + 8];
	snprintf(tmp, sizeof(tmp), "%s.new", live_path);
	FILE *out = fopen(tmp, "w");
	if (!out) return;
	fputs(tile, out);
	if (fclose(out) == 0) rename(tmp, live_path);
	else unlink(tmp);
}

int main(void) {
	const char *run = getenv("XDG_RUNTIME_DIR");
	char data_dir[500], log_dir[PATH_MAX], *slash;
	if (getenv("ZTMSGTILED_TEST_LOG")) log_path = getenv("ZTMSGTILED_TEST_LOG");
	snprintf(live_dir, sizeof(live_dir), "%s/ztos-live", run ? run : "/tmp");
	snprintf(live_path, sizeof(live_path), "%s/ztmessages", live_dir);
	data_path(data_dir, sizeof(data_dir), "x");
	if ((slash = strrchr(data_dir, '/'))) *slash = 0;
	snprintf(log_dir, sizeof(log_dir), "%s", log_path);
	if ((slash = strrchr(log_dir, '/'))) *slash = 0;

	int in = inotify_init1(IN_CLOEXEC);
	if (in < 0) return 1;
	inotify_add_watch(in, data_dir, IN_CLOSE_WRITE | IN_MOVED_TO);
	bool log_watched = inotify_add_watch(in, log_dir, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0;
	update();
	for (;;) {
		/* the modem daemon makes its folder with the first message: until
		 * then it is looked for once a minute */
		struct pollfd p = { .fd = in, .events = POLLIN };
		int r = poll(&p, 1, log_watched ? -1 : 60000);
		if (r < 0 && errno != EINTR) return 1;
		if (r > 0) {
			char buf[4096] __attribute__((aligned(8)));
			if (read(in, buf, sizeof(buf)) < 0 && errno != EINTR) return 1;
		}
		if (!log_watched)
			log_watched = inotify_add_watch(in, log_dir, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0;
		update();
	}
}
