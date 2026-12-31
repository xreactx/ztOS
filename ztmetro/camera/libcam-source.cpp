// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztCamera's pictures through libcamera, for phones whose cameras have mainline
 * drivers (the OnePlus 6T first). libcamera's software ISP does the colours,
 * the white balance and the exposure; this turns the frames upright, mirrors
 * the front camera's, and moves the lens: the software ISP has no autofocus.
 */
#include "libcam-source.h"

#include <algorithm>
#include <sys/eventfd.h>
#include <unistd.h>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <libcamera/libcamera.h>

using namespace libcamera;

namespace {

/* 4:3 like the sensors: a smaller one gets a cropped mode, with a short
 * exposure at most */
const Size VIEW(1600, 1200);
const Size FULL(4640, 3480);

const int LENS_MAX = 2047, LENS_COARSE = 128, LENS_FINE = 32;
const int LENS_SETTLE = 2;	/* frames at a position before it is scored: the first after a move is
				 * the one exposed while the lens moved, the second is clean */

struct Mapped { uint8_t *data; size_t len; };

struct Source {
	std::unique_ptr<CameraManager> manager;
	std::shared_ptr<Camera> camera;
	std::unique_ptr<CameraConfiguration> config;
	std::unique_ptr<FrameBufferAllocator> buffers;
	std::vector<std::unique_ptr<Request>> requests;
	std::map<const FrameBuffer *, Mapped> maps;
	std::string name;
	bool front = false, swap = false, running = false;
	int rotation = 0;		/* clockwise, to bring a frame upright */
	int w = 0, h = 0, stride = 0;	/* as the sensor gives it */

	std::mutex lock;
	std::condition_variable came;
	lc_frame frames[LC_BUFS] = {};
	Request *ready = nullptr;	/* newest, not given out yet */
	Request *given[2] = {};		/* on the screen, and the one before it */
	unsigned seq = 0;
	double level = 0;		/* mean green of the newest */
	bool hold = false;		/* a photo: the lens stays */

	int lens = -1;
	enum { AF_OFF, AF_WAIT, AF_SWEEP, AF_REFINE, AF_HOLD } af = AF_OFF;
	int pos = 0, best = 0, lo = 0, hi = 0, wait = 0, low = 0;
	double score = 0, held = 0;
	void (*tap)(const uint8_t *, void *) = nullptr;
	void *tap_arg = nullptr;
	int fixed = -1;			/* a lens position the focus dial holds, or -1: autofocus */
} s;

/* The viewfinder at the photo's own size (2026-12-24): a photo is then the
 * newest frame, at once, with no second stream. Starting one for each photo
 * took up to 3 s, and its 19 MB buffers, taken from and given back to the
 * contiguous memory between photos, broke it up until after a few photos
 * none could be had at all ("dma-heap allocation failure"). The sensor runs
 * at its full 2592x1940 either way; ZTCAMERA_VIEW=small: the old 1600x1200. */
bool view_full() {
	static int full = -1;
	if (full < 0) {
		const char *v = getenv("ZTCAMERA_VIEW");
		full = !(v && !strcmp(v, "small"));
	}
	return full;
}

Size still_size() {
	return s.name == "imx371" ? Size(2320, 1740) : FULL;
}

Size view_size() {
	return view_full() ? still_size() : VIEW;
}

/* where the focus dial's macro, normal and infinity hold the lens: the motor's
 * range is 0 (far) .. LENS_MAX (near) */
const int LENS_AT[4] = { -1, 1800, 560, 40 };

int upright_w() { return s.rotation % 180 ? s.h : s.w; }
int upright_h() { return s.rotation % 180 ? s.w : s.h; }

void lens_move(int pos) {
	v4l2_control c = {};
	c.id = V4L2_CID_FOCUS_ABSOLUTE;
	c.value = pos;
	if (ioctl(s.lens, VIDIOC_S_CTRL, &c) != 0) {
		perror("ztcamera: lens");
	}
	s.pos = pos;
}

/* The focus motor on the sensor's own I2C bus: "imx519 16-001a", "lc898217xc 16-0072". */
int lens_open(const std::string &model) {
	std::vector<std::pair<std::string, std::string>> subdevs;
	std::string bus;
	if (DIR *d = opendir("/sys/class/video4linux")) {
		while (dirent *e = readdir(d)) {
			if (strncmp(e->d_name, "v4l-subdev", 10) != 0) {
				continue;
			}
			char text[96] = "";
			FILE *f = fopen((std::string("/sys/class/video4linux/") + e->d_name + "/name").c_str(), "r");
			if (f) {
				if (fgets(text, sizeof(text), f)) {
					text[strcspn(text, "\n")] = 0;
				}
				fclose(f);
			}
			std::string n = text;
			subdevs.push_back({ e->d_name, n });
			size_t at = n.rfind(' '), dash = n.rfind('-');
			if (n.compare(0, model.size() + 1, model + " ") == 0 && dash != n.npos && dash > at) {
				bus = n.substr(at, dash - at + 1);	/* " 16-" */
			}
		}
		closedir(d);
	}
	for (auto &[dev, n] : subdevs) {
		if (bus.empty() || n.find(bus) == n.npos) {
			continue;
		}
		int fd = open(("/dev/" + dev).c_str(), O_RDWR | O_CLOEXEC);
		v4l2_queryctrl q = {};
		q.id = V4L2_CID_FOCUS_ABSOLUTE;
		if (fd >= 0 && ioctl(fd, VIDIOC_QUERYCTRL, &q) == 0) {
			return fd;
		}
		if (fd >= 0) {
			close(fd);
		}
	}
	return -1;
}

/* Green differences in the middle of the frame, over its brightness. */
double sharpness(const uint8_t *px) {
	double d = 0, sum = 1;
	for (int y = s.h * 3 / 8; y < s.h * 5 / 8; y += 4) {
		const uint8_t *row = px + (size_t)y * s.stride;
		for (int x = s.w * 3 / 8; x < s.w * 5 / 8; x += 4) {
			const uint8_t *p = row + x * 4 + 1;
			int a = p[0] + p[4], b = p[8] + p[12];
			d += (a - b) * (a - b);
			sum += a;
		}
	}
	return d / (sum * sum) * 1e6;
}

/* Sweep, fine steps round the best, then stay until the picture softens. */
void autofocus(const uint8_t *px) {
	if (s.af == Source::AF_OFF || s.lens < 0 || s.hold || --s.wait > 0) {
		return;
	}
	if (s.af == Source::AF_WAIT) {
		s.af = Source::AF_SWEEP;
		s.lo = 0;
		s.hi = LENS_MAX;
		s.score = -1;
		lens_move(0);
		s.wait = 2 * LENS_SETTLE;	/* the longest way */
		return;
	}
	double now = sharpness(px);
	if (s.af == Source::AF_HOLD) {
		/* A third of a second apart; the sharpest seen since the lock, let go
		 * of slowly, so that one busy scene does not hold the measure up
		 * for good. Soft for about half a second: look again (it was two
		 * seconds, and in a video the picture stayed soft that long). */
		s.wait = 10;
		s.held = std::max(now, s.held * 0.97);
		s.low = now < s.held * 0.6 ? s.low + 1 : 0;
		if (s.low >= 2) {
			s.af = Source::AF_WAIT;
		}
		return;
	}
	if (now > s.score) {
		s.score = now;
		s.best = s.pos;
	}
	int next = s.pos + (s.af == Source::AF_SWEEP ? LENS_COARSE : LENS_FINE);
	if (next > s.hi) {
		if (s.af == Source::AF_SWEEP) {
			s.af = Source::AF_REFINE;
			s.lo = std::max(0, s.best - LENS_COARSE);
			s.hi = std::min(LENS_MAX, s.best + LENS_COARSE);
			s.score = -1;
			lens_move(s.lo);
			s.wait = 2 * LENS_SETTLE;
		} else {
			lens_move(s.best);
			fprintf(stderr, "ztcamera: focus at %d (%.1f)\n", s.best, s.score);
			s.af = Source::AF_HOLD;
			s.held = s.low = 0;
			s.wait = 10;
		}
		return;
	}
	lens_move(next);
	s.wait = LENS_SETTLE;
}

/* A photo upright: out of the camera's uncached memory first, then in squares,
 * as a row at a time would miss the cache all along. */
uint32_t *upright(const uint8_t *from) {
	const int W = upright_w(), H = upright_h(), N = 32;
	std::vector<uint8_t> in((size_t)s.stride * s.h);
	memcpy(in.data(), from, in.size());
	uint32_t *out = (uint32_t *)malloc((size_t)W * H * 4);
	if (!out) {
		return nullptr;
	}
	/* the sensor's pixel for (x, y): at + x * dx + y * dy, in pixels */
	const ptrdiff_t line = s.stride / 4;
	ptrdiff_t at, dx, dy;
	switch (s.rotation) {
	case 90: at = (s.h - 1) * line; dx = -line; dy = 1; break;
	case 180: at = (s.h - 1) * line + s.w - 1; dx = -1; dy = -line; break;
	case 270: at = s.w - 1; dx = line; dy = -1; break;
	default: at = 0; dx = 1; dy = line;
	}
	if (s.front) {		/* like a mirror */
		at += (W - 1) * dx;
		dx = -dx;
	}
	const uint32_t *px = (const uint32_t *)in.data();
	for (int y0 = 0; y0 < H; y0 += N) {
		for (int x0 = 0; x0 < W; x0 += N) {
			for (int y = y0; y < std::min(H, y0 + N); y++) {
				const uint32_t *p = px + at + y * dy + x0 * dx;
				uint32_t *o = out + (size_t)y * W + x0;
				for (int x = x0; x < std::min(W, x0 + N); x++, p += dx) {
					uint32_t v = *p;
					if (s.swap) {
						v = (v & 0xff00) | (v >> 16 & 0xff) | (v & 0xff) << 16;
					}
					*o++ = v | 0xff000000u;
				}
			}
		}
	}
	return out;
}

const uint8_t *pixels(Request *r) { return s.maps[r->buffers().begin()->second].data; }

void again(Request *r) {
	if (r) {
		r->reuse(Request::ReuseBuffers);
		s.camera->queueRequest(r);
	}
}

/* written once a frame is ready, so the window takes it at once rather than at
 * its next tick: a 33 ms tick against a 33.3 ms camera drops one frame in four */
int wake_fd = -1;

/* libcamera's thread */
void completed(Request *r) {
	if (r->status() == Request::RequestCancelled) {
		return;
	}
	if (r->buffers().begin()->second->metadata().status != FrameMetadata::FrameSuccess) {
		again(r);
		return;
	}
	Request *old;
	void (*tap)(const uint8_t *, void *);
	void *tap_arg;
	const uint8_t *px = pixels(r);
	{
		std::lock_guard<std::mutex> g(s.lock);
		if (s.hold) {		/* a photo: is the exposure still moving? */
			uint64_t sum = 0, n = 0;
			for (int y = s.h / 64; y < s.h; y += s.h / 32) {
				for (int x = s.w / 64; x < s.w; x += s.w / 32, n++) {
					sum += px[(size_t)y * s.stride + x * 4 + 1];
				}
			}
			s.level = (double)sum / n;
		}
		autofocus(px);
		old = s.ready;
		s.ready = r;
		s.seq++;
		tap = s.tap;
		tap_arg = s.tap_arg;
	}
	/* r stays ours until two newer frames have been given out */
	if (tap) {
		tap(px, tap_arg);
	}
	s.came.notify_all();
	if (wake_fd >= 0) {
		uint64_t one = 1;
		if (write(wake_fd, &one, sizeof(one)) < 0) {
			/* (full: the window has not read the last ones yet; it will) */
		}
	}
	again(old);
}

void stream_stop() {
	if (s.running) {
		s.camera->stop();
		s.running = false;
	}
	s.ready = s.given[0] = s.given[1] = nullptr;
	s.requests.clear();
	for (auto &[b, m] : s.maps) {
		munmap(m.data, m.len);
	}
	s.maps.clear();
	s.buffers.reset();
}

static bool stream_failed(const char *what, int err) {
	fprintf(stderr, "ztcamera: the stream did not start: %s%s%s\n", what,
		err ? ": " : "", err ? strerror(err < 0 ? -err : err) : "");
	return false;
}

static bool stream_start_with(Size size, StreamRole role, unsigned count);

/* Full-size frames are 65 MB each: as many as there is room for in the
 * camera's memory (the CMA heap, 272 MB on the 6T: 6 do not fit, 4 do), down
 * to 3. */
bool stream_start(Size size, StreamRole role) {
	unsigned want = role == StreamRole::StillCapture ? 4 : LC_BUFS;
	for (unsigned count = want; count >= 3; count--) {
		if (count < want) {
			fprintf(stderr, "ztcamera: %ux%u with %u frames\n", size.width, size.height, count);
		}
		if (stream_start_with(size, role, count)) {
			return true;
		}
		stream_stop();
		if (count == want && want > 4) count = 5;	/* (straight on to 4) */
	}
	return false;
}

static bool stream_start_with(Size size, StreamRole role, unsigned count) {
	s.config = s.camera->generateConfiguration({ role });
	if (!s.config || s.config->empty()) {
		return stream_failed("no configuration", 0);
	}
	StreamConfiguration &c = s.config->at(0);
	c.size = size;
	c.pixelFormat = formats::XRGB8888;
	c.bufferCount = count;
	if (s.config->validate() == CameraConfiguration::Invalid) {
		return stream_failed("configuration invalid", 0);
	}
	if (int e = s.camera->configure(s.config.get())) {
		return stream_failed("configure", e);
	}
	if (c.pixelFormat == formats::XBGR8888 || c.pixelFormat == formats::ABGR8888) {
		s.swap = true;
	} else if (c.pixelFormat == formats::XRGB8888 || c.pixelFormat == formats::ARGB8888) {
		s.swap = false;
	} else {
		fprintf(stderr, "ztcamera: libcamera gives %s\n", c.toString().c_str());
		return false;
	}
	s.w = c.size.width;
	s.h = c.size.height;
	s.stride = c.stride;
	s.buffers = std::make_unique<FrameBufferAllocator>(s.camera);
	if (int e = s.buffers->allocate(c.stream()); e < 0) {
		return stream_failed("frame buffers", e);
	}
	for (const auto &b : s.buffers->buffers(c.stream())) {
		const FrameBuffer::Plane &p = b->planes()[0];
		size_t len = p.offset + (size_t)s.stride * s.h;
		void *m = mmap(nullptr, len, PROT_READ, MAP_SHARED, p.fd.get(), 0);
		if (m == MAP_FAILED || p.offset != 0) {
			perror("ztcamera: frame memory");
			return false;
		}
		s.maps[b.get()] = { (uint8_t *)m, len };
		auto r = s.camera->createRequest();
		if (!r || r->addBuffer(c.stream(), b.get()) != 0) {
			return stream_failed("request", 0);
		}
		size_t i = s.requests.size();
		if (i < LC_BUFS) {
			s.frames[i] = { (int)i, p.fd.get(), s.w, s.h, s.stride, c.pixelFormat.fourcc(),
				s.rotation, s.front };
		}
		s.requests.push_back(std::move(r));
	}
	{
		std::lock_guard<std::mutex> g(s.lock);
		s.seq = 0;
	}
	if (int e = s.camera->start()) {
		return stream_failed("start", e);
	}
	s.running = true;
	for (auto &r : s.requests) {
		s.camera->queueRequest(r.get());
	}
	fprintf(stderr, "ztcamera: %s %s, turned %d\n", s.name.c_str(), c.toString().c_str(), s.rotation);
	return true;
}

std::string model_of(const std::shared_ptr<Camera> &c) {
	return std::string(c->properties().get(properties::Model).value_or("camera"));
}

bool is_front(const std::shared_ptr<Camera> &c) {
	return c->properties().get(properties::Location).value_or(properties::CameraLocationExternal) ==
		properties::CameraLocationFront;
}

} /* namespace */

bool lc_present(void) {
	if (!s.manager) {
		s.manager = std::make_unique<CameraManager>();
		if (s.manager->start() != 0) {
			s.manager.reset();
			return false;
		}
	}
	return !s.manager->cameras().empty();
}

/* The first on that side: the main one, as the device tree lists them. */
bool lc_open(bool front) {
	lc_close();
	if (!lc_present()) {
		return false;
	}
	for (const auto &c : s.manager->cameras()) {
		if (is_front(c) == front) {
			s.camera = c;
			break;
		}
	}
	if (!s.camera || s.camera->acquire() != 0) {
		s.camera.reset();
		return false;
	}
	s.name = model_of(s.camera);
	s.front = front;
	/* the kernel's angle is counter-clockwise */
	s.rotation = (360 - s.camera->properties().get(properties::Rotation).value_or(0)) % 360;
	s.camera->requestCompleted.connect(completed);
	/* (a front camera's is fixed: the lens on its bus is the rear one's) */
	s.lens = front ? -1 : lens_open(s.name);
	s.hold = false;
	s.af = s.lens >= 0 && s.fixed < 0 ? Source::AF_WAIT : Source::AF_OFF;
	s.wait = 15;		/* the exposure first */
	if (s.lens >= 0 && s.fixed >= 0) {
		lens_move(s.fixed);
	}
	/* (the last camera's frames can take a moment to be given back) */
	bool started = false;
	for (int tries = 0; tries < 4 && !started; tries++) {
		if (tries) std::this_thread::sleep_for(std::chrono::milliseconds(250));
		started = stream_start(view_size(), StreamRole::Viewfinder) ||
			(view_size() != VIEW && stream_start(VIEW, StreamRole::Viewfinder));
	}
	if (!started) {
		lc_close();
		return false;
	}
	return true;
}

void lc_close(void) {
	if (s.camera) {
		stream_stop();
		s.camera->requestCompleted.disconnect(completed);
		s.camera->release();
		s.camera.reset();
	}
	if (s.lens >= 0) {
		close(s.lens);
		s.lens = -1;
	}
}

const char *lc_name(void) { return s.name.c_str(); }

bool lc_view(bool full) {
	if (!s.camera) {
		return false;
	}
	full = full && view_full();
	stream_stop();
	if (stream_start(full ? still_size() : VIEW, StreamRole::Viewfinder)) {
		return true;
	}
	/* (no memory for the large one: the small one, and photos the old way) */
	return full && stream_start(VIEW, StreamRole::Viewfinder);
}

const lc_frame *lc_next(void) {
	Request *now, *done;
	{
		std::lock_guard<std::mutex> g(s.lock);
		if (!s.ready) {
			return nullptr;
		}
		now = s.ready;
		s.ready = nullptr;
		done = s.given[1];
		s.given[1] = s.given[0];
		s.given[0] = now;
	}
	again(done);
	for (size_t i = 0; i < s.requests.size() && i < LC_BUFS; i++) {
		if (s.requests[i].get() == now) {
			return &s.frames[i];
		}
	}
	return nullptr;
}

const uint8_t *lc_pixels(const lc_frame *f) {
	if (!f || f->index < 0 || (size_t)f->index >= s.requests.size()) {
		return nullptr;
	}
	return pixels(s.requests[f->index].get());
}

void lc_tap(void (*fn)(const uint8_t *px, void *arg), void *arg) {
	std::lock_guard<std::mutex> g(s.lock);
	s.tap = fn;
	s.tap_arg = arg;
}

unsigned lc_count(void) {
	std::lock_guard<std::mutex> g(s.lock);
	return s.seq;
}

void lc_lens(int setting) {
	std::lock_guard<std::mutex> g(s.lock);
	s.fixed = setting > 0 && setting < 4 ? LENS_AT[setting] : -1;
	if (s.lens < 0) {
		return;
	}
	if (s.fixed >= 0) {
		s.af = Source::AF_OFF;
		lens_move(s.fixed);
	} else {
		s.af = Source::AF_WAIT;
		s.wait = 0;
	}
}

void lc_focus(void) {
	std::lock_guard<std::mutex> g(s.lock);
	if (s.lens >= 0 && s.fixed < 0) {
		s.af = Source::AF_WAIT;
		s.wait = 0;
	}
}

uint8_t *lc_photo(int *w, int *h, int *stride) {
	if (!s.camera) {
		return nullptr;
	}
	if (view_full() && s.running && s.w >= 2000) {
		/* the viewfinder is the photo: the next frame, focused if it was looking */
		std::unique_lock<std::mutex> g(s.lock);
		int frames = 1;
		if (s.lens >= 0 && (s.af == Source::AF_SWEEP || s.af == Source::AF_REFINE)) {
			lens_move(s.best);
			s.af = Source::AF_OFF;
			s.wait = 15;
			frames = 3;	/* (the lens moving: a frame or two to get there) */
		}
		unsigned want = s.seq + frames;
		auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
		s.came.wait_until(g, until, [&] { return s.seq >= want; });
		Request *shot = s.ready;
		s.ready = nullptr;
		g.unlock();
		if (!shot) {
			fprintf(stderr, "ztcamera: no frame for the photo\n");
			return nullptr;
		}
		*w = upright_w();
		*h = upright_h();
		*stride = *w * 4;
		uint8_t *out = (uint8_t *)upright(pixels(shot));
		again(shot);
		{
			std::lock_guard<std::mutex> g2(s.lock);
			if (s.lens >= 0 && s.fixed < 0 && s.af == Source::AF_OFF) s.af = Source::AF_WAIT;
		}
		return out;
	}
	{
		std::lock_guard<std::mutex> g(s.lock);
		s.hold = true;
		if (s.lens >= 0 && (s.af == Source::AF_SWEEP || s.af == Source::AF_REFINE)) {
			lens_move(s.best);
		}
	}
	stream_stop();
	uint8_t *out = nullptr;
	/* (a quarter of the pixels of a Quad Bayer sensor: more would be made up) */
	/* (now and then the sensor's full size does not start at the first try,
	 * straight after the viewfinder stops: three tries, a moment apart) */
	bool started = false;
	for (int tries = 0; tries < 3 && !started; tries++) {
		if (tries) {
			stream_stop();
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
		}
		started = stream_start(still_size(), StreamRole::StillCapture);
	}
	if (started) {
		/* the exposure finds itself again: until it stays, or two seconds */
		std::unique_lock<std::mutex> g(s.lock);
		auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
		double last = -1;
		int still = 0;
		unsigned seen = 0;
		while (still < 3 && s.came.wait_until(g, until, [&] { return s.seq != seen; })) {
			seen = s.seq;
			still = seen > 4 && std::fabs(s.level - last) < 1.5 ? still + 1 : 0;
			last = s.level;
		}
		Request *shot = s.ready;
		s.ready = nullptr;
		g.unlock();
		if (!shot) fprintf(stderr, "ztcamera: no full-size frame came\n");
		if (shot) {
			*w = upright_w();
			*h = upright_h();
			*stride = *w * 4;
			out = (uint8_t *)upright(pixels(shot));
		}
	}
	stream_stop();
	{
		std::lock_guard<std::mutex> g(s.lock);
		s.hold = false;
		if (s.af == Source::AF_SWEEP || s.af == Source::AF_REFINE) {
			s.af = Source::AF_WAIT;
		}
		s.wait = 15;
	}
	if (!stream_start(view_size(), StreamRole::Viewfinder)) {
		fprintf(stderr, "ztcamera: the viewfinder did not come back\n");
	}
	return out;
}

int lc_wake_fd(void) {
	if (wake_fd < 0) {
		wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	}
	return wake_fd;
}
