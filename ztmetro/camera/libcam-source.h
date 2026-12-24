/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The cameras libcamera knows, as DMA-BUFs for the GPU: what ztcamera.c sees of
 * libcam-source.cpp. */
#ifndef LIBCAM_SOURCE_H
#define LIBCAM_SOURCE_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
bool lc_present(void);			/* any camera at all */
bool lc_open(bool front);		/* the viewfinder started */
void lc_close(void);
const char *lc_name(void);		/* the sensor's */
/* the viewfinder at the photo's size (full) or the video's (1600x1200), the
 * stream started again; every lc_frame given before is gone afterwards */
bool lc_view(bool full);
#define LC_BUFS 6
struct lc_frame {
	int index;			/* 0 .. LC_BUFS - 1: the same memory every time */
	int fd, w, h, stride;		/* as the sensor lies */
	uint32_t fourcc;
	int turn;			/* clockwise, to bring it upright */
	bool mirror;			/* left for right, once upright */
};
/* The newest frame, the caller's until two later ones are given; NULL: none since. */
const struct lc_frame *lc_next(void);
/* where a given frame's pixels can be read (fourcc: XRGB8888, BGRA in memory) */
const uint8_t *lc_pixels(const struct lc_frame *f);
/* every frame, as it comes, on libcamera's own thread (for recording: the
 * screen's tick would miss some); NULL stops it. The pixels are good for the
 * call only. */
void lc_tap(void (*fn)(const uint8_t *px, void *arg), void *arg);
/* readable (an eventfd) whenever a new frame is ready for lc_next */
int lc_wake_fd(void);
unsigned lc_count(void);			/* frames the camera has given since it started */
void lc_focus(void);			/* look for the focus again */
/* the focus dial: 0 auto, 1 macro, 2 normal, 3 infinity (a lens held there) */
void lc_lens(int setting);
/* A photo at the sensor's full size, upright BGRA, malloc'ed. Every lc_frame
 * given before is gone afterwards. */
uint8_t *lc_photo(int *w, int *h, int *stride);
#ifdef __cplusplus
}
#endif
#endif
