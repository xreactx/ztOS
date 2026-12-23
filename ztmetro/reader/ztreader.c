// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * PDF Reader: a PDF's pages one under another, as wide as the screen, on dark
 * grey. One finger scrolls (and flicks), two fingers zoom in and out (a double
 * tap too), and a zoomed page moves both ways under the finger.
 *
 *   ztreader            the PDFs in ~/Documents, ~/Downloads and home
 *   ztreader FILE       FILE; back closes it (Files opens PDFs this way)
 *
 * Pages are drawn by poppler on a thread of their own, which alone touches the
 * document once it is open. Each page near the screen is held at the screen's
 * width; zoomed in, the screen's worth of it is drawn again sharp once the
 * fingers stop (until then the page as held is stretched).
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "zrnmetrogpu.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <poppler.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_FILES 500
#define MAX_PAGES 5000
#define PAGE_GAP 8.0		/* points between pages */
#define MAX_ZOOM 5.0
#define HELD 4			/* pages held at once */
#define BACKDROP 0x2b2b2b
enum { ACT_FILE = 1 };

/* ---- the PDFs to choose from ---------------------------------------------------- */

struct pdf { char *path; time_t mtime; off_t size; };
static struct pdf pdfs[MAX_FILES];
static int n_pdfs;

static bool is_pdf(const char *name) {
	const char *dot = strrchr(name, '.');
	return dot && !strcasecmp(dot, ".pdf");
}

static void scan(const char *dir, int depth) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && n_pdfs < MAX_FILES) {
		if (e->d_name[0] == '.') continue;
		char path[PATH_MAX];
		if (snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) continue;
		struct stat st;
		if (stat(path, &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth > 0) scan(path, depth - 1);
		} else if (S_ISREG(st.st_mode) && is_pdf(e->d_name)) {
			char *p = strdup(path);
			if (p) pdfs[n_pdfs++] = (struct pdf){ p, st.st_mtime, st.st_size };
		}
	}
	closedir(d);
}

static int newest_first(const void *a, const void *b) {
	const struct pdf *x = a, *y = b;
	if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
	return strcmp(x->path, y->path);
}

/* ---- the open document ------------------------------------------------------------- */

/* the document and its pages' sizes change only under doc_lock, which the
 * worker holds while it draws; a job for an older document is dropped */
static pthread_mutex_t doc_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned doc_gen;
static PopplerDocument *doc;
static int n_pages;
static double *page_w, *page_h;	/* PDF points */
static double *page_y;		/* layout points, at zoom 1: where each starts */
static double doc_h;		/* layout points */
static double layout_w;		/* the width the layout is for */
static char doc_title[256];
static char open_error[256];
static bool from_file;

struct held { int page; int width; cairo_surface_t *s; bool asked; uint32_t used; };
static struct held held[HELD];
static uint32_t held_clock;

/* the screen's worth, sharp: drawn for one zoom and place */
static cairo_surface_t *detail;
static double detail_z, detail_vx, detail_vy;
static bool detail_asked;
static unsigned detail_gen;	/* the view moved on: an answer for an older one is dropped */

enum kind { K_PAGE, K_DETAIL };
struct job {
	enum kind kind;
	int page, width;		/* K_PAGE: pixels across */
	double z, vx, vy;		/* K_DETAIL */
	int w, h, scale;
	unsigned gen, doc_gen;
	cairo_surface_t *out;
	struct job *next;
};

static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_cond = PTHREAD_COND_INITIALIZER;
static struct job *q_head;
static int done_pipe[2];

/* layout: a page is zmc.width across at zoom 1 */
static double lay_h(int i) {
	return zmc.width * page_h[i] / page_w[i];
}

static void layout(void) {
	double y = PAGE_GAP;
	for (int i = 0; i < n_pages; i++) {
		page_y[i] = y;
		y += lay_h(i) + PAGE_GAP;
	}
	doc_h = y;
	layout_w = zmc.width;
}

static void render_page(cairo_t *cr, int i, double scale) {
	PopplerPage *p = poppler_document_get_page(doc, i);
	cairo_save(cr);
	cairo_rectangle(cr, 0, 0, page_w[i] * scale, page_h[i] * scale);
	cairo_clip(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_paint(cr);
	if (p) {
		cairo_scale(cr, scale, scale);
		poppler_page_render(p, cr);
		g_object_unref(p);
	}
	cairo_restore(cr);
}

static void *worker(void *unused) {
	(void)unused;
	for (;;) {
		pthread_mutex_lock(&q_lock);
		while (!q_head) pthread_cond_wait(&q_cond, &q_lock);
		/* the newest first: what is on the screen now */
		struct job **pick = &q_head, *job;
		while ((*pick)->next) pick = &(*pick)->next;
		job = *pick;
		*pick = NULL;
		pthread_mutex_unlock(&q_lock);
		pthread_mutex_lock(&doc_lock);
		if (job->doc_gen != doc_gen || !doc) {
			job->out = NULL;
		} else if (job->kind == K_PAGE) {
			int i = job->page;
			int h = (int)ceil(job->width * page_h[i] / page_w[i]);
			cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, job->width, h);
			cairo_t *cr = cairo_create(s);
			render_page(cr, i, job->width / page_w[i]);
			cairo_destroy(cr);
			job->out = s;
		} else {
			cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24,
				job->w * job->scale, job->h * job->scale);
			cairo_t *cr = cairo_create(s);
			cairo_set_source_rgb(cr, ((BACKDROP >> 16) & 255) / 255.0,
				((BACKDROP >> 8) & 255) / 255.0, (BACKDROP & 255) / 255.0);
			cairo_paint(cr);
			cairo_scale(cr, job->scale, job->scale);
			/* screen = layout * z - v (the layout as layout() makes it,
			 * for this width: the main thread's may be for another by now) */
			double ly = PAGE_GAP;
			for (int i = 0; i < n_pages; i++) {
				double lh = job->w * page_h[i] / page_w[i];
				double top = ly * job->z - job->vy;
				ly += lh + PAGE_GAP;
				if (top > job->h || top + lh * job->z < 0) continue;
				cairo_save(cr);
				cairo_translate(cr, -job->vx, top);
				render_page(cr, i, job->w * job->z / page_w[i]);
				cairo_restore(cr);
			}
			cairo_destroy(cr);
			job->out = s;
		}
		pthread_mutex_unlock(&doc_lock);
		if (write(done_pipe[1], &job, sizeof(job)) != sizeof(job)) {
			cairo_surface_destroy(job->out);
			free(job);
		}
	}
	return NULL;
}

static void post(struct job *job) {
	pthread_mutex_lock(&q_lock);
	/* a page asked for again replaces itself; one detail at a time */
	for (struct job **j = &q_head; *j;) {
		if ((*j)->kind == job->kind && (job->kind == K_DETAIL || (*j)->page == job->page)) {
			struct job *old = *j;
			*j = old->next;
			if (old->kind == K_PAGE) {
				for (int h = 0; h < HELD; h++)
					if (held[h].page == old->page && held[h].asked && !held[h].s) held[h].asked = false;
			}
			free(old);
		} else {
			j = &(*j)->next;
		}
	}
	struct job **end = &q_head;
	while (*end) end = &(*end)->next;
	*end = job;
	pthread_cond_signal(&q_cond);
	pthread_mutex_unlock(&q_lock);
}

/* ---- where the view is ----------------------------------------------------------- */

/* screen = layout * zoom - (vx, vy) */
static double zoom = 1, vx, vy;
static double vel_y, vel_x;	/* points a millisecond: coasting */
static bool coasting;
static uint32_t coast_last;
static char badge[32];		/* "3 / 12" */
static cairo_surface_t *badge_s;
static uint32_t badge_until;
static int badge_page = -1;

static double max_vx(double z) {
	return fmax(0, zmc.width * z - zmc.width);
}

static double max_vy(double z) {
	return fmax(0, doc_h * z - zmc.height);
}

static double clampd(double v, double lo, double hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static void clamp_view(void) {
	vx = zmc.width * zoom <= zmc.width ? 0 : clampd(vx, 0, max_vx(zoom));
	vy = clampd(vy, 0, max_vy(zoom));
}

static int page_at(double layout_y) {
	int lo = 0, hi = n_pages - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (page_y[mid] <= layout_y) lo = mid;
		else hi = mid - 1;
	}
	return lo;
}

static void want_pages(void) {
	if (!n_pages) return;
	int first = page_at(vy / zoom), last = page_at((vy + zmc.height) / zoom);
	if (first > 0 && zoom <= 1.02) first--;		/* one each side, when there is room */
	if (last < n_pages - 1 && last - first < HELD - 1) last++;
	int width = zmc.width * zmc.scale;
	for (int i = first; i <= last && i - first < HELD; i++) {
		struct held *h = NULL;
		for (int k = 0; k < HELD; k++) if (held[k].page == i && held[k].width == width) h = &held[k];
		if (h) { h->used = ++held_clock; continue; }
		/* the one least lately used, outside what is wanted */
		for (int k = 0; k < HELD; k++) {
			struct held *c = &held[k];
			if (c->page >= first && c->page <= last && c->width == width) continue;
			if (!h || c->used < h->used) h = c;
		}
		if (!h) break;
		if (h->s) {
			zmg_forget(h->s);
			cairo_surface_destroy(h->s);
		}
		*h = (struct held){ .page = i, .width = width, .asked = true, .used = ++held_clock };
		struct job *job = calloc(1, sizeof(*job));
		if (!job) return;
		*job = (struct job){ .kind = K_PAGE, .page = i, .width = width, .doc_gen = doc_gen };
		post(job);
	}
}

static void detail_drop(void) {
	detail_gen++;
	detail_asked = false;
	if (detail) {
		zmg_forget(detail);
		cairo_surface_destroy(detail);
		detail = NULL;
	}
}

static void want_detail(void) {
	if (zoom <= 1.02 || detail_asked || (detail && detail_z == zoom && detail_vx == vx && detail_vy == vy))
		return;
	detail_asked = true;
	struct job *job = calloc(1, sizeof(*job));
	if (!job) return;
	*job = (struct job){ .kind = K_DETAIL, .z = zoom, .vx = vx, .vy = vy, .w = zmc.width,
		.h = zmc.height, .scale = zmc.scale, .gen = detail_gen, .doc_gen = doc_gen };
	post(job);
}

static void badge_show(void) {
	if (!n_pages) return;
	int p = page_at((vy + zmc.height / 2) / zoom);
	badge_until = zmc_now_ms() + 1500;
	if (p == badge_page && badge_s) return;
	badge_page = p;
	snprintf(badge, sizeof(badge), "%d / %d", p + 1, n_pages);
	if (badge_s) {
		zmg_forget(badge_s);
		cairo_surface_destroy(badge_s);
	}
	int s = zmc.scale;
	double w = ceil(zmc_text_width(badge, FONT_SEMIBOLD, 15)) + 28, h = 28;
	badge_s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * s, h * s);
	cairo_t *cr = cairo_create(badge_s);
	cairo_scale(cr, s, s);
	cairo_set_source_rgba(cr, 0, 0, 0, 0.7);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text_line(cr, badge, FONT_SEMIBOLD, 15, 12, 4, w - 16);
	cairo_destroy(cr);
}

static void job_done(int fd, void *unused) {
	(void)unused;
	struct job *job;
	while (read(fd, &job, sizeof(job)) == sizeof(job)) {
		if (job->doc_gen != doc_gen || !job->out) {
			cairo_surface_destroy(job->out);
			if (job->kind == K_DETAIL && job->gen == detail_gen) detail_asked = false;
		} else if (job->kind == K_PAGE) {
			struct held *h = NULL;
			for (int k = 0; k < HELD; k++)
				if (held[k].page == job->page && held[k].width == job->width && !held[k].s) h = &held[k];
			if (h) h->s = job->out;
			else cairo_surface_destroy(job->out);
		} else if (job->gen == detail_gen) {
			if (detail) {
				zmg_forget(detail);
				cairo_surface_destroy(detail);
			}
			detail = job->out;
			detail_z = job->z;
			detail_vx = job->vx;
			detail_vy = job->vy;
			detail_asked = false;
		} else {
			cairo_surface_destroy(job->out);
		}
		free(job);
		zmc_present();
	}
}

/* ---- drawing ------------------------------------------------------------------------ */

static void quad(cairo_surface_t *s, double x, double y, double w, double h, double a) {
	double c[4][3] = { { x, y, 0 }, { x + w, y, 0 }, { x, y + h, 0 }, { x + w, y + h, 0 } };
	zmc_gpu_quad(s, 0, c, a);
}

static void overlay(int page) {
	if (page != 1 || !n_pages) return;
	if (layout_w != zmc.width) {	/* (opened from Files: the first frame) */
		layout();
		clamp_view();
		want_pages();
	}
	int first = page_at(vy / zoom), last = page_at((vy + zmc.height) / zoom);
	double w = zmc.width * zoom;
	double left = w <= zmc.width ? (zmc.width - w) / 2 : -vx;
	for (int i = first; i <= last; i++) {
		double top = page_y[i] * zoom - vy, h = lay_h(i) * zoom;
		struct held *hp = NULL;
		for (int k = 0; k < HELD; k++) if (held[k].page == i && held[k].s) hp = &held[k];
		if (hp) quad(hp->s, left, top, w, h, 1);
		else zmc_gpu_rect(left, top, w, h, 1, 1, 1);
	}
	if (detail && zoom > 1.02 && fabs(detail_z - zoom) < 1e-6) {
		/* drawn for this zoom: moved by however far the view has since */
		quad(detail, detail_vx - vx, detail_vy - vy, zmc.width, zmc.height, 1);
	}
	uint32_t now = zmc_now_ms();
	if (badge_s && (int32_t)(badge_until - now) > 0) {
		double bw = cairo_image_surface_get_width(badge_s) / (double)zmc.scale;
		double bh = cairo_image_surface_get_height(badge_s) / (double)zmc.scale;
		double a = fmin(1, (badge_until - now) / 300.0);
		quad(badge_s, zmc.width - bw - 12, zmc.height - bh - 12, bw, bh, a);
	}
}

/* frames while coasting, and while the badge fades */
static void tick(void) {
	uint32_t now = zmc_now_ms();
	if (coasting) {
		double dt = now - coast_last;
		coast_last = now;
		vy += vel_y * dt;
		vx += vel_x * dt;
		double k = exp(-dt / 325.0);
		vel_y *= k;
		vel_x *= k;
		double ovy = vy, ovx = vx;
		clamp_view();
		if (ovy != vy) vel_y = 0;
		if (ovx != vx) vel_x = 0;
		if (fabs(vel_y) < 0.02 && fabs(vel_x) < 0.02) {
			coasting = false;
			want_detail();
		}
		want_pages();
		badge_show();
	}
	if (!coasting && (int32_t)(badge_until - now) <= 0) zmc_on_frame(NULL);
	zmc_present();
}

/* ---- fingers ----------------------------------------------------------------------- */

static struct finger { int id; double x, y; bool down; } fingers[2];
static double t_x0, t_y0, t_lx, t_ly, d_vx0, d_vy0;
static uint32_t t_last, last_tap;
static double last_tap_x, last_tap_y;
static bool t_moved, pinching;
static double p_d0, p_z0, p_lx, p_ly;	/* the layout point under the fingers' middle */

static void zoom_to(double z, double ax, double ay, double lx, double ly) {
	/* (lx, ly), a layout point, at (ax, ay) on the screen */
	zoom = z;
	double w = zmc.width * z;
	vx = w <= zmc.width ? 0 : lx * z - ax;
	vy = ly * z - ay;
}

static void screen_to_layout(double sx, double sy, double *lx, double *ly) {
	double w = zmc.width * zoom;
	double left = w <= zmc.width ? (zmc.width - w) / 2 : -vx;
	*lx = (sx - left) / zoom;
	*ly = (sy + vy) / zoom;
}

static void moved(void) {
	clamp_view();
	want_pages();
	badge_show();
	zmc_on_frame(tick);
	zmc_present();
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	if (zmc.page != 1) return false;
	int f = -1;
	for (int i = 0; i < 2; i++) if (fingers[i].down && fingers[i].id == id) f = i;
	if (phase == 0) {
		if (f < 0) for (int i = 0; i < 2; i++) if (!fingers[i].down) { f = i; break; }
		if (f < 0) return false;
		coasting = false;
		vel_x = vel_y = 0;
		fingers[f] = (struct finger){ id, x, y, true };
		if (fingers[0].down && fingers[1].down) {
			pinching = true;
			t_moved = true;
			p_d0 = fmax(10, hypot(fingers[0].x - fingers[1].x, fingers[0].y - fingers[1].y));
			p_z0 = zoom;
			screen_to_layout((fingers[0].x + fingers[1].x) / 2, (fingers[0].y + fingers[1].y) / 2, &p_lx, &p_ly);
		} else {
			t_x0 = t_lx = x;
			t_y0 = t_ly = y;
			t_last = time;
			d_vx0 = vx;
			d_vy0 = vy;
			t_moved = false;
		}
		return true;
	}
	if (f < 0) return true;
	if (phase == 1) {
		fingers[f].x = x;
		fingers[f].y = y;
		if (pinching && fingers[0].down && fingers[1].down) {
			double z = clampd(p_z0 * hypot(fingers[0].x - fingers[1].x, fingers[0].y - fingers[1].y) / p_d0, 1, MAX_ZOOM);
			if (z != zoom) detail_drop();
			zoom_to(z, (fingers[0].x + fingers[1].x) / 2, (fingers[0].y + fingers[1].y) / 2, p_lx, p_ly);
			moved();
		} else if (!pinching) {
			if (hypot(x - t_x0, y - t_y0) > 8) t_moved = true;
			if (!t_moved) return true;
			vx = d_vx0 - (x - t_x0);
			vy = d_vy0 - (y - t_y0);
			if (time != t_last) {
				double dt = time - t_last;
				/* (a little smoothing: one late event is no flick) */
				vel_x = 0.6 * vel_x + 0.4 * -(x - t_lx) / dt;
				vel_y = 0.6 * vel_y + 0.4 * -(y - t_ly) / dt;
			}
			t_lx = x;
			t_ly = y;
			t_last = time;
			moved();
		}
		return true;
	}
	fingers[f].down = false;
	int left = fingers[0].down + fingers[1].down;
	if (pinching) {
		if (left) {
			int o = fingers[0].down ? 0 : 1;
			t_x0 = t_lx = fingers[o].x;
			t_y0 = t_ly = fingers[o].y;
			d_vx0 = vx;
			d_vy0 = vy;
			vel_x = vel_y = 0;
		} else {
			want_detail();
		}
		pinching = false;
		return true;
	}
	if (phase == 3) return true;
	if (!t_moved) {
		uint32_t now = zmc_now_ms();
		if (now - last_tap < 300 && hypot(x - last_tap_x, y - last_tap_y) < 40) {
			last_tap = 0;
			double lx, ly;
			screen_to_layout(x, y, &lx, &ly);
			detail_drop();
			zoom_to(zoom > 1.02 ? 1 : 2, x, y, lx, ly);
			moved();
			want_detail();
		} else {
			last_tap = now;
			last_tap_x = x;
			last_tap_y = y;
			badge_show();
			zmc_on_frame(tick);
		}
		return true;
	}
	if (zmc_now_ms() - t_last > 80 || (fabs(vel_y) < 0.1 && fabs(vel_x) < 0.1)) {
		vel_x = vel_y = 0;
		want_detail();
		return true;
	}
	coasting = true;
	coast_last = zmc_now_ms();
	zmc_on_frame(tick);
	return true;
}

/* ---- opening -------------------------------------------------------------------------- */

static void forget_document(void) {
	for (int k = 0; k < HELD; k++) {
		if (held[k].s) {
			zmg_forget(held[k].s);
			cairo_surface_destroy(held[k].s);
		}
		held[k] = (struct held){ .page = -1 };
	}
	detail_drop();
}

static pthread_t worker_thread;
static bool worker_started;

static bool open_document(const char *path) {
	open_error[0] = 0;
	char *uri = g_filename_to_uri(path, NULL, NULL);
	GError *error = NULL;
	PopplerDocument *d = uri ? poppler_document_new_from_file(uri, NULL, &error) : NULL;
	g_free(uri);
	if (!d) {
		snprintf(open_error, sizeof(open_error), "This PDF can't be opened%s%s.",
			error ? ": " : "", error ? error->message : "");
		if (error) g_error_free(error);
		return false;
	}
	int n = poppler_document_get_n_pages(d);
	if (n <= 0 || n > MAX_PAGES) {
		snprintf(open_error, sizeof(open_error), "This PDF has %s pages.", n <= 0 ? "no" : "too many");
		g_object_unref(d);
		return false;
	}
	double *pw = calloc(n, sizeof(double)), *ph = calloc(n, sizeof(double)), *py = calloc(n, sizeof(double));
	if (!pw || !ph || !py) {
		free(pw); free(ph); free(py);
		g_object_unref(d);
		snprintf(open_error, sizeof(open_error), "Out of memory for this PDF.");
		return false;
	}
	for (int i = 0; i < n; i++) {
		PopplerPage *p = poppler_document_get_page(d, i);
		double w = 612, h = 792;
		if (p) {
			poppler_page_get_size(p, &w, &h);
			g_object_unref(p);
		}
		pw[i] = w > 1 ? w : 612;
		ph[i] = h > 1 ? h : 792;
	}
	char *title = poppler_document_get_title(d);
	const char *base = strrchr(path, '/');
	snprintf(doc_title, sizeof(doc_title), "%s", title && *title ? title : base ? base + 1 : path);
	g_free(title);
	pthread_mutex_lock(&doc_lock);
	if (doc) g_object_unref(doc);
	free(page_w); free(page_h); free(page_y);
	doc = d;
	page_w = pw; page_h = ph; page_y = py;
	n_pages = n;
	doc_gen++;
	pthread_mutex_unlock(&doc_lock);
	layout_w = 0;
	badge_page = -1;
	forget_document();
	zoom = 1;
	vx = vy = 0;
	if (!worker_started) {
		pthread_create(&worker_thread, NULL, worker, NULL);
		worker_started = true;
	}
	return true;
}

/* ---- the app ----------------------------------------------------------------------------- */

static double render(cairo_t *cr, int page) {
	if (page == 1) {
		zmc_set_rgb(cr, BACKDROP);
		cairo_paint(cr);
		return zmc.height;
	}
	zmc_bg(cr);
	cairo_paint(cr);
	double y = zmc_header(cr, "documents");
	if (open_error[0]) {
		zmc_fg(cr);
		y += zmc_text(cr, open_error, FONT_SEMILIGHT, 18, 12, y, zmc.width - 24) + 16;
	}
	if (!n_pdfs) {
		zmc_fg(cr);
		return y + 10 + zmc_text(cr, "There are no PDFs in Documents or Downloads yet.",
			FONT_SEMILIGHT, 20, 12, y + 10, zmc.width - 24) + 20;
	}
	for (int i = 0; i < n_pdfs; i++) {
		const char *name = strrchr(pdfs[i].path, '/');
		char detail_line[96], when[32];
		struct tm tm;
		localtime_r(&pdfs[i].mtime, &tm);
		strftime(when, sizeof(when), "%-d %b %Y", &tm);
		double kb = pdfs[i].size / 1024.0;
		if (kb < 1024) snprintf(detail_line, sizeof(detail_line), "%s · %.0f KB", when, kb);
		else snprintf(detail_line, sizeof(detail_line), "%s · %.1f MB", when, kb / 1024);
		y = zmc_entry(cr, y, name ? name + 1 : pdfs[i].path, detail_line, ACT_FILE, i);
	}
	return y + 20;
}

static int open_index = -1;	/* in the list: the document open */

static void enter_document(void) {
	if (layout_w != zmc.width) layout();
	zmc.page_solid = true;
	zmc.page_rgb = BACKDROP;
}

static void activate(int action, int arg) {
	if (action != ACT_FILE || arg < 0 || arg >= n_pdfs) return;
	if (arg != open_index) {
		if (!open_document(pdfs[arg].path)) {
			open_index = -1;
			zmc_redraw();
			return;
		}
		open_index = arg;
	}
	zmc_go(1, 1);
}

static void arrived(int page) {
	if (page == 1) {
		enter_document();
		want_pages();
		badge_show();
		zmc_on_frame(tick);
		zmc_present();
	}
}

static bool back(void) {
	if (zmc.page == 1 && !from_file) {
		coasting = false;
		zmc_on_frame(NULL);
		zmc.page_solid = false;
		zmc_go(0, -1);
		return true;
	}
	return false;
}

static void resized(void) {
	coasting = false;
	if (!n_pages) return;
	/* the same place on the page, at the new width */
	double frac = doc_h > 0 ? (vy + zmc.height / 2) / zoom / doc_h : 0;
	layout();
	zoom = 1;
	vx = 0;
	vy = frac * doc_h - zmc.height / 2;
	clamp_view();
	detail_drop();
	want_pages();
}

static const struct zmc_app reader = {
	.app_id = "ztreader", .title = "PDF Reader", .caps = "PDF READER",
	.render = render, .activate = activate, .back = back, .arrived = arrived,
	.overlay = overlay, .touch = touch, .multitouch = true, .resized = resized,
};

int main(int argc, char **argv) {
	const char *home = getenv("HOME");
	if (!home) home = ".";
	const char *file = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			printf("usage: ztreader [FILE]\n");
			return 0;
		}
		file = argv[i];
	}
	for (int k = 0; k < HELD; k++) held[k].page = -1;
	if (pipe2(done_pipe, O_CLOEXEC | O_NONBLOCK) != 0) return 1;
	fcntl(done_pipe[1], F_SETFL, 0);
	zmc_watch_fd(done_pipe[0], job_done, NULL);
	int first = 0;
	if (file) {
		char *path = NULL;
		if (!strncmp(file, "file://", 7)) path = g_filename_from_uri(file, NULL, NULL);
		char *real = realpath(path ? path : file, NULL);
		g_free(path);
		if (real && open_document(real)) {
			from_file = true;
			first = 1;
			zmc.page_solid = true;
			zmc.page_rgb = BACKDROP;
		} else if (!real) {
			snprintf(open_error, sizeof(open_error), "%s: %s", file, strerror(errno));
		}
		free(real);
	}
	if (!first) {
		char dir[PATH_MAX];
		snprintf(dir, sizeof(dir), "%s/Documents", home);
		scan(dir, 2);
		snprintf(dir, sizeof(dir), "%s/Downloads", home);
		scan(dir, 2);
		scan(home, 0);
		qsort(pdfs, n_pdfs, sizeof(pdfs[0]), newest_first);
	}
	return zmc_run(&reader, first);
}
