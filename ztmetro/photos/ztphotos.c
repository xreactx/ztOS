// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Photos: the pictures in ~/Pictures (the camera roll among them),
 * ~/Downloads and Android's (its DCIM, Pictures and Download) as a grid, and one picture at a time full screen, as Windows
 * Phone's Photos hub: a swipe across goes to the next or the one before, two
 * fingers zoom in (a double tap too), one finger moves a zoomed picture about.
 *
 *   ztphotos            the grid
 *   ztphotos FILE       FILE full screen, its folder's pictures either side;
 *                       back closes it (Files opens pictures this way)
 *   ztphotos --pick FILE APP
 *                       the grid, to choose one: its path is written to FILE
 *                       (nothing for back), then APP is brought back and
 *                       Photos closes (Messaging's picture button)
 *
 * Pictures are decoded on a thread of their own (a 12 MP PNG takes the better
 * part of a second); the window only ever waits for none. Each picture is held
 * at the screen's size, and at up to 3072 pixels across for zooming in, only
 * while it is the one shown; the grid's squares are kept in ~/.cache/ztphotos.
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "zrnmetrogpu.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_ITEMS 4000
#define THUMB_PX 240		/* a grid square's picture, pixels */
#define FULL_PX 3072		/* the most a zoomed picture is held at */
#define COLS 3
#define GAP 4.0			/* points between squares */
#define MARGIN 12.0
#define MAX_ZOOM 6.0
enum { ACT_ITEM = 1, ACT_MENU, ACT_MENU_CLOSE };
static int menu_for = -1;	/* a picture held in the grid: its menu (share) */

struct item {
	char *path;
	time_t mtime;
	cairo_surface_t *thumb;		/* main thread only (under zmc_list_lock) */
	bool thumb_asked;
	cairo_surface_t *fit;		/* at the screen's size */
	int fit_w, fit_h;		/* what fit was made for (the screen, pixels) */
	bool fit_asked;
	cairo_surface_t *full;		/* for zooming in */
	bool full_asked, broken;
};

static struct item items[MAX_ITEMS];
static int n_items;
static uint64_t grid_rev = 1;
static bool from_file;		/* opened on one file: back closes the app */
static char cache_dir[PATH_MAX];
static const char *pick_file, *pick_app;	/* --pick: where the choice goes, whom to bring back */

/* ---- decoding, on a thread ------------------------------------------------- */

enum kind { K_THUMB, K_FIT, K_FULL };
struct job {
	int index;
	unsigned gen;		/* the scan it is for */
	enum kind kind;
	int w, h;		/* the box (K_FIT, K_FULL) */
	char *path;
	time_t mtime;
	cairo_surface_t *out;
	struct job *next;
};

static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_cond = PTHREAD_COND_INITIALIZER;
static struct job *q_head;
static int done_pipe[2];
static int want_index = -1;	/* the picture in front: its jobs go first */
static unsigned scan_gen;	/* a new scan: answers for the old list are dropped */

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

/* the picture the right way up, fitting w x h (never larger than it is) */
static GdkPixbuf *load_box(const char *path, int w, int h) {
	GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(path, w, h, TRUE, NULL);
	if (!pb) return NULL;
	GdkPixbuf *up = gdk_pixbuf_apply_embedded_orientation(pb);
	g_object_unref(pb);
	if (!up) return NULL;
	int pw = gdk_pixbuf_get_width(up), ph = gdk_pixbuf_get_height(up);
	if (pw > w || ph > h) {		/* turned on its side: fit it again */
		double k = fmin((double)w / pw, (double)h / ph);
		GdkPixbuf *s = gdk_pixbuf_scale_simple(up, fmax(1, pw * k), fmax(1, ph * k), GDK_INTERP_BILINEAR);
		g_object_unref(up);
		up = s;
	}
	return up;
}

static void thumb_name(char *out, size_t size, const char *path, time_t mtime) {
	uint64_t h = 1469598103934665603ull;	/* FNV-1a of the path and its time */
	for (const char *c = path; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211ull;
	h = (h ^ (uint64_t)mtime) * 1099511628211ull;
	snprintf(out, size, "%s/%016llx.png", cache_dir, (unsigned long long)h);
}

static cairo_surface_t *make_thumb(const char *path, time_t mtime) {
	char cached[PATH_MAX + 32];
	thumb_name(cached, sizeof(cached), path, mtime);
	cairo_surface_t *s = cairo_image_surface_create_from_png(cached);
	if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) return s;
	cairo_surface_destroy(s);
	int w = 0, h = 0;
	if (!gdk_pixbuf_get_file_info(path, &w, &h) || w <= 0 || h <= 0) return NULL;
	/* the short side THUMB_PX: the square is cut from the middle */
	double k = (double)THUMB_PX / (w < h ? w : h);
	if (k > 1) k = 1;
	GdkPixbuf *pb = load_box(path, fmax(1, w * k), fmax(1, h * k));
	if (!pb) {
		/* turned on its side, the box was the wrong way round */
		pb = load_box(path, fmax(1, h * k), fmax(1, w * k));
		if (!pb) return NULL;
	}
	int pw = gdk_pixbuf_get_width(pb), ph = gdk_pixbuf_get_height(pb);
	int side = pw < ph ? pw : ph;
	GdkPixbuf *sq = gdk_pixbuf_new_subpixbuf(pb, (pw - side) / 2, (ph - side) / 2, side, side);
	s = sq ? from_pixbuf(sq) : NULL;
	if (sq) g_object_unref(sq);
	g_object_unref(pb);
	if (s) cairo_surface_write_to_png(s, cached);
	return s;
}

static void *worker(void *unused) {
	(void)unused;
	for (;;) {
		pthread_mutex_lock(&q_lock);
		while (!q_head) pthread_cond_wait(&q_cond, &q_lock);
		/* the picture in front first, then the queue in order */
		struct job **pick = &q_head;
		for (struct job **j = &q_head; *j; j = &(*j)->next) {
			if ((*j)->index == want_index && (*j)->kind != K_THUMB) { pick = j; break; }
		}
		struct job *job = *pick;
		*pick = job->next;
		pthread_mutex_unlock(&q_lock);
		if (job->kind == K_THUMB) {
			job->out = make_thumb(job->path, job->mtime);
		} else {
			GdkPixbuf *pb = load_box(job->path, job->w, job->h);
			job->out = pb ? from_pixbuf(pb) : NULL;
			if (pb) g_object_unref(pb);
		}
		if (write(done_pipe[1], &job, sizeof(job)) != sizeof(job)) {
			cairo_surface_destroy(job->out);
			free(job->path);
			free(job);
		}
	}
	return NULL;
}

static void ask(int index, enum kind kind, int w, int h) {
	struct job *job = calloc(1, sizeof(*job));
	if (!job) return;
	*job = (struct job){ .index = index, .gen = scan_gen, .kind = kind, .w = w, .h = h,
		.path = strdup(items[index].path), .mtime = items[index].mtime };
	pthread_mutex_lock(&q_lock);
	struct job **end = &q_head;
	while (*end) end = &(*end)->next;
	*end = job;
	pthread_cond_signal(&q_cond);
	pthread_mutex_unlock(&q_lock);
}

/* ---- the viewer's state ----------------------------------------------------- */

static int cur;			/* the picture in front */
static double zoom = 1, pan_x, pan_y;	/* points: the picture's centre from the screen's */
static double strip_dx;		/* the row of pictures moved across, points */
/* a glide: strip_dx (and the zoom and pan) towards their targets */
static bool gliding;
static uint32_t glide_start;
static double g_dx0, g_dx1, g_z0, g_z1, g_px0, g_px1, g_py0, g_py1;
static int glide_step;		/* +1 / -1: at its end cur moves on */

static void fit_box(int *w, int *h) {
	*w = zmc.width * zmc.scale;
	*h = zmc.height * zmc.scale;
}

/* the picture's size on screen at zoom 1, points (0 when not loaded) */
static bool base_size(int i, double *bw, double *bh) {
	cairo_surface_t *s = items[i].fit;
	if (!s) return false;
	double w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	double k = fmin(zmc.width / w, zmc.height / h);
	*bw = w * k;
	*bh = h * k;
	return true;
}

static void drop_far(void) {
	for (int i = 0; i < n_items; i++) {
		struct item *it = &items[i];
		if (abs(i - cur) > 1 && it->fit) {
			zmg_forget(it->fit);
			cairo_surface_destroy(it->fit);
			it->fit = NULL;
			it->fit_asked = false;
		}
		if (i != cur && it->full) {
			zmg_forget(it->full);
			cairo_surface_destroy(it->full);
			it->full = NULL;
			it->full_asked = false;
		}
	}
}

static void want_pictures(void) {
	int w, h;
	fit_box(&w, &h);
	want_index = cur;
	for (int d = 0; d <= 2; d++) {
		int i = d == 0 ? cur : d == 1 ? cur + 1 : cur - 1;
		if (i < 0 || i >= n_items) continue;
		struct item *it = &items[i];
		if (it->fit && (it->fit_w != w || it->fit_h != h)) {	/* turned round */
			zmg_forget(it->fit);
			cairo_surface_destroy(it->fit);
			it->fit = NULL;
			it->fit_asked = false;
		}
		if (!it->fit && !it->fit_asked && !it->broken) {
			it->fit_asked = true;
			ask(i, K_FIT, w, h);
		}
	}
	drop_far();
}

static void want_full(void) {
	struct item *it = &items[cur];
	if (zoom > 1.05 && !it->full && !it->full_asked && !it->broken) {
		it->full_asked = true;
		ask(cur, K_FULL, FULL_PX, FULL_PX);
	}
}

static void job_done(int fd, void *unused) {
	(void)unused;
	struct job *job;
	while (read(fd, &job, sizeof(job)) == sizeof(job)) {
		if (job->gen != scan_gen || job->index >= n_items) {
			cairo_surface_destroy(job->out);
			free(job->path);
			free(job);
			continue;
		}
		struct item *it = &items[job->index];
		cairo_surface_t *s = job->out;
		if (job->kind == K_THUMB) {
			zmc_list_lock(true);
			it->thumb = s;
			grid_rev++;
			zmc_list_lock(false);
			if (!s) it->broken = true;
			zmc_redraw();
		} else if (job->kind == K_FIT) {
			int w, h;
			fit_box(&w, &h);
			if (!s) it->broken = true;
			if (abs(job->index - cur) <= 1 && job->w == w && job->h == h && !it->fit) {
				it->fit = s;
				it->fit_w = w;
				it->fit_h = h;
			} else {
				cairo_surface_destroy(s);
				if (!it->fit) it->fit_asked = false;
			}
			zmc_present();
		} else {
			if (job->index == cur && !it->full) it->full = s;
			else {
				cairo_surface_destroy(s);
				it->full_asked = false;
			}
			zmc_present();
		}
		free(job->path);
		free(job);
	}
}

/* ---- finding the pictures --------------------------------------------------- */

static bool is_picture(const char *name) {
	const char *dot = strrchr(name, '.');
	if (!dot) return false;
	static const char *ext[] = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".bmp", ".tif", ".tiff",
		".ico", ".svg", ".jxl", ".avif", ".heic", ".tga", ".pnm", ".ppm", NULL };
	for (int i = 0; ext[i]; i++) {
		if (!strcasecmp(dot, ext[i])) return true;
	}
	return false;
}

static void add(const char *path, time_t mtime) {
	if (n_items >= MAX_ITEMS) return;
	items[n_items].path = strdup(path);
	items[n_items].mtime = mtime;
	if (items[n_items].path) n_items++;
}

/* the folders looked in, and when each last changed: a new picture in one
 * shows in the grid (a file still being written waits for the next look) */
#define MAX_DIRS 64
static struct { char path[PATH_MAX]; struct timespec mtime; } dirs[MAX_DIRS];
static int n_dirs;
static bool recent_skipped;

static void scan(const char *dir, int depth) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct stat dst;
	if (n_dirs < MAX_DIRS && stat(dir, &dst) == 0) {
		snprintf(dirs[n_dirs].path, sizeof(dirs[n_dirs].path), "%s", dir);
		dirs[n_dirs++].mtime = dst.st_mtim;
	}
	time_t now = time(NULL);
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char path[PATH_MAX];
		if (snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) continue;
		struct stat st;
		if (stat(path, &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth > 0) scan(path, depth - 1);
		} else if (S_ISREG(st.st_mode) && is_picture(e->d_name)) {
			if (now - st.st_mtime < 3) recent_skipped = true;	/* (the camera saving it) */
			else add(path, st.st_mtime);
		}
	}
	closedir(d);
}

static int newest_first(const void *a, const void *b) {
	const struct item *x = a, *y = b;
	if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
	return strcmp(x->path, y->path);
}

static void scan_all(void) {
	const char *home = getenv("HOME");
	if (!home) home = ".";
	n_dirs = 0;
	recent_skipped = false;
	char dir[PATH_MAX];
	snprintf(dir, sizeof(dir), "%s/Pictures", home);
	scan(dir, 3);
	snprintf(dir, sizeof(dir), "%s/Downloads", home);
	scan(dir, 1);
	/* Android's: its camera's and apps' pictures, and what its apps saved
	 * (Files' "Android downloads"); hidden folders, .thumbnails among them,
	 * are not looked in */
	snprintf(dir, sizeof(dir), "%s/Android/DCIM", home);
	scan(dir, 3);
	snprintf(dir, sizeof(dir), "%s/Android/Pictures", home);
	scan(dir, 3);
	snprintf(dir, sizeof(dir), "%s/Android/Download", home);
	scan(dir, 1);
	qsort(items, n_items, sizeof(items[0]), newest_first);
}

static void forget_items(void) {
	if (menu_for >= 0) { menu_for = -1; zmc_list_freeze(false); }	/* (its picture may be gone) */
	pthread_mutex_lock(&q_lock);
	while (q_head) {
		struct job *j = q_head;
		q_head = j->next;
		free(j->path);
		free(j);
	}
	pthread_mutex_unlock(&q_lock);
	scan_gen++;
	for (int i = 0; i < n_items; i++) {
		struct item *it = &items[i];
		cairo_surface_t *s[3] = { it->thumb, it->fit, it->full };
		for (int k = 0; k < 3; k++) {
			if (!s[k]) continue;
			zmg_forget(s[k]);
			cairo_surface_destroy(s[k]);
		}
		free(it->path);
		memset(it, 0, sizeof(*it));
	}
	n_items = 0;
}

/* every two seconds, while the grid is in front */
static void look_again(void) {
	if (from_file || zmc.page != 0 || !zmc.active) return;
	bool changed = recent_skipped;
	for (int i = 0; i < n_dirs && !changed; i++) {
		struct stat st;
		if (stat(dirs[i].path, &st) != 0 || st.st_mtim.tv_sec != dirs[i].mtime.tv_sec ||
				st.st_mtim.tv_nsec != dirs[i].mtime.tv_nsec)
			changed = true;
	}
	if (!changed) return;
	zmc_list_lock(true);
	forget_items();
	scan_all();
	grid_rev++;
	zmc_list_lock(false);
	zmc_redraw();
}

/* ---- the grid ---------------------------------------------------------------- */

static double cell(void) {
	return (zmc.width - 2 * MARGIN - (COLS - 1) * GAP) / COLS;
}

static void draw_row(cairo_t *cr, int row) {
	double c = cell();
	for (int k = 0; k < COLS; k++) {
		int i = row * COLS + k;
		if (i >= n_items) break;
		double x = MARGIN + k * (c + GAP);
		struct item *it = &items[i];
		if (it->thumb) {
			zmc_picture(cr, it->thumb, x, 0, c);
		} else {
			cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.25);
			cairo_rectangle(cr, x, 0, c, c);
			cairo_fill(cr);
			if (!it->thumb_asked && !it->broken) {
				/* (rows are drawn as they come near the screen: a square is
				 * asked for only then) */
				it->thumb_asked = true;
				ask(i, K_THUMB, 0, 0);
			}
		}
	}
}

static bool row_hit(int row, double x, double y, struct zmc_hit *hit) {
	double c = cell();
	int k = (int)floor((x - MARGIN) / (c + GAP));
	if (k < 0 || k >= COLS || x - MARGIN - k * (c + GAP) > c) return false;
	int i = row * COLS + k;
	if (i >= n_items) return false;
	hit->action = ACT_ITEM;
	hit->arg = i;
	hit->x = MARGIN + k * (c + GAP);
	hit->y = 0;
	hit->w = c;
	hit->h = c;
	return true;
}

/* ---- drawing ------------------------------------------------------------------- */

static double render(cairo_t *cr, int page) {
	if (page == 1) {
		cairo_set_source_rgb(cr, 0, 0, 0);
		cairo_paint(cr);
		return zmc.height;
	}
	zmc_bg(cr);
	cairo_paint(cr);
	double y = zmc_header(cr, pick_file ? "choose a picture" : "pictures");
	if (!n_items) {
		zmc_fg(cr);
		return y + 10 + zmc_text(cr, "There are no pictures in Pictures, Downloads or Android yet.",
			FONT_SEMILIGHT, 20, MARGIN, y + 10, zmc.width - 2 * MARGIN) + 20;
	}
	struct zmc_list list = { .count = (n_items + COLS - 1) / COLS, .row_h = cell() + GAP,
		.revision = grid_rev, .draw_row = draw_row, .row_hit = row_hit };
	double end = zmc_list(cr, y, &list);
	if (menu_for >= 0 && menu_for < n_items) {
		static const char *const menu_items[] = { "share" };
		/* under the picture's row, where the list stands */
		double at = end - list.count * list.row_h + (menu_for / COLS + 1) * list.row_h;
		zmc_menu(cr, at, menu_items, 1, ACT_MENU, ACT_MENU_CLOSE);
	}
	return end + 20;
}

static void quad(cairo_surface_t *s, double x, double y, double w, double h) {
	double c[4][3] = { { x, y, 0 }, { x + w, y, 0 }, { x, y + h, 0 }, { x + w, y + h, 0 } };
	zmc_gpu_quad(s, 0, c, 1);
}

static void draw_one(int i, double dx, double z, double px, double py) {
	if (i < 0 || i >= n_items) return;
	double bw, bh;
	if (!base_size(i, &bw, &bh)) return;
	double w = bw * z, h = bh * z;
	double x = (zmc.width - w) / 2 + px + dx, y = (zmc.height - h) / 2 + py;
	struct item *it = &items[i];
	quad(z > 1.05 && it->full ? it->full : it->fit, x, y, w, h);
}

static void overlay(int page) {
	if (page != 1) return;
	if (cur < n_items && !items[cur].fit && !items[cur].fit_asked && !items[cur].broken)
		want_pictures();	/* (the first frame: the window's size is known now) */
	double across = zmc.width + 16;
	draw_one(cur, strip_dx, zoom, pan_x, pan_y);
	if (strip_dx > 0) draw_one(cur - 1, strip_dx - across, 1, 0, 0);
	if (strip_dx < 0) draw_one(cur + 1, strip_dx + across, 1, 0, 0);
}

/* ---- moving it ------------------------------------------------------------------ */

/* how far the picture may move from the middle at a zoom, points */
static void pan_limits(double z, double *mx, double *my) {
	double bw = zmc.width, bh = zmc.height;
	base_size(cur, &bw, &bh);
	*mx = fmax(0, (bw * z - zmc.width) / 2);
	*my = fmax(0, (bh * z - zmc.height) / 2);
}

static double clampd(double v, double lo, double hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static double ease(double t) {		/* Windows Phone's exponential out */
	return 1 - pow(1 - t, 3);
}

static void glide_tick(void) {
	double t = (zmc_now_ms() - glide_start) / 250.0;
	if (t >= 1) {
		t = 1;
		gliding = false;
		zmc_on_frame(NULL);
	}
	double e = ease(t);
	strip_dx = g_dx0 + (g_dx1 - g_dx0) * e;
	zoom = g_z0 + (g_z1 - g_z0) * e;
	pan_x = g_px0 + (g_px1 - g_px0) * e;
	pan_y = g_py0 + (g_py1 - g_py0) * e;
	if (!gliding && glide_step) {
		cur += glide_step;
		glide_step = 0;
		strip_dx = 0;
		zoom = 1;
		pan_x = pan_y = 0;
		want_pictures();
	}
	if (!gliding) want_full();
	zmc_present();
}

static void glide_to(double dx, double z, double px, double py, int step) {
	g_dx0 = strip_dx; g_dx1 = dx;
	g_z0 = zoom; g_z1 = z;
	g_px0 = pan_x; g_px1 = px;
	g_py0 = pan_y; g_py1 = py;
	glide_step = step;
	glide_start = zmc_now_ms();
	gliding = true;
	zmc_on_frame(glide_tick);
}

/* a zoom of z with the picture's point under (ax, ay) kept there */
static void zoom_about(double z, double ax, double ay, double z0, double px0, double py0,
		double *px, double *py) {
	double cx = zmc.width / 2 + px0, cy = zmc.height / 2 + py0;	/* its centre */
	*px = ax - (ax - cx) * z / z0 - zmc.width / 2;
	*py = ay - (ay - cy) * z / z0 - zmc.height / 2;
}

static struct finger { int id; double x, y; bool down; } fingers[2];
static double t_x0, t_y0, t_lastx, t_vx;
static uint32_t t_down, t_last, last_tap;
static double last_tap_x, last_tap_y;
static bool t_moved, pinching;
static double p_d0, p_z0, p_px0, p_py0, p_ax, p_ay;
static double d_px0, d_py0, d_dx0;

static double fdist(void) {
	return hypot(fingers[0].x - fingers[1].x, fingers[0].y - fingers[1].y);
}

static void pinch_start(void) {
	pinching = true;
	p_d0 = fmax(10, fdist());
	p_z0 = zoom;
	p_px0 = pan_x;
	p_py0 = pan_y;
	p_ax = (fingers[0].x + fingers[1].x) / 2;
	p_ay = (fingers[0].y + fingers[1].y) / 2;
}

static void settle(void) {
	/* back inside what the picture allows, and on a picture */
	double z = clampd(zoom, 1, MAX_ZOOM), mx, my;
	pan_limits(z, &mx, &my);
	double px = pan_x, py = pan_y;
	if (z != zoom) zoom_about(z, p_ax, p_ay, zoom, pan_x, pan_y, &px, &py);
	glide_to(0, z, clampd(px, -mx, mx), clampd(py, -my, my), 0);
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	if (zmc.page != 1) return false;
	int f = -1;
	for (int i = 0; i < 2; i++) if (fingers[i].down && fingers[i].id == id) f = i;
	if (phase == 0) {
		if (f < 0) for (int i = 0; i < 2; i++) if (!fingers[i].down) { f = i; break; }
		if (f < 0) return false;
		if (gliding) {
			gliding = false;
			zmc_on_frame(NULL);
			if (glide_step) {	/* caught on its way: let it arrive */
				cur += glide_step;
				glide_step = 0;
				strip_dx = 0;
				zoom = 1;
				pan_x = pan_y = 0;
				want_pictures();
			}
		}
		fingers[f] = (struct finger){ id, x, y, true };
		int n = fingers[0].down + fingers[1].down;
		if (n == 2) {
			pinch_start();
			t_moved = true;
		} else {
			t_x0 = t_lastx = x;
			t_y0 = y;
			t_down = t_last = time;
			t_vx = 0;
			t_moved = false;
			d_px0 = pan_x;
			d_py0 = pan_y;
			d_dx0 = strip_dx;
		}
		return true;
	}
	if (f < 0) return true;
	if (phase == 1) {
		fingers[f].x = x;
		fingers[f].y = y;
		if (pinching && fingers[0].down && fingers[1].down) {
			double z = p_z0 * fdist() / p_d0;
			z = clampd(z, 0.6, MAX_ZOOM * 1.3);
			double ax = (fingers[0].x + fingers[1].x) / 2, ay = (fingers[0].y + fingers[1].y) / 2;
			double px, py;
			zoom_about(z, p_ax, p_ay, p_z0, p_px0, p_py0, &px, &py);
			pan_x = px + (ax - p_ax);
			pan_y = py + (ay - p_ay);
			zoom = z;
			strip_dx = 0;
		} else if (!pinching) {
			if (hypot(x - t_x0, y - t_y0) > 8) t_moved = true;
			if (!t_moved) return true;
			double mx, my;
			pan_limits(zoom, &mx, &my);
			if (zoom > 1.02) {
				pan_x = clampd(d_px0 + x - t_x0, -mx, mx);
				pan_y = clampd(d_py0 + y - t_y0, -my, my);
			} else {
				double dx = d_dx0 + x - t_x0;
				/* nothing beyond the ends: it gives a little and comes back */
				if ((dx > 0 && cur == 0) || (dx < 0 && cur == n_items - 1)) dx /= 3;
				strip_dx = dx;
			}
			if (time != t_last) t_vx = (x - t_lastx) / (double)(time - t_last);
			t_lastx = x;
			t_last = time;
		}
		zmc_present();
		return true;
	}
	/* lifted (2) or taken away (3) */
	fingers[f].down = false;
	int left = fingers[0].down + fingers[1].down;
	if (pinching) {
		if (left == 0) {
			pinching = false;
			want_full();
			settle();
		} else {
			/* one finger stays: it moves the picture from here */
			int o = fingers[0].down ? 0 : 1;
			t_x0 = t_lastx = fingers[o].x;
			t_y0 = fingers[o].y;
			d_px0 = pan_x;
			d_py0 = pan_y;
			d_dx0 = strip_dx;
			pinching = false;
			t_moved = true;
			t_vx = 0;
		}
		return true;
	}
	if (phase == 3) {
		settle();
		return true;
	}
	if (!t_moved) {
		uint32_t now = zmc_now_ms();
		if (now - last_tap < 300 && hypot(x - last_tap_x, y - last_tap_y) < 40) {
			/* a double tap: in to 2.5 about it, or back out */
			last_tap = 0;
			double z = zoom > 1.05 ? 1 : 2.5, px = 0, py = 0, mx, my;
			if (z > 1) {
				zoom_about(z, x, y, zoom, pan_x, pan_y, &px, &py);
				pan_limits(z, &mx, &my);
				px = clampd(px, -mx, mx);
				py = clampd(py, -my, my);
			}
			glide_to(0, z, px, py, 0);
			want_full();
			if (z > 1) {
				struct item *it = &items[cur];
				if (!it->full && !it->full_asked && !it->broken) {
					it->full_asked = true;
					ask(cur, K_FULL, FULL_PX, FULL_PX);
				}
			}
		} else {
			last_tap = now;
			last_tap_x = x;
			last_tap_y = y;
		}
		return true;
	}
	if (zoom <= 1.02) {
		/* across far enough, or flicked: the next one */
		double across = zmc.width + 16;
		int step = 0;
		if ((strip_dx < -zmc.width / 4 || t_vx < -0.5) && cur < n_items - 1) step = 1;
		else if ((strip_dx > zmc.width / 4 || t_vx > 0.5) && cur > 0) step = -1;
		if (step) {
			want_index = cur + step;
			glide_to(-step * across, 1, 0, 0, step);
		} else {
			glide_to(0, 1, 0, 0, 0);
		}
		return true;
	}
	settle();
	return true;
}

/* ---- the app --------------------------------------------------------------------- */

/* ---- choosing one for another app ------------------------------------------------- */

static void pick_done(const char *path) {
	if (path) {
		char tmp[PATH_MAX + 8];
		snprintf(tmp, sizeof(tmp), "%s.new", pick_file);
		FILE *f = fopen(tmp, "w");
		if (f) {
			fprintf(f, "%s\n", path);
			if (fclose(f) == 0) rename(tmp, pick_file);
			else unlink(tmp);
		}
	}
	const char *run = getenv("XDG_RUNTIME_DIR");
	char ctl[PATH_MAX];
	snprintf(ctl, sizeof(ctl), "%s/ztmetro.ctl", run ? run : "/tmp");
	int fd = open(ctl, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		char line[200];
		int n = snprintf(line, sizeof(line), "focus %s\n", pick_app);
		if (n > 0 && n < (int)sizeof(line) && write(fd, line, (size_t)n) != n) {
		}
		close(fd);
	}
	zmc_quit();
}

static void open_item(int i) {
	cur = i;
	zoom = 1;
	pan_x = pan_y = strip_dx = 0;
	want_pictures();
	zmc_go(1, 1);
}

static void menu_set(int i) {
	menu_for = i;
	zmc_list_freeze(i >= 0);	/* the menu lies over the grid where it stands */
}

/* ztshare's list for the picture: where it can go (Messaging, Android
 * apps); forked twice, nobody here waits for it */
static void share(const char *path) {
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			setsid();
			int null = open("/dev/null", O_RDWR | O_CLOEXEC);
			if (null >= 0) { dup2(null, STDIN_FILENO); dup2(null, STDOUT_FILENO); dup2(null, STDERR_FILENO); }
			execlp("ztshare", "ztshare", path, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
}

static bool hold(int action, int arg) {
	if (zmc.page == 0 && !pick_file && action == ACT_ITEM && arg >= 0 && arg < n_items && menu_for < 0) {
		menu_set(arg);
		return true;
	}
	return false;
}

static void activate(int action, int arg) {
	if (action == ACT_MENU) {
		int i = menu_for;
		menu_set(-1);
		if (i >= 0 && i < n_items && arg == 0) share(items[i].path);
		return;
	}
	if (action == ACT_MENU_CLOSE) { menu_set(-1); return; }
	if (action == ACT_ITEM && arg >= 0 && arg < n_items) {
		if (pick_file) pick_done(items[arg].path);
		else open_item(arg);
	}
}

static void arrived(int page) {
	if (page == 1) {
		zmc.page_solid = true;
		zmc.page_rgb = 0x000000;
		want_pictures();
		zmc_present();
	}
}

static bool back(void) {
	if (pick_file) { pick_done(NULL); return true; }
	if (menu_for >= 0) { menu_set(-1); zmc_redraw(); return true; }
	if (zmc.page == 1 && !from_file) {
		zmc.page_solid = false;
		gliding = false;
		zmc_on_frame(NULL);
		zmc_list_show(0, cur / COLS);
		zmc_go(0, -1);
		return true;
	}
	return false;
}

static void resized(void) {
	gliding = false;
	zmc_on_frame(NULL);
	glide_step = 0;
	strip_dx = 0;
	zoom = 1;
	pan_x = pan_y = 0;
	if (zmc.page == 1) want_pictures();
	grid_rev++;
}

static const struct zmc_app photos = {
	.app_id = "ztphotos", .title = "Photos", .caps = "PHOTOS",
	.render = render, .activate = activate, .back = back, .arrived = arrived, .hold = hold,
	.overlay = overlay, .touch = touch, .multitouch = true, .resized = resized,
};

/* ---- the Start tile's picture (ztphotos --tile) ------------------------------------
 *
 * Run by the shell each time the Photos tile has turned back to its front:
 * one of the pictures (at random, not the last one again) made the tile's
 * size once, in the cache, and handed to the tile as a signal
 * ($XDG_RUNTIME_DIR/ztos-live/ztphotos, "image="), so the tile's next turn
 * shows it. With no pictures the signal goes, and the tile keeps still. */
#define TILE_PX 720		/* the short side of the tile's copy, pixels */

static int tile_next(void) {
	if (nice(15) < 0) { /* (as it is) */ }
	const char *run = getenv("XDG_RUNTIME_DIR");
	char live_dir[PATH_MAX], live[PATH_MAX + 16], tmp[PATH_MAX + 64], last_path[PATH_MAX + 16];
	snprintf(live_dir, sizeof(live_dir), "%s/ztos-live", run && run[0] ? run : "/tmp");
	snprintf(live, sizeof(live), "%s/ztphotos", live_dir);
	snprintf(last_path, sizeof(last_path), "%s/tile-last", cache_dir);
	scan_all();
	if (n_items == 0) {
		unlink(live);
		return 0;
	}
	char last[PATH_MAX] = "";
	FILE *f = fopen(last_path, "r");
	if (f) {
		if (!fgets(last, sizeof(last), f)) last[0] = 0;
		last[strcspn(last, "\n")] = 0;
		fclose(f);
	}
	srand((unsigned)time(NULL) ^ (unsigned)getpid());
	/* a few tries: a picture that will not open is passed over */
	for (int tries = 0; tries < 6; tries++) {
		int i = rand() % n_items;
		if (n_items > 1 && !strcmp(items[i].path, last)) i = (i + 1) % n_items;
		uint64_t h = 1469598103934665603ull;
		for (const char *c = items[i].path; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211ull;
		h = (h ^ (uint64_t)items[i].mtime) * 1099511628211ull;
		char copy[PATH_MAX + 48];
		snprintf(copy, sizeof(copy), "%s/tile-%016llx.jpg", cache_dir, (unsigned long long)h);
		if (access(copy, R_OK) != 0) {
			int w = 0, hh = 0;
			if (!gdk_pixbuf_get_file_info(items[i].path, &w, &hh) || w <= 0 || hh <= 0) continue;
			double k = (double)TILE_PX / (w < hh ? w : hh);
			if (k > 1) k = 1;
			GdkPixbuf *pb = load_box(items[i].path, fmax(1, w * k), fmax(1, hh * k));
			if (!pb) pb = load_box(items[i].path, fmax(1, hh * k), fmax(1, w * k));
			if (!pb) continue;
			if (gdk_pixbuf_get_has_alpha(pb)) {
				/* (JPEG has none: a transparent one on black) */
				GdkPixbuf *flat = gdk_pixbuf_composite_color_simple(pb, gdk_pixbuf_get_width(pb),
					gdk_pixbuf_get_height(pb), GDK_INTERP_NEAREST, 255, 16, 0, 0);
				g_object_unref(pb);
				pb = flat;
				if (!pb) continue;
			}
			snprintf(tmp, sizeof(tmp), "%s.new", copy);
			bool saved = gdk_pixbuf_save(pb, tmp, "jpeg", NULL, "quality", "85", NULL);
			g_object_unref(pb);
			if (!saved || rename(tmp, copy) != 0) { unlink(tmp); continue; }
		}
		mkdir(live_dir, 0700);
		snprintf(tmp, sizeof(tmp), "%s.new", live);
		f = fopen(tmp, "w");
		if (!f) return 1;
		fprintf(f, "image=%s\n", copy);
		if (fclose(f) != 0 || rename(tmp, live) != 0) { unlink(tmp); return 1; }
		f = fopen(last_path, "w");
		if (f) { fprintf(f, "%s\n", items[i].path); fclose(f); }
		return 0;
	}
	return 1;
}

int main(int argc, char **argv) {
	const char *home = getenv("HOME");
	if (!home) home = ".";
	bool tile = false;
	const char *file = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			printf("usage: ztphotos [FILE | --pick FILE APP | --tile]\n");
			return 0;
		}
		if (!strcmp(argv[i], "--tile")) {
			tile = true;
			continue;
		}
		if (!strcmp(argv[i], "--pick") && i + 2 < argc && argv[i + 2][0] &&
				strspn(argv[i + 2], "abcdefghijklmnopqrstuvwxyz0123456789.-_") == strlen(argv[i + 2])) {
			pick_file = argv[i + 1];
			pick_app = argv[i + 2];
			i += 2;
			continue;
		}
		file = argv[i];
		if (!strncmp(file, "file://", 7)) file += 7;
	}
	snprintf(cache_dir, sizeof(cache_dir), "%s/.cache/ztphotos", home);
	char parent[PATH_MAX];
	snprintf(parent, sizeof(parent), "%s/.cache", home);
	mkdir(parent, 0700);
	mkdir(cache_dir, 0700);
	if (tile) return tile_next();
	int first = 0;
	if (file && !pick_file) {
		char *real = realpath(file, NULL);
		if (!real) {
			fprintf(stderr, "ztphotos: %s: %s\n", file, strerror(errno));
			return 1;
		}
		/* its folder's pictures, newest first, as the grid has them */
		char dir[PATH_MAX];
		snprintf(dir, sizeof(dir), "%s", real);
		char *slash = strrchr(dir, '/');
		if (slash && slash != dir) *slash = 0;
		else snprintf(dir, sizeof(dir), "/");
		scan(dir, 0);
		qsort(items, n_items, sizeof(items[0]), newest_first);
		for (int i = 0; i < n_items; i++) {
			if (!strcmp(items[i].path, real)) cur = i + 1;
		}
		if (!cur) {	/* not a name it knows as a picture: on its own */
			for (int i = 0; i < n_items; i++) free(items[i].path);
			n_items = 0;
			struct stat st;
			add(real, stat(real, &st) == 0 ? st.st_mtime : 0);
			cur = 1;
		}
		cur--;
		free(real);
		from_file = true;
		first = 1;
	} else {
		scan_all();
		zmc_every(2000, look_again);
	}
	if (pipe2(done_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return 1;
	fcntl(done_pipe[1], F_SETFL, 0);	/* the worker waits for room */
	pthread_t t;
	pthread_create(&t, NULL, worker, NULL);
	zmc_watch_fd(done_pipe[0], job_done, NULL);
	if (from_file) {
		zmc.page_solid = true;
		zmc.page_rgb = 0x000000;
	}
	return zmc_run(&photos, first);
}
