// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztsettings: the comprehensive settings application of ztMETRO, built on
 * ZrnMetroCore (../core), which owns the window, the motion and the widgets.
 *
 * Designed in the authentic Windows Phone 8.1 Metro aesthetic.
 * All settings pages feature 60 FPS turnstile/slide page transitions,
 * animated toggle switches, interactive sliders, and live hardware telemetry
 * for the Samsung Galaxy S9 (SM-G960N starlte, Exynos 9810, Mali-G72).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <ctype.h>
#include "../retro/dm-chrome.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "ztos-hw.h"
#include "zrnvibe.h"
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>
#include <sys/inotify.h>

#include <cairo.h>
#include <dirent.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>

#include "zrnmetrocore.h"
#include "zrnboard.h"
#include "../background-apps.h"

/* A file in the session's runtime directory: $XDG_RUNTIME_DIR, or
 * /run/user/<our UID> when whatever started us did not set it. */
static const char *runtime_file(char *out, size_t size, const char *name) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime) snprintf(out, size, "%s/%s", runtime, name);
	else snprintf(out, size, "/run/user/%u/%s", (unsigned)getuid(), name);
	return out;
}

#define MAX_NETWORKS	24
enum page {
	PAGE_MAIN,
	PAGE_THEME,
	PAGE_DISPLAY,
	PAGE_WIFI,
	PAGE_MOBILE,
	PAGE_AUDIO,
	PAGE_BATTERY,
	PAGE_CPU,
	PAGE_VM,
	PAGE_GPU,
	PAGE_KEYBOARD,
	PAGE_ABOUT,
	PAGE_PERF,
	PAGE_DEV,
	PAGE_APPS,	/* the second tab of the hub */
	PAGE_INSTALLED_APPS,
	PAGE_APP_DETAIL,
	PAGE_HAPTICS,
	PAGE_QUICK,
	PAGE_APN,
	PAGE_WIFI_JOIN,	/* a network's password, the first time */
	PAGE_WIFI_NET,	/* one network: its state, its address, forgetting it */
	PAGE_DATE,
	PAGE_BLUETOOTH,
	PAGE_ACCENTS,	/* the accent picker, full screen */
	PAGE_WALLS,	/* the background photo picker: categories, then one */
	PAGE_NAVIGATION,
	PAGE_BOOST,	/* Dynamic Boost System: RapidBoost and IntelligentBoost */
	PAGE_POWER,	/* Power Management: the category over Performance, Boost, Battery + sleep */
	PAGE_PASSCODE,	/* the lock screen's passcode (zrn-passcoded): passcodepage.h */
	PAGE_PASSCODE_ENTRY,	/* typing one: new, confirm, current */
	PAGE_PASSCODE_KEY,	/* the recovery key, shown once */
	PAGE_TOUCH,	/* touch screen: show touches, the touch map, its dead spots */
	PAGE_WALLGET,	/* background photos from open collections: wallget.h */
	PAGE_DROIDLOOM,	/* Droidloom Android runtime on/off, status and restart */
	PAGE_UPDATE,	/* phone update: ztos-update's state, check and install */
	PAGE_CORNER,	/* Apps Corner: the apps someone else may use, and starting it */
	PAGE_FIND,	/* find my phone: the word a text rings it with */
	PAGE_STORAGE,	/* storage sense: what uses the space, and clearing what is temporary */
};

enum action {
	ACT_UPDATE_CHECK = 950, ACT_UPDATE_INSTALL,
	ACT_DROIDLOOM_TOGGLE = 900, ACT_DROIDLOOM_RESTART,
	ACT_PC_TOGGLE = 800, ACT_PC_CHANGE, ACT_PC_KEY, ACT_PC_BOX, ACT_PC_SUBMIT, ACT_PC_KIND, ACT_PC_ARCHIVE,
	ACT_PC_KEY_DONE, ACT_PC_KEY_SAVE,
	ACT_RINGTONE = 700,
	ACT_APP_SELECT = 600, ACT_APP_BACKGROUND, ACT_APP_BATCH, ACT_CORNER_APP, ACT_CORNER_START,
	ACT_FIND_TOGGLE, ACT_FIND_WORD, ACT_FIND_SAVE, ACT_STORAGE_CLEAN,
	ACT_DATE_AUTO = 500, ACT_DATE_FIELD, ACT_DATE_REGION, ACT_DATE_SAVE, ACT_DATE_SYNC, ACT_DATE_LANG,
	ACT_TZ_AREA, ACT_TZ_CITY, ACT_TZ_AUTO, ACT_TEMP_UNIT,
	ACT_NONE = 0,
	ACT_OPEN_PAGE,
	ACT_BACK,
	ACT_ACCENT,
	ACT_ACCENT_OPEN,	/* the theme page's box: the picker swivels in over it */
	ACT_PALETTE,	/* the DotMatrix style's palette, as the accent is Metro's */
	ACT_WALL,		/* arg: 0 none, else the photo walls[arg - 1] */
	ACT_WALL_TARGET,	/* arg: 0 start and lock, 1 start, 2 lock */
	ACT_WALL_CAT,		/* arg: the category to open (a folder of photos) */
	ACT_WG_FORM,		/* arg: 0 desktop, 1 mobile pictures to download */
	ACT_WG_GET,		/* arg: the collection's picture to download and set */
	ACT_WG_CANCEL,
	ACT_BT_POWER,
	ACT_BT_DEVICE,		/* arg: which device: pair, connect or disconnect it */
	ACT_BT_FORGET,		/* arg: which device */
	ACT_BT_SCAN,
	ACT_BT_MENU,		/* an item of a held device's menu */
	ACT_BT_MENU_CLOSE,
	ACT_COLUMNS,
	ACT_STYLE,		/* arg: the shell's style, 0 Metro, 1 DotMatrix, 2 Windows 10 */
	ACT_THEME,		/* arg: Metro's theme, 0 dark, 1 light */
	ACT_FROST,		/* the frosted diffusion switch, toggled */
	ACT_HAPTICS,
	ACT_WIFI_RADIO,
	ACT_WIFI_SUSPEND,
	ACT_DOUBLE_TAP,
	ACT_GLANCE,		/* the glance screen while the screen is off */
	ACT_GLANCE_NIGHT,	/* and not at night */
	ACT_GLANCE_FROM,	/* the night's hours (pickers) */
	ACT_GLANCE_TO,
	ACT_TILE_CLEAR,		/* the Windows 10 style's tile transparency (a slider) */
	ACT_WIFI_CONNECT,
	ACT_WIFI_RESCAN,
	ACT_WIFI_PASSWORD,	/* the box */
	ACT_WIFI_SHOW,		/* show what is typed */
	ACT_WIFI_JOIN,
	ACT_WIFI_MENU,		/* an item of the menu a held network opens */
	ACT_WIFI_MENU_CLOSE,
	ACT_WIFI_DETAILS,	/* arg: which network */
	ACT_WIFI_FORGET,
	ACT_WIFI_DISCONNECT,
	ACT_WIFI_AUTO,
	ACT_BRIGHTNESS_STEP,
	ACT_AUTOBRIGHTNESS,
	ACT_OPENTONE,
	ACT_TIMEOUT_CYCLE,
	ACT_SCALE_CYCLE,
	ACT_NAV_SIZE_CYCLE,
	ACT_NAV_ICON,
	ACT_KEY_HEIGHT,
	ACT_KEY_SOUND,
	ACT_AUTOCORRECT,	/* the keyboard fixes a slip as a word ends */
	ACT_SWIPE,		/* a finger drawn over the letters types a word */
	ACT_PIC_TILES,		/* W10: Start's picture in the tiles, not behind them */
	ACT_MOBILE_DATA,
	ACT_ROAMING,
	ACT_NETWORK_MODE,
	ACT_MEDIA_VOL_STEP,
	ACT_RING_VOL_STEP,
	ACT_VIBRATE_RING,
	ACT_VIBRATE_SILENT,
	ACT_VIBE_PATTERN,
	ACT_VIBE_PREVIEW,
	ACT_OPEN_SOUND,
	ACT_BATTERY_SAVER,
	ACT_CPU_GOVERNOR,
	ACT_ZRAM_TOGGLE,
	ACT_SWAPPINESS_STEP,
	ACT_COMP_ALGO_CYCLE,
	ACT_GPU_GOVERNOR,
	ACT_PERF_PROFILE,
	ACT_PERF_DEEPSLEEP,
	ACT_SLEEPD_TOGGLE,	/* SoC-sleep helper (zrn-sleepd) on/off */
	ACT_WOWLAN_TOGGLE,	/* wake Waydroid on a push (WoWLAN) on/off */
	ACT_TICKLE_BATTERY,	/* then _CHARGING, _SAVER, in that order */
	ACT_TICKLE_CHARGING,
	ACT_TICKLE_SAVER,
	ACT_DEV_DEMO_TILES,
	ACT_DEV_SLOW,
	ACT_DEV_MENU_SPEED,
	ACT_DEV_TOUCHES,
	ACT_DEV_LOCK,
	ACT_DEV_DEMOLOOP,
	ACT_DEV_DEMOLOOP_STOP,
	ACT_DEV_OPEN_TEST,
	ACT_HAPTIC_STRENGTH,
	ACT_HAPTIC_GROUP,	/* a slider each: this + 1000 * its index into HAPTIC_GROUPS */
	ACT_HAPTIC_TRY,		/* arg: which pulse */
	ACT_APN_FIELD,		/* arg: which box */
	ACT_APN_AUTH,
	ACT_APN_SAVE,
	ACT_ABOUT_REPO,
	ACT_IB_MODE,		/* arg: 0 off, 1 shadow, 2 on */
	ACT_IB_ENGINE,		/* arg: 0 the processor, 1 SCORE */
	ACT_TOUCH_MAP,		/* the shell's touch map, full screen */
	ACT_TOUCH_CLEAR,	/* every dead spot switched back on */
	ACT_QUICK_SLOT,		/* then one for each of the eight places */
	ACT_QUICK_LAST = ACT_QUICK_SLOT + 7,
};

/* The kinds of touch that can be felt, each with a switch of its own; the
 * shell reads the same keys. */
static const struct { const char *key, *title, *about; } HAPTIC_GROUPS[] = {
	{ "haptic_system", "System", "Quick actions, volume, notifications, the status bar held" },
	{ "haptic_nav", "Navigation bar", "Back, Start and search; the app switcher" },
	{ "haptic_tiles", "Tiles and lists", "Opening, moving, resizing and pinning" },
	{ "haptic_slide", "Sliders and unlocking", "A notch every tenth of a slider, and the lock screen letting go" },
	{ "haptic_apps", "Inside apps", "Rows, switches and pickers in ztMETRO's own apps" },
	{ "haptic_keys", "Keyboard", "A short, light tick for every key" },
};
#define N_HAPTIC_GROUPS 6

/* The quick actions there are, as the shell names them in `quick`. */
static const char *const QUICK_IDS[] = { "wifi", "data", "bluetooth", "airplane", "rotation",
	"flashlight", "location", "brightness", "settings", "vibrate", "saver", "nightlight", "camera",
	"quiet", "none" };
static const char *const QUICK_NAMES[] = { "Wi-Fi", "Mobile data", "Bluetooth", "Airplane mode",
	"Rotation lock", "Flashlight", "Location", "Brightness", "All settings", "Vibration",
	"Battery saver", "Night light", "Camera", "Quiet hours", "(empty)" };
#define N_QUICK 15

struct network {
	char ssid[64];
	int signal;
	bool secured, in_use, known;
	char security[24];
};

static const struct { const char *name; unsigned color; } ACCENTS[] = {
	{ "lime", 0xa4c400 }, { "green", 0x60a917 }, { "emerald", 0x008a00 },
	{ "teal", 0x00aba9 }, { "cyan", 0x1ba1e2 }, { "cobalt", 0x0050ef },
	{ "indigo", 0x6a00ff }, { "violet", 0xaa00ff }, { "pink", 0xf472d0 },
	{ "magenta", 0xd80073 }, { "crimson", 0xa20025 }, { "red", 0xe51400 },
	{ "orange", 0xfa6800 }, { "amber", 0xf0a30a }, { "yellow", 0xe3c800 },
	{ "brown", 0x825a2c }, { "olive", 0x6d8764 }, { "steel", 0x647687 },
	{ "mauve", 0x76608a }, { "taupe", 0x87794e },
};
#define N_ACCENTS (int)(sizeof(ACCENTS) / sizeof(ACCENTS[0]))

#define MARGIN ZMC_MARGIN

static struct {
	/* Settings state */
	int accent;
	int palette;		/* dotmatrix_palette */
	char start_wall[256], lock_wall[256];	/* the photos, or "" */
	int wall_target;			/* 0 both, 1 Start, 2 lock screen */
	int columns;
	int style;				/* ztRetrofit's look: 0 Metro, 1 DotMatrix, 2 Windows 10 */
	int theme;				/* Metro theme: 0 dark (ZMC_THEME_DARK), 1 light */
	int frost;				/* config `frost`: the frosted diffusion of the shell's and the apps' bars, 1 on */
	bool haptics;
	char scale_text[16];

	int brightness;
	bool autobrightness;
	bool opentone;
	int timeout_idx;
	int nav_size_idx;
	int nav_icon_idx;
	int scale_idx;

	bool wifi_on, wifi_loading;
	bool wifi_suspend;
	bool double_tap;	/* double tap wakes the screen and turns it off */
	bool glance;		/* config `glance`: the time and notifications, dim, while off */
	bool glance_night;	/* config `glance_night` FROM-TO (hours), or off */
	int glance_from, glance_to;	/* indexes into GLANCE_FROM / GLANCE_TO */
	int tile_alpha;		/* W10: how solid Start's tiles are over its photo, percent */
	struct network networks[MAX_NETWORKS];
	int n_networks;
	char wifi_status[96];

	bool mobile_data;
	bool roaming;
	int network_mode;

	int key_height;
	bool key_sound;
	bool autocorrect;	/* config `autocorrect`: the shell's keyboard mends typos */
	bool swipe;		/* config `swipe`: swipe typing */
	bool pic_in_tiles;	/* config `start_picture = tiles` (W10: else full screen) */
	bool find_on;		/* config `find_phone`: a text with find_word rings the phone */
	char find_word[64];	/* config `find_word` */
	int media_vol;
	int ring_vol;
	bool vibrate_ring;
	bool vibrate_silent;

	bool battery_saver;
	char cpu_gov[32];
	bool zram_enabled;
	int swappiness;
	int comp_algo_idx;
	char gpu_gov[32];

	int perf_profile;	/* 0 power saver, 1 balanced, 2 performance */
	bool perf_deepsleep;
	int tickle[3];		/* mode on battery, plugged in, power saver: 0 none .. 3 high */
	char tickle_now[96];	/* what zrnperfd says it is doing */
	bool sleepd_on;		/* the SoC-sleep helper (zrn-sleepd) is switched on */
	bool wowlan_on;		/* wake Waydroid on a push, to decode the notification */
	char sleep_status[160];	/* the live line from `zrn-sleepd status` */
	bool dl_installed;	/* Droidloom runtime or control script is present */
	bool dl_on;		/* /var/lib/ztos/droidloom.state is not off */
	bool dl_daemon;		/* droidloomd process alive */
	bool dl_running;	/* droidloom-wayland process alive */
	bool dl_busy;		/* toggle/restart command in flight */
	int dl_want;		/* -1 none, 0 off, 1 on, 2 restart */
	uint32_t dl_busy_since;
	char dl_busy_msg[64];
	char dl_ram[48];
	bool dev_demo_tiles, dev_slow, dev_touches, dev_lock;
	bool about_show_repo;
	int menu_speed_idx;	/* the UI's animation speed: an index into menu_speeds */
	int haptic_strength;	/* percent */
	int haptic_group[N_HAPTIC_GROUPS];	/* percent of the strength; 0 off */
	int quick[8];		/* indexes into QUICK_IDS */
} app = {
	/* the Lumia Cyan photos, until a choice is saved (an empty choice is
	 * "none" and is saved as such) */
	.start_wall = "/usr/local/share/backgrounds/ztos/Lumia Cyan/Background_01.jpg",
	.lock_wall = "/usr/local/share/backgrounds/ztos/Lumia Cyan lock screens/Wallpaper_01.jpg",
	.haptic_strength = 80,
	.double_tap = true,
	.glance_from = 2,	/* 23:00 */
	.glance_to = 2,		/* 07:00 */
	.tile_alpha = 78,
	.haptic_group = { 100, 100, 100, 100, 100, 100 },
	.quick = { 0, 1, 2, 3, 4, 5, 7, 8 },
	.accent = 5,
	.frost = 1,
	.columns = 3,
	.haptics = true,
	.brightness = 50,
	.autobrightness = true,
	.timeout_idx = 1,
	.nav_size_idx = 0,
	.scale_idx = 1,
	.mobile_data = true,
	.roaming = false,
	.network_mode = 0,
	.key_height = 56,
	.key_sound = true,
	.autocorrect = true,
	.swipe = true,
	.media_vol = 80,
	.ring_vol = 70,
	.vibrate_ring = true,
	.vibrate_silent = true,
	.battery_saver = false,
	.swappiness = 60,
	.comp_algo_idx = 0,
	.perf_profile = 1,
	.perf_deepsleep = true,
	.wowlan_on = true,	/* default: a push thaws Android at once (current behaviour) */
	.dl_on = true,
	.dl_want = -1,
	.menu_speed_idx = 1,
	.tickle = { 2, 1, 3 },
	.dev_lock = true,
};


static void config_path(char *path, size_t size) {
	const char *home = getenv("HOME");
	snprintf(path, size, "%s/.config/ztmetro/config", home ? home : "");
}

static char *trim(char *s) {
	while (*s == ' ' || *s == '\t') s++;
	for (char *e = s + strlen(s) - 1; e >= s && (*e == ' ' || *e == '\t' || *e == '\n'); e--) *e = 0;
	return s;
}

static void read_sys_file(const char *path, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fgets(out, (int)size, f)) {
			out[strcspn(out, "\n\r")] = 0;
		}
		fclose(f);
	}
}

/* What this phone's hardware is, read from the system once: the chip, its
 * CPU clusters, memory, storage, GPU, panel and battery. Nothing here names a
 * phone, so every page shows the phone ztOS runs on, not the one it was
 * written on. A part the system does not describe is left empty. */
#define HW_MAX_CLUSTERS 4
struct hw_cluster {
	char cores[24];		/* "Cores 0-3" */
	char core_name[48];	/* "Cortex-A55", "Kryo Silver (Cortex-A55)" */
	char policy[64];	/* its cpufreq policy folder */
	int min_mhz, max_mhz;
};
struct hw_info {
	char soc[64];		/* "Qualcomm Snapdragon 845 (SDM845)" */
	char soc_short[48];	/* "Snapdragon 845" */
	int cores;
	struct hw_cluster cluster[HW_MAX_CLUSTERS];
	int nr_clusters;
	char ram[16];		/* "8 GB": the size it is sold as */
	char storage[24];	/* "UFS 2.1", "eMMC" */
	char gpu[64];		/* "Qualcomm Adreno 630" */
	char gpu_short[48];	/* "Adreno 630" */
	char gpu_freqs[96];	/* "257 - 710 MHz" */
	char display[48];	/* "1080x2340, DSI" */
	char battery[96];	/* "3640 mAh Li-ion, 70% of its design capacity" */
	char gauge[64];		/* "Texas Instruments bq27411" */
};

static void hw_upper(char *s) { for (; *s; s++) *s = (char)toupper((unsigned char)*s); }

/* the device tree's compatible strings, one after another */
static int hw_compatible(const char *path, char out[][64], int max) {
	char buf[512];
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	int count = 0;
	for (size_t i = 0; i < n && count < max; i += strlen(buf + i) + 1)
		if (buf[i]) snprintf(out[count++], 64, "%s", buf + i);
	return count;
}

static void hw_soc(struct hw_info *h) {
	char family[48], machine[48];
	read_sys_file("/sys/devices/soc0/family", family, sizeof(family));
	read_sys_file("/sys/devices/soc0/machine", machine, sizeof(machine));
	if (!strcmp(family, "Snapdragon") && machine[0]) {
		if (!strncmp(machine, "SDM", 3) && isdigit((unsigned char)machine[3])) {
			snprintf(h->soc_short, sizeof(h->soc_short), "Snapdragon %s", machine + 3);
			snprintf(h->soc, sizeof(h->soc), "Qualcomm Snapdragon %s (%s)", machine + 3, machine);
		} else {
			snprintf(h->soc_short, sizeof(h->soc_short), "Snapdragon %s", machine);
			snprintf(h->soc, sizeof(h->soc), "Qualcomm Snapdragon (%s)", machine);
		}
		return;
	}
	if (family[0] && machine[0]) {
		snprintf(h->soc_short, sizeof(h->soc_short), "%s", machine);
		snprintf(h->soc, sizeof(h->soc), "%s %s", family, machine);
		return;
	}
	/* no soc0: the device tree names the chip last, "vendor,chip" */
	char compat[8][64];
	int n = hw_compatible("/sys/firmware/devicetree/base/compatible", compat, 8);
	if (n < 1) return;
	char *chip = strchr(compat[n - 1], ',');
	if (!chip) return;
	*chip++ = 0;
	const char *vendor = !strcmp(compat[n - 1], "qcom") ? "Qualcomm" :
		!strcmp(compat[n - 1], "samsung") ? "Samsung" :
		!strcmp(compat[n - 1], "mediatek") ? "MediaTek" : compat[n - 1];
	if (!strncmp(chip, "exynos", 6) && chip[6]) {
		snprintf(h->soc_short, sizeof(h->soc_short), "Exynos %s", chip + 6);
	} else {
		snprintf(h->soc_short, sizeof(h->soc_short), "%s", chip);
		hw_upper(h->soc_short);
	}
	snprintf(h->soc, sizeof(h->soc), "%s %s", vendor, h->soc_short);
}

/* a core's design, from its MIDR: implementer and part number */
static const char *hw_core_name(unsigned long midr) {
	unsigned impl = (midr >> 24) & 0xff, part = (midr >> 4) & 0xfff;
	static const struct { unsigned impl, part; const char *name; } cores[] = {
		{ 0x41, 0xd03, "Cortex-A53" }, { 0x41, 0xd04, "Cortex-A35" },
		{ 0x41, 0xd05, "Cortex-A55" }, { 0x41, 0xd07, "Cortex-A57" },
		{ 0x41, 0xd08, "Cortex-A72" }, { 0x41, 0xd09, "Cortex-A73" },
		{ 0x41, 0xd0a, "Cortex-A75" }, { 0x41, 0xd0b, "Cortex-A76" },
		{ 0x41, 0xd0d, "Cortex-A77" }, { 0x41, 0xd41, "Cortex-A78" },
		{ 0x41, 0xd44, "Cortex-X1" }, { 0x41, 0xd46, "Cortex-A510" },
		{ 0x41, 0xd47, "Cortex-A710" }, { 0x41, 0xd48, "Cortex-X2" },
		{ 0x51, 0x800, "Kryo Gold (Cortex-A73)" }, { 0x51, 0x801, "Kryo Silver (Cortex-A53)" },
		{ 0x51, 0x802, "Kryo Gold (Cortex-A75)" }, { 0x51, 0x803, "Kryo Silver (Cortex-A55)" },
		{ 0x51, 0x804, "Kryo Gold (Cortex-A76)" }, { 0x51, 0x805, "Kryo Silver (Cortex-A55)" },
		{ 0x53, 0x001, "Exynos M1" },
	};
	for (size_t i = 0; i < sizeof(cores) / sizeof(cores[0]); i++)
		if (cores[i].impl == impl && cores[i].part == part) return cores[i].name;
	return "";
}

static int hw_cluster_cmp(const void *a, const void *b) {
	return ((const struct hw_cluster *)a)->max_mhz - ((const struct hw_cluster *)b)->max_mhz;
}

static void hw_clusters(struct hw_info *h) {
	DIR *d = opendir("/sys/devices/system/cpu/cpufreq");
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && h->nr_clusters < HW_MAX_CLUSTERS) {
		if (strncmp(e->d_name, "policy", 6)) continue;
		struct hw_cluster *c = &h->cluster[h->nr_clusters];
		char path[160], buf[64];
		snprintf(c->policy, sizeof(c->policy), "/sys/devices/system/cpu/cpufreq/%s", e->d_name);
		snprintf(path, sizeof(path), "%s/cpuinfo_max_freq", c->policy);
		read_sys_file(path, buf, sizeof(buf));
		c->max_mhz = atoi(buf) / 1000;
		snprintf(path, sizeof(path), "%s/cpuinfo_min_freq", c->policy);
		read_sys_file(path, buf, sizeof(buf));
		c->min_mhz = atoi(buf) / 1000;
		snprintf(path, sizeof(path), "%s/related_cpus", c->policy);
		read_sys_file(path, buf, sizeof(buf));
		int first = atoi(buf), last = first;
		for (char *t = strtok(buf, " "); t; t = strtok(NULL, " ")) last = atoi(t);
		if (last > first) snprintf(c->cores, sizeof(c->cores), "Cores %d-%d", first, last);
		else snprintf(c->cores, sizeof(c->cores), "Core %d", first);
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/regs/identification/midr_el1", first);
		read_sys_file(path, buf, sizeof(buf));
		if (buf[0]) snprintf(c->core_name, sizeof(c->core_name), "%s", hw_core_name(strtoul(buf, NULL, 16)));
		h->nr_clusters++;
	}
	closedir(d);
	qsort(h->cluster, h->nr_clusters, sizeof(h->cluster[0]), hw_cluster_cmp);
}

/* "1.5 GB" or "8 GB": the size a phone is sold with, above what the kernel
 * keeps for itself */
static void hw_ram(struct hw_info *h) {
	struct sysinfo si;
	if (sysinfo(&si) != 0) return;
	double gib = (double)si.totalram * si.mem_unit / (1024.0 * 1024 * 1024);
	static const double sizes[] = { 0.5, 1, 1.5, 2, 3, 4, 6, 8, 10, 12, 16, 18, 24, 32 };
	for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
		if (gib <= sizes[i]) {
			snprintf(h->ram, sizeof(h->ram), sizes[i] == (int)sizes[i] ? "%.0f GB" : "%.1f GB", sizes[i]);
			return;
		}
	snprintf(h->ram, sizeof(h->ram), "%.0f GB", ceil(gib));
}

static void hw_storage(struct hw_info *h) {
	DIR *d = opendir("/sys/bus/platform/devices");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (!strstr(e->d_name, "ufs")) continue;
		char path[192], v[16];
		snprintf(path, sizeof(path), "/sys/bus/platform/devices/%s/device_descriptor/specification_version", e->d_name);
		read_sys_file(path, v, sizeof(v));
		if (v[0]) {	/* 0x0210: UFS 2.1 */
			unsigned bcd = (unsigned)strtoul(v, NULL, 16);
			snprintf(h->storage, sizeof(h->storage), "UFS %u.%u", (bcd >> 8) & 0xff, (bcd >> 4) & 0xf);
			break;
		}
	}
	if (d) closedir(d);
	if (!h->storage[0] && access("/sys/block/mmcblk0", F_OK) == 0)
		snprintf(h->storage, sizeof(h->storage), "eMMC");
}

static void hw_gpu_info(struct hw_info *h) {
	char path[192], buf[128];
	/* Mali (kbase) says what it is itself: "Mali-G72 18 cores r0p3 0x6221" */
	read_sys_file("/sys/class/misc/mali0/device/gpuinfo", buf, sizeof(buf));
	int mp;
	char name[32];
	if (sscanf(buf, "%31s %d cores", name, &mp) == 2) {
		snprintf(h->gpu_short, sizeof(h->gpu_short), "%s MP%d", name, mp);
		snprintf(h->gpu, sizeof(h->gpu), "ARM %s MP%d", name, mp);
	} else {
		/* else the device tree: "qcom,adreno-630.2", "arm,mali-bifrost" */
		char compat[4][64];
		snprintf(path, sizeof(path), "%s/device/of_node/compatible", hw_gpu());
		int n = hw_compatible(path, compat, 4);
		for (int i = 0; i < n && !h->gpu[0]; i++) {
			int model;
			char family[32];
			if (sscanf(compat[i], "qcom,adreno-%d", &model) == 1) {
				snprintf(h->gpu_short, sizeof(h->gpu_short), "Adreno %d", model);
				snprintf(h->gpu, sizeof(h->gpu), "Qualcomm Adreno %d", model);
			} else if (sscanf(compat[i], "arm,mali-%31s", family) == 1) {
				family[0] = (char)toupper((unsigned char)family[0]);
				snprintf(h->gpu_short, sizeof(h->gpu_short), "Mali (%s)", family);
				snprintf(h->gpu, sizeof(h->gpu), "ARM Mali (%s)", family);
			}
		}
	}
	/* its clocks: the lowest and highest it may run at */
	snprintf(path, sizeof(path), "%s/available_frequencies", hw_gpu());
	FILE *f = fopen(path, "r");
	if (f) {
		long lo = 0, hi = 0, v;
		while (fscanf(f, "%ld", &v) == 1) {
			if (!lo || v < lo) lo = v;
			if (v > hi) hi = v;
		}
		fclose(f);
		if (hi) snprintf(h->gpu_freqs, sizeof(h->gpu_freqs), lo == hi ? "%ld MHz" : "%ld - %ld MHz",
			lo / 1000000, hi / 1000000);
	}
}

/* the first connected panel or screen: its size and how it is attached */
static void hw_display(struct hw_info *h) {
	DIR *d = opendir("/sys/class/drm");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char *conn = strchr(e->d_name, '-');
		if (strncmp(e->d_name, "card", 4) || !conn) continue;
		char path[192], status[32], mode[32];
		snprintf(path, sizeof(path), "/sys/class/drm/%s/status", e->d_name);
		read_sys_file(path, status, sizeof(status));
		if (strcmp(status, "connected")) continue;
		snprintf(path, sizeof(path), "/sys/class/drm/%s/modes", e->d_name);
		read_sys_file(path, mode, sizeof(mode));
		if (!mode[0]) continue;
		char type[16];
		snprintf(type, sizeof(type), "%s", conn + 1);
		type[strcspn(type, "-")] = 0;	/* "DSI-1" -> "DSI" */
		snprintf(h->display, sizeof(h->display), "%s, %s panel", mode, type);
		break;
	}
	if (d) closedir(d);
}

static void hw_battery_info(struct hw_info *h) {
	char buf[64], tech[32], health[32], maker[48];
	read_sys_file(hw_file(hw_battery(), "charge_full_design"), buf, sizeof(buf));
	long design = atol(buf);
	read_sys_file(hw_file(hw_battery(), "charge_full"), buf, sizeof(buf));
	long full = atol(buf);
	read_sys_file(hw_file(hw_battery(), "technology"), tech, sizeof(tech));
	read_sys_file(hw_file(hw_battery(), "health"), health, sizeof(health));
	char size[24] = "";
	if (design > 0) snprintf(size, sizeof(size), "%ld mAh", design / 1000);
	else {
		read_sys_file(hw_file(hw_battery(), "energy_full_design"), buf, sizeof(buf));
		if (atol(buf) > 0) snprintf(size, sizeof(size), "%.1f Wh", atol(buf) / 1e6);
	}
	char state[48] = "";
	if (health[0]) snprintf(state, sizeof(state), "health %s", health);
	else if (design > 0 && full > 0) snprintf(state, sizeof(state), "now holds %ld mAh (%ld%%)", full / 1000, full * 100 / design);
	snprintf(h->battery, sizeof(h->battery), "%s%s%s%s%s", size, size[0] && tech[0] ? " " : "", tech,
		state[0] && (size[0] || tech[0]) ? ", " : "", state);

	/* the fuel gauge: its maker and its driver's name for it */
	read_sys_file(hw_file(hw_battery(), "manufacturer"), maker, sizeof(maker));
	const char *node = strrchr(hw_battery(), '/');
	char chip[32] = "";
	if (node) {
		snprintf(chip, sizeof(chip), "%s", node + 1);
		char *dash = strrchr(chip, '-');	/* "bq27411-0" -> "bq27411" */
		if (dash && isdigit((unsigned char)dash[1])) *dash = 0;
		if (!strcmp(chip, "battery")) chip[0] = 0;
	}
	snprintf(h->gauge, sizeof(h->gauge), "%s%s%s", maker, maker[0] && chip[0] ? " " : "", chip);
}

static const struct hw_info *hw_info(void) {
	static struct hw_info h;
	static bool loaded;
	if (!loaded) {
		loaded = true;
		hw_soc(&h);
		h.cores = (int)sysconf(_SC_NPROCESSORS_CONF);
		hw_clusters(&h);
		hw_ram(&h);
		hw_storage(&h);
		hw_gpu_info(&h);
		hw_display(&h);
		hw_battery_info(&h);
	}
	return &h;
}

/* The whole UI's animation speed, percent of what was measured on the Lumia */
static const int menu_speeds[] = { 50, 75, 100, 125, 150, 200 };
#define N_MENU_SPEEDS 6

static void perf_load(void);
static void auto_load(void);

/* The hub tab last shown: PAGE_MAIN (system) or PAGE_APPS (applications). */
static int hub_tab;

/* The list picker that is open, by its action; 0 when none is. */
static int open_picker;

/* the glance screen's night: off from one of these hours to one of those */
#define N_GLANCE_HOURS 6
static const int GLANCE_FROM[N_GLANCE_HOURS] = { 21, 22, 23, 0, 1, 2 };
static const char *const GLANCE_FROM_NAMES[N_GLANCE_HOURS] = { "21:00", "22:00", "23:00", "00:00", "01:00", "02:00" };
static const int GLANCE_TO[N_GLANCE_HOURS] = { 5, 6, 7, 8, 9, 10 };
static const char *const GLANCE_TO_NAMES[N_GLANCE_HOURS] = { "05:00", "06:00", "07:00", "08:00", "09:00", "10:00" };

static double picker(cairo_t *cr, double y, const char *caption, const char *const *options,
		int count, int selected, int action) {
	return zmc_picker(cr, y, caption, options, count, selected, open_picker == action, action);
}

static void config_load(void) {
	char path[512], line[256];
	config_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		*eq = 0;
		char *key = trim(line), *val = trim(eq + 1);
		if (strcmp(key, "start_wallpaper") == 0) {
			snprintf(app.start_wall, sizeof(app.start_wall), "%s", val);
		} else if (strcmp(key, "lock_wallpaper") == 0) {
			snprintf(app.lock_wall, sizeof(app.lock_wall), "%s", val);
		} else if (strcmp(key, "nav_center_icon") == 0) {
			int n = atoi(val); app.nav_icon_idx = n < 0 ? 0 : n > 4 ? 4 : n;
		} else if (strcmp(key, "dotmatrix_palette") == 0) {
			int n = isdigit((unsigned char)val[0]) ? atoi(val) : dm_palette_index(val);
			app.palette = n < 0 || n >= DM_PALETTES ? 0 : n;
		} else if (strcmp(key, "accent") == 0) {
			for (int i = 0; i < N_ACCENTS; i++) {
				if (strcmp(ACCENTS[i].name, val) == 0) {
					app.accent = i;
					break;
				}
			}
		} else if (strcmp(key, "key_height") == 0) {
            int n = atoi(val);
            app.key_height = n < 42 ? 42 : n > 72 ? 72 : n;
        } else if (strcmp(key, "key_sound") == 0) {
            app.key_sound = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
        } else if (strcmp(key, "swipe") == 0) {
            app.swipe = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
        } else if (strcmp(key, "start_picture") == 0) {
            app.pic_in_tiles = strcmp(val, "tiles") == 0;
        } else if (strcmp(key, "find_phone") == 0) {
            app.find_on = strcmp(val, "on") == 0;
        } else if (strcmp(key, "find_word") == 0) {
            snprintf(app.find_word, sizeof(app.find_word), "%s", val);
        } else if (strcmp(key, "autocorrect") == 0) {
            app.autocorrect = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
        } else if (strcmp(key, "ring_volume") == 0) {
            app.ring_vol = atoi(val) < 0 ? 0 : atoi(val) > 100 ? 100 : atoi(val);
        } else if (strcmp(key, "media_volume") == 0) {
            app.media_vol = atoi(val) < 0 ? 0 : atoi(val) > 100 ? 100 : atoi(val);
        } else if (strcmp(key, "columns") == 0) {
			app.columns = atoi(val);
		} else if (strcmp(key, "style") == 0) {
			app.style = strcmp(val, "dotmatrix") == 0 || strcmp(val, "1") == 0 ? 1 :
				strcmp(val, "w10") == 0 || strcmp(val, "windows10") == 0 ? 2 : 0;
		} else if (strcmp(key, "theme") == 0) {
			app.theme = strcmp(val, "light") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "frost") == 0) {
			app.frost = !(strcmp(val, "0") == 0 || strcmp(val, "off") == 0);
		} else if (strcmp(key, "haptics") == 0) {
			app.haptics = strcmp(val, "off") != 0 && strcmp(val, "0") != 0;
		} else if (strcmp(key, "haptic_strength") == 0) {
			app.haptic_strength = atoi(val) < 10 ? 10 : atoi(val) > 100 ? 100 : atoi(val);
		} else if (strncmp(key, "haptic_", 7) == 0) {
			for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
				if (strcmp(key, HAPTIC_GROUPS[g].key) == 0) {
					int level = strcmp(val, "off") == 0 ? 0 : strcmp(val, "on") == 0 ? 100 : atoi(val);
					app.haptic_group[g] = level < 0 ? 0 : level > 100 ? 100 : level;
				}
			}
		} else if (strcmp(key, "quick") == 0) {
			char *save = NULL;
			int n = 0;
			for (char *word = strtok_r(val, ", ", &save); word && n < 8; word = strtok_r(NULL, ", ", &save)) {
				for (int q = 0; q < N_QUICK; q++) {
					if (strcmp(word, QUICK_IDS[q]) == 0) {
						app.quick[n++] = q;
						break;
					}
				}
			}
		} else if (strcmp(key, "scale") == 0) {
			snprintf(app.scale_text, sizeof(app.scale_text), "%s", val);
		} else if (strcmp(key, "display_size") == 0) {
			app.scale_idx = strcmp(val, "compact") == 0 ? 0 : strcmp(val, "large") == 0 ? 2 : 1;
		} else if (strcmp(key, "brightness") == 0) {
			app.brightness = atoi(val);
		} else if (strcmp(key, "demo_tiles") == 0) {
			app.dev_demo_tiles = strcmp(val, "on") == 0;
		} else if (strcmp(key, "slow_motion") == 0) {
			app.dev_slow = strcmp(val, "on") == 0;
		} else if (strcmp(key, "menu_speed") == 0) {
			app.menu_speed_idx = 1;
			for (int i = 0; i < N_MENU_SPEEDS; i++) {
				if (menu_speeds[i] == atoi(val)) app.menu_speed_idx = i;
			}
		} else if (strcmp(key, "show_touches") == 0) {
			app.dev_touches = strcmp(val, "on") == 0;
		} else if (strcmp(key, "lock") == 0) {
			app.dev_lock = strcmp(val, "off") != 0;
		} else if (strcmp(key, "timeout") == 0) {
			int t = atoi(val);
			if (t <= 30) app.timeout_idx = 0;
			else if (t <= 60) app.timeout_idx = 1;
			else if (t <= 180) app.timeout_idx = 2;
			else if (t <= 300) app.timeout_idx = 3;
			else app.timeout_idx = 4;
		} else if (strcmp(key, "wifi_suspend") == 0) {
			app.wifi_suspend = strcmp(val, "on") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "double_tap") == 0) {
			app.double_tap = strcmp(val, "off") != 0;
		} else if (strcmp(key, "glance") == 0) {
			app.glance = strcmp(val, "on") == 0 || strcmp(val, "1") == 0;
		} else if (strcmp(key, "glance_night") == 0) {
			int from, to;
			app.glance_night = sscanf(val, "%d-%d", &from, &to) == 2;
			if (app.glance_night) {
				for (int i = 0; i < N_GLANCE_HOURS; i++) {
					if (GLANCE_FROM[i] == from) app.glance_from = i;
					if (GLANCE_TO[i] == to) app.glance_to = i;
				}
			}
		} else if (strcmp(key, "tile_alpha") == 0) {
			app.tile_alpha = atoi(val);
			if (app.tile_alpha < 20 || app.tile_alpha > 100) app.tile_alpha = 78;
		}
	}
	if (f) fclose(f);
	zmc.accent = ACCENTS[app.accent].color;
	zmc.theme = app.theme ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;

	char buf[64];
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_governor", buf, sizeof(buf));
	if (buf[0]) snprintf(app.cpu_gov, sizeof(app.cpu_gov), "%s", buf);
	else snprintf(app.cpu_gov, sizeof(app.cpu_gov), "schedutil");

	read_sys_file(hw_file(hw_gpu(), "governor"), buf, sizeof(buf));
	if (buf[0]) snprintf(app.gpu_gov, sizeof(app.gpu_gov), "%s", buf);
	else snprintf(app.gpu_gov, sizeof(app.gpu_gov), "simple_ondemand");

	read_sys_file("/proc/sys/vm/swappiness", buf, sizeof(buf));
	if (buf[0]) app.swappiness = atoi(buf);
	perf_load();
	auto_load();
}

/* What zrnperfd is set to: it keeps its state where anyone can read it. */
static void perf_load(void) {
	char line[64], tickle_mode[32] = "", tickle_cond[32] = "";
	int apps = 0, paused = 0, audio = 0;
	FILE *f = fopen("/run/zrnperfd.status", "r");
	while (f && fgets(line, sizeof(line), f)) {
		char value[32];
		if (sscanf(line, "profile=%31s", value) == 1) {
			app.perf_profile = strcmp(value, "powersave") == 0 ? 0 :
				strcmp(value, "performance") == 0 ? 2 : 1;
		} else if (sscanf(line, "deepsleep=%31s", value) == 1) {
			app.perf_deepsleep = strcmp(value, "on") == 0;
		}
		static const char *const conditions[] = { "battery", "charging", "saver" };
		static const char *const modes[] = { "none", "nominal", "moderate", "high" };
		for (int c = 0; c < 3; c++) {
			char key[32];
			snprintf(key, sizeof(key), "tickle_%s=", conditions[c]);
			if (strncmp(line, key, strlen(key)) == 0) {
				for (int m = 0; m < 4; m++) {
					if (strncmp(line + strlen(key), modes[m], strlen(modes[m])) == 0) {
						app.tickle[c] = m;
					}
				}
			}
		}
		if (sscanf(line, "tickle=%31s", value) == 1) {
			snprintf(tickle_mode, sizeof(tickle_mode), "%s", value);
		} else if (sscanf(line, "condition=%31s", value) == 1) {
			snprintf(tickle_cond, sizeof(tickle_cond), "%s", value);
		} else if (strncmp(line, "tickle_apps=", 12) == 0) {
			apps = atoi(line + 12);
		} else if (strncmp(line, "tickle_paused=", 14) == 0) {
			paused = atoi(line + 14);
		} else if (strncmp(line, "tickle_audio=", 13) == 0) {
			audio = atoi(line + 13);
		}
	}
	if (f) fclose(f);
	if (tickle_mode[0]) {
		static const char *const said[] = { "on battery", "plugged in", "power saver" };
		const char *cond = strcmp(tickle_cond, "charging") == 0 ? said[1] :
			strcmp(tickle_cond, "saver") == 0 ? said[2] : said[0];
		snprintf(app.tickle_now, sizeof(app.tickle_now), "%c%s (%s): %d app%s paused, %d playing audio",
			toupper((unsigned char)tickle_mode[0]), tickle_mode + 1, cond, paused,
			paused == 1 ? "" : "s", audio);
		(void)apps;
	} else {
		snprintf(app.tickle_now, sizeof(app.tickle_now), "zrnperfd is not running");
	}
}

/* The SoC-sleep helper's live state: whether it is switched on, whether a push
 * wakes Waydroid, and the one-line status zrn-sleepd keeps in /run. The daemon
 * writes /run/zrn-sleepd/status as `state=`, `why=`, `sleeps=`, `wakes=`;
 * /var/lib/zrn-sleep/enabled is present only while it is on; the WoWLAN choice
 * is /var/lib/zrn-sleep/wake_waydroid (1 on, 0 off). */
static void sleep_load(void) {
	app.sleepd_on = access("/var/lib/zrn-sleep/enabled", F_OK) == 0;
	char buf[32];
	read_sys_file("/var/lib/zrn-sleep/wake_waydroid", buf, sizeof(buf));
	app.wowlan_on = buf[0] ? atoi(buf) != 0 : true;	/* default on */

	char state[32] = "", why[64] = "", sleeps[16] = "", wakes[80] = "", line[200];
	FILE *f = fopen("/run/zrn-sleepd/status", "r");
	while (f && fgets(line, sizeof(line), f)) {
		char v[96];
		if (sscanf(line, "state=%31[^\n]", v) == 1) snprintf(state, sizeof(state), "%s", v);
		else if (sscanf(line, "why=%63[^\n]", v) == 1) snprintf(why, sizeof(why), "%s", v);
		else if (sscanf(line, "sleeps=%15[^\n]", v) == 1) snprintf(sleeps, sizeof(sleeps), "%s", v);
		else if (sscanf(line, "wakes=%79[^\n]", v) == 1) snprintf(wakes, sizeof(wakes), "%s", v);
	}
	if (f) fclose(f);

	if (!app.sleepd_on)
		snprintf(app.sleep_status, sizeof(app.sleep_status), "off");
	else if (!state[0])
		snprintf(app.sleep_status, sizeof(app.sleep_status), "on, zrn-sleepd not running");
	else
		snprintf(app.sleep_status, sizeof(app.sleep_status), "%s%s%s, %s sleeps%s%s",
			state, why[0] ? ", " : "", why,
			sleeps[0] ? sleeps : "0",
			wakes[0] ? ", wakes " : "", wakes);
}

#define DROIDLOOM_CTL		"/usr/local/bin/zt-droidloom-ctl"
#define DROIDLOOM_STATE_FILE	"/var/lib/ztos/droidloom.state"

static long proc_rss_kb(const char *pid_str) {
	char path[96], line[160];
	snprintf(path, sizeof(path), "/proc/%s/status", pid_str);
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	long kb = 0;
	while (fgets(line, sizeof(line), f)) {
		if (strncmp(line, "VmRSS:", 6) == 0) {
			kb = atol(line + 6);
			break;
		}
	}
	fclose(f);
	return kb;
}

static void droidloom_load(void) {
	app.dl_installed = access(DROIDLOOM_CTL, X_OK) == 0 ||
		access("/usr/bin/droidloomctl", X_OK) == 0;

	bool on = true;
	FILE *sf = fopen(DROIDLOOM_STATE_FILE, "r");
	if (sf) {
		char buf[32] = { 0 };
		if (fgets(buf, sizeof(buf), sf)) {
			if (strncasecmp(buf, "off", 3) == 0 || buf[0] == '0')
				on = false;
		}
		fclose(sf);
	}
	app.dl_on = on;

	bool daemon = false, running = false;
	long rss_kb = 0;
	DIR *d = opendir("/proc");
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			if (!isdigit((unsigned char)e->d_name[0])) continue;
			char cpath[96], comm[64] = { 0 };
			snprintf(cpath, sizeof(cpath), "/proc/%s/comm", e->d_name);
			FILE *cf = fopen(cpath, "r");
			if (!cf) continue;
			if (fgets(comm, sizeof(comm), cf)) comm[strcspn(comm, "\r\n")] = 0;
			fclose(cf);
			if (strcmp(comm, "droidloomd") == 0) {
				daemon = true;
				rss_kb += proc_rss_kb(e->d_name);
			} else if (strcmp(comm, "droidloom-wayla") == 0 || strcmp(comm, "droidloom-wayland") == 0) {
				running = true;
				rss_kb += proc_rss_kb(e->d_name);
			}
		}
		closedir(d);
	}
	app.dl_daemon = daemon;
	app.dl_running = running;
	if (rss_kb > 0) snprintf(app.dl_ram, sizeof(app.dl_ram), "%ld MB", (rss_kb + 512) / 1024);
	else snprintf(app.dl_ram, sizeof(app.dl_ram), "0 MB");

	if (app.dl_busy) {
		uint32_t elapsed = zmc_now_ms() - app.dl_busy_since;
		if (elapsed >= 15000 ||
		    (app.dl_want == 0 && !app.dl_on && !app.dl_daemon && !app.dl_running) ||
		    (app.dl_want == 1 && app.dl_on && app.dl_daemon) ||
		    (app.dl_want == 2 && elapsed >= 3000 && app.dl_daemon)) {
			app.dl_busy = false;
			app.dl_want = -1;
			app.dl_busy_msg[0] = 0;
		}
	}
}

static void droidloom_summary(char *out, size_t n) {
	if (app.dl_busy && app.dl_busy_msg[0]) {
		snprintf(out, n, "%s", app.dl_busy_msg);
	} else if (!app.dl_on) {
		snprintf(out, n, "off, Android apps blocked");
	} else if (app.dl_running) {
		snprintf(out, n, "on, running (%s)", app.dl_ram);
	} else if (app.dl_daemon) {
		snprintf(out, n, "on, ready (%s)", app.dl_ram);
	} else {
		snprintf(out, n, "on, starting");
	}
}

static void droidloom_tick(void) {
	droidloom_load();
	zmc_redraw();
}

/* ---- phone update ----------------------------------------------------------
 * ztos-update (os/overlay/usr/local/sbin) does the work as root, started
 * through systemd (polkit lets the person at the phone start its two
 * services). Its state is one line in /run/ztos-update/status, and what can
 * be updated is /var/lib/ztos/updates ("name old -> new", one a line). The
 * "Updates available" notification opens this page (ztos-updates). */
#define UPDATE_STATUS	"/run/ztos-update/status"
#define UPDATE_LIST	"/var/lib/ztos/updates"
#define UPDATE_ROWS	60
static struct {
	char status[160];
	char rows[UPDATE_ROWS][96];
	int n_rows, n_total;
	time_t checked;		/* when the list was last made (0: never) */
	bool confirm;		/* install tapped once: the button asks again */
	uint32_t asked_ms;	/* a service was just started: "starting" until it says */
} upd;

static void update_load(void) {
	upd.status[0] = 0;
	FILE *f = fopen(UPDATE_STATUS, "r");
	if (f) {
		if (fgets(upd.status, sizeof(upd.status), f)) upd.status[strcspn(upd.status, "\n")] = 0;
		fclose(f);
	}
	upd.n_rows = upd.n_total = 0;
	upd.checked = 0;
	struct stat st;
	if (stat(UPDATE_LIST, &st) == 0) upd.checked = st.st_mtime;
	f = fopen(UPDATE_LIST, "r");
	char line[256];
	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		if (!line[0]) continue;
		if (upd.n_rows < UPDATE_ROWS) {
			/* "name old -> new": the name, and the version it goes to */
			char name[96] = "", old[64] = "", to[64] = "";
			if (sscanf(line, "%95s %63s -> %63s", name, old, to) == 3) {
				snprintf(upd.rows[upd.n_rows], sizeof(upd.rows[0]), "%s  %s", name, to);
			} else {
				snprintf(upd.rows[upd.n_rows], sizeof(upd.rows[0]), "%s", line);
			}
			upd.n_rows++;
		}
		upd.n_total++;
	}
	if (f) fclose(f);
}

static bool update_busy(void) {
	return !strcmp(upd.status, "checking") || !strcmp(upd.status, "downloading") ||
		!strncmp(upd.status, "installing", 10) ||
		(upd.asked_ms && zmc_now_ms() - upd.asked_ms < 8000);
}

static void update_tick(void) {
	char before[160];
	int n = upd.n_total;
	snprintf(before, sizeof(before), "%s", upd.status);
	update_load();
	if (strcmp(before, upd.status) != 0) upd.asked_ms = 0;	/* it has said */
	if (strcmp(before, upd.status) != 0 || n != upd.n_total) zmc_redraw();
}

/* the line on the main list */
static void update_summary(char *out, size_t size) {
	update_load();
	if (update_busy()) snprintf(out, size, "updating...");
	else if (upd.n_total == 1) snprintf(out, size, "1 update ready to install");
	else if (upd.n_total > 1) snprintf(out, size, "%d updates ready to install", upd.n_total);
	else snprintf(out, size, "your phone is up to date");
}

static double draw_update(cairo_t *cr) {
	double y = zmc_header(cr, "phone update");
	char line[200];
	const char *s = upd.status;
	int k = 0, n = 0;
	char name[96] = "";
	if (upd.asked_ms && zmc_now_ms() - upd.asked_ms < 8000 && (!s[0] || !strncmp(s, "available", 9) ||
			!strcmp(s, "uptodate") || !strncmp(s, "done", 4) || !strncmp(s, "failed", 6) || !strcmp(s, "idle"))) {
		snprintf(line, sizeof(line), "Starting...");
	} else if (!strcmp(s, "checking")) {
		snprintf(line, sizeof(line), "Checking for updates...");
	} else if (!strcmp(s, "downloading")) {
		snprintf(line, sizeof(line), "Downloading updates...");
	} else if (sscanf(s, "installing %d %d %95s", &k, &n, name) >= 2) {
		snprintf(line, sizeof(line), "Installing %d of %d%s%s", k, n, name[0] ? ": " : "", name);
	} else if (sscanf(s, "done %d", &n) == 1) {
		snprintf(line, sizeof(line), "%d update%s installed. Restart the phone to finish.", n, n == 1 ? " was" : "s were");
	} else if (!strncmp(s, "failed", 6)) {
		snprintf(line, sizeof(line), "The %s did not work. What happened is in /var/log/ztos-update.log.",
			strstr(s, "install") ? "install" : "check");
	} else if (upd.n_total > 0) {
		snprintf(line, sizeof(line), "%d update%s ready to install.", upd.n_total, upd.n_total == 1 ? " is" : "s are");
	} else {
		snprintf(line, sizeof(line), "Your phone is up to date.");
	}
	zmc_fg(cr);
	y += zmc_text(cr, line, FONT_SEMILIGHT, 20, MARGIN, y, zmc.width - 2 * MARGIN) + 6;
	if (upd.checked) {
		struct tm tm;
		localtime_r(&upd.checked, &tm);
		char when[64];
		strftime(when, sizeof(when), "Last checked %B %-d, %H:%M", &tm);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, when, FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
	} else {
		y += 10;
	}
	if (!update_busy()) {
		if (upd.n_total > 0) {
			y = zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN,
				upd.confirm ? "tap again to install" : "install", ACT_UPDATE_INSTALL, 0) + 4;
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			y += zmc_text(cr, "Everything listed is installed at once. Keep the phone charged; it is "
				"usable while it goes.", FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
		}
		y = zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN, "check for updates", ACT_UPDATE_CHECK, 0) + 10;
	}
	if (upd.n_total > 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "What will be updated", FONT_REGULAR, 13, MARGIN, y + 6, 0) + 14;
		zmc_fg(cr);
		for (int i = 0; i < upd.n_rows; i++) {
			y += zmc_text(cr, upd.rows[i], FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 4;
		}
		if (upd.n_total > upd.n_rows) {
			snprintf(line, sizeof(line), "and %d more", upd.n_total - upd.n_rows);
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			y += zmc_text(cr, line, FONT_REGULAR, 14, MARGIN, y, 0) + 4;
		}
	}
	return y + 20;
}

static double draw_droidloom(cairo_t *cr) {
	double y = zmc_header(cr, "droidloom");
	y = zmc_switch(cr, y, "Android runtime", app.dl_on, ACT_DROIDLOOM_TOGGLE);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr,
		"When off, Droidloom and its user sockets are stopped and masked, and Android app tiles are locked out to free RAM. "
		"Turn it on to unmask and start the runtime again.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;

	const char *status = app.dl_busy && app.dl_busy_msg[0] ? app.dl_busy_msg :
		!app.dl_on ? "Off — Android apps blocked" :
		app.dl_running ? "Running" :
		"Enabled (dormant / starting)";
	y = zmc_field(cr, y, "Status", status);

	char daemon_str[96];
	snprintf(daemon_str, sizeof(daemon_str), "droidloomd: %s, wayland: %s",
		app.dl_daemon ? "active" : (app.dl_on ? "stopped" : "masked"),
		app.dl_running ? "active" : "stopped");
	y = zmc_field(cr, y, "Services", daemon_str);
	y = zmc_field(cr, y, "Memory", app.dl_ram);
	y = zmc_field(cr, y, "State file", DROIDLOOM_STATE_FILE);

	if (app.dl_on && !app.dl_busy) {
		y += 8;
		y = zmc_button(cr, MARGIN, y, zmc.width - 2 * MARGIN, "Restart Android runtime", ACT_DROIDLOOM_RESTART, 0);
	}
	return y + 20;
}

/* `text` as one word of a shell command, whatever is in it: in single quotes,
 * a quote inside written as '\''. */
static void shell_quote(char *out, size_t size, const char *text) {
	size_t o = 0;
	if (size < 4) return;
	out[o++] = '\'';
	for (; *text && o + 6 < size; text++) {
		if (*text == '\'') {
			memcpy(out + o, "'\\''", 4);
			o += 4;
		} else {
			out[o++] = *text;
		}
	}
	out[o++] = '\'';
	out[o] = 0;
}

/* Tell a daemon something, through the pipe it listens on. */
static void pipe_tell(const char *pipe, const char *command) {
	int fd = open(pipe, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, command, strlen(command)) < 0) {}
		close(fd);
	}
}

static void perf_tell(const char *command) {
	pipe_tell("/run/zrnperfd.ctl", command);
}

#include "boostpage.h"
#include "passcodepage.h"

static void about_summary(char *out, size_t size);	/* the about page's, below */

/* Auto brightness is sensord's: it has the light sensor. Without its status
 * the phone has no light sensor to go by (the J5), and nothing is offered. */
static bool light_sensor;

static void auto_load(void) {
	char line[64];
	FILE *f = fopen("/run/ztoscsf-sensors/status", "r");
	if (!f) f = fopen("/run/zrn-sensors/status", "r");
	light_sensor = f != NULL;
	app.autobrightness = false;	/* no daemon, no sensor */
	while (f && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "auto=", 5) == 0) {
			app.autobrightness = strncmp(line + 5, "on", 2) == 0;
		} else if (strncmp(line, "opentone=", 9) == 0) {
			app.opentone = strncmp(line + 9, "on", 2) == 0;
		}
	}
	if (f) fclose(f);
}

static void config_save(void) {
	static const int timeouts[] = { 30, 60, 180, 300, 0 };
	enum { N_KEYS = 34 + N_HAPTIC_GROUPS };
	struct { const char *key; char value[300]; bool written; } keys[N_KEYS] = {
		{ .key = "accent" }, { .key = "columns" }, { .key = "haptics" },
		{ .key = "brightness" }, { .key = "timeout" }, { .key = "demo_tiles" },
		{ .key = "slow_motion" }, { .key = "show_touches" }, { .key = "lock" },
		{ .key = "menu_speed" }, { .key = "haptic_strength" }, { .key = "quick" },
		{ .key = "wifi_suspend" },
		{ .key = "key_height" }, { .key = "key_sound" },
		{ .key = "ring_volume" }, { .key = "media_volume" }, { .key = "nav_center_icon" },
	};
	snprintf(keys[13].value, 32, "%d", app.key_height);
    snprintf(keys[14].value, 32, "%s", app.key_sound ? "on" : "off");
    snprintf(keys[15].value, 32, "%d", app.ring_vol);
    snprintf(keys[16].value, 32, "%d", app.media_vol);
    snprintf(keys[10].value, 32, "%d", app.haptic_strength);
	for (int i = 0; i < 8; i++) {
		size_t at = strlen(keys[11].value);
		snprintf(keys[11].value + at, sizeof(keys[11].value) - at, "%s%s", i ? "," : "", QUICK_IDS[app.quick[i]]);
	}
	snprintf(keys[12].value, 32, "%s", app.wifi_suspend ? "on" : "off");
	for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
		keys[17 + g].key = HAPTIC_GROUPS[g].key;
		snprintf(keys[17 + g].value, 32, "%d", app.haptic_group[g]);
	}
	keys[17 + N_HAPTIC_GROUPS].key = "start_wallpaper";
	snprintf(keys[17 + N_HAPTIC_GROUPS].value, sizeof(keys[0].value), "%s", app.start_wall);
	keys[18 + N_HAPTIC_GROUPS].key = "lock_wallpaper";
	snprintf(keys[18 + N_HAPTIC_GROUPS].value, sizeof(keys[0].value), "%s", app.lock_wall);
	keys[19 + N_HAPTIC_GROUPS].key = "nav_center_icon";
	snprintf(keys[19 + N_HAPTIC_GROUPS].value, 32, "%d", app.nav_icon_idx);
	static const char *const sizes[] = { "compact", "standard", "large" };
	keys[20 + N_HAPTIC_GROUPS].key = "display_size";
	snprintf(keys[20 + N_HAPTIC_GROUPS].value, 32, "%s", sizes[app.scale_idx]);
	keys[21 + N_HAPTIC_GROUPS].key = "style";
	snprintf(keys[21 + N_HAPTIC_GROUPS].value, 32, "%s", app.style == 1 ? "dotmatrix" : app.style == 2 ? "w10" : "metro");
	keys[22 + N_HAPTIC_GROUPS].key = "dotmatrix_palette";
	snprintf(keys[22 + N_HAPTIC_GROUPS].value, 32, "%s", dm_palette_names[app.palette]);
	keys[23 + N_HAPTIC_GROUPS].key = "theme";
	snprintf(keys[23 + N_HAPTIC_GROUPS].value, 32, "%s", app.theme ? "light" : "dark");
	keys[24 + N_HAPTIC_GROUPS].key = "frost";
	snprintf(keys[24 + N_HAPTIC_GROUPS].value, 32, "%d", app.frost ? 1 : 0);
	keys[25 + N_HAPTIC_GROUPS].key = "double_tap";
	snprintf(keys[25 + N_HAPTIC_GROUPS].value, 32, "%s", app.double_tap ? "on" : "off");
	keys[26 + N_HAPTIC_GROUPS].key = "tile_alpha";
	snprintf(keys[26 + N_HAPTIC_GROUPS].value, 32, "%d", app.tile_alpha);
	keys[29 + N_HAPTIC_GROUPS].key = "glance_night";
	if (app.glance_night) {
		snprintf(keys[29 + N_HAPTIC_GROUPS].value, 32, "%d-%d", GLANCE_FROM[app.glance_from], GLANCE_TO[app.glance_to]);
	} else {
		snprintf(keys[29 + N_HAPTIC_GROUPS].value, 32, "off");
	}
	keys[28 + N_HAPTIC_GROUPS].key = "glance";
	snprintf(keys[28 + N_HAPTIC_GROUPS].value, 32, "%s", app.glance ? "on" : "off");
	keys[30 + N_HAPTIC_GROUPS].key = "swipe";
	snprintf(keys[30 + N_HAPTIC_GROUPS].value, 32, "%s", app.swipe ? "on" : "off");
	keys[31 + N_HAPTIC_GROUPS].key = "start_picture";
	snprintf(keys[31 + N_HAPTIC_GROUPS].value, 32, "%s", app.pic_in_tiles ? "tiles" : "full");
	keys[32 + N_HAPTIC_GROUPS].key = "find_phone";
	snprintf(keys[32 + N_HAPTIC_GROUPS].value, 32, "%s", app.find_on ? "on" : "off");
	keys[33 + N_HAPTIC_GROUPS].key = "find_word";
	snprintf(keys[33 + N_HAPTIC_GROUPS].value, 80, "%s", app.find_word);
	keys[27 + N_HAPTIC_GROUPS].key = "autocorrect";
	snprintf(keys[27 + N_HAPTIC_GROUPS].value, 32, "%s", app.autocorrect ? "on" : "off");
	snprintf(keys[0].value, 32, "%s", ACCENTS[app.accent].name);
	snprintf(keys[1].value, 32, "%d", app.columns);
	snprintf(keys[2].value, 32, "%s", app.haptics ? "on" : "off");
	snprintf(keys[3].value, 32, "%d", app.brightness);
	snprintf(keys[4].value, 32, "%d", timeouts[app.timeout_idx]);
	snprintf(keys[5].value, 32, "%s", app.dev_demo_tiles ? "on" : "off");
	snprintf(keys[6].value, 32, "%s", app.dev_slow ? "on" : "off");
	snprintf(keys[7].value, 32, "%s", app.dev_touches ? "on" : "off");
	snprintf(keys[8].value, 32, "%s", app.dev_lock ? "on" : "off");
	snprintf(keys[9].value, 32, "%d", menu_speeds[app.menu_speed_idx]);
	zmc.accent = ACCENTS[app.accent].color;
	zmc.theme = app.theme ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;

	char path[512], tmp[512], line[256];
	config_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
	if (!out) {
		if (in) fclose(in);
		return;
	}
	/* lines we do not know are kept as they are */
	while (in && fgets(line, sizeof(line), in)) {
		char copy[256];
		snprintf(copy, sizeof(copy), "%s", line);
		char *eq = strchr(copy, '=');
		bool ours = false;
		if (copy[0] != '#' && eq) {
			*eq = 0;
			char *key = trim(copy);
			for (int i = 0; i < N_KEYS; i++) {
				if (strcmp(key, keys[i].key) == 0) {
					if (!keys[i].written) {
						fprintf(out, "%s = %s\n", keys[i].key, keys[i].value);
					}
					keys[i].written = ours = true;
				}
			}
		}
		if (!ours) fputs(line, out);
	}
	if (in) fclose(in);
	for (int i = 0; i < N_KEYS; i++) {
		if (!keys[i].written) fprintf(out, "%s = %s\n", keys[i].key, keys[i].value);
	}
	fclose(out);
	rename(tmp, path);

	if (system("pkill -HUP -x ztmetro 2>/dev/null") != 0) {}
}

static char *nm_field(char **cursor) {
	char *start = *cursor, *out = start, *in = start;
	if (!start) return "";
	while (*in && *in != ':' && *in != '\n') {
		if (*in == '\\' && in[1]) in++;
		*out++ = *in++;
	}
	*cursor = *in == ':' ? in + 1 : NULL;
	*out = 0;
	return start;
}

/*
 * The Wi-Fi page. NetworkManager takes a second or two to answer, so it is
 * asked in the background: one shell pipeline prints the radio state, the
 * networks in range and the saved connections, and the main loop collects
 * what it prints while the loading dots run. Nothing waits on it.
 */
#define WIFI_QUERY "nmcli radio wifi 2>/dev/null; echo @list; " \
	"nmcli -t -f IN-USE,SSID,SIGNAL,SECURITY device wifi list 2>/dev/null; echo @known; " \
	"nmcli -t -f NAME connection show 2>/dev/null"

static void bt_summary(char *out, size_t size);	/* Bluetooth, below */
static FILE *wifi_pipe;
static char wifi_buf[16384];
static size_t wifi_len;

static void wifi_parse(char *text) {
	int section = 0, n_known = 0;
	static char known[48][64];
	app.n_networks = 0;
	app.wifi_on = false;
	for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
		if (strcmp(line, "@list") == 0 || strcmp(line, "@known") == 0) {
			section++;
		} else if (section == 0) {
			app.wifi_on = strncmp(line, "enabled", 7) == 0;
		} else if (section == 1 && app.n_networks < MAX_NETWORKS) {
			char *cursor = line;
			char *in_use = nm_field(&cursor), *ssid = nm_field(&cursor);
			char *signal = nm_field(&cursor), *security = nm_field(&cursor);
			bool seen = !ssid[0];
			for (int i = 0; i < app.n_networks; i++) {
				if (strcmp(app.networks[i].ssid, ssid) == 0) seen = true;
			}
			if (seen) continue;
			struct network *n = &app.networks[app.n_networks++];
			snprintf(n->ssid, sizeof(n->ssid), "%s", ssid);
			n->signal = atoi(signal);
			n->secured = security[0] && strcmp(security, "--") != 0;
			snprintf(n->security, sizeof(n->security), "%s", n->secured ? security : "open");
			n->in_use = in_use[0] == '*';
		} else if (section == 2 && n_known < 48) {
			char *cursor = line;
			snprintf(known[n_known++], 64, "%s", nm_field(&cursor));
		}
	}
	for (int i = 0; i < app.n_networks; i++) {
		struct network *n = &app.networks[i];
		n->known = n->in_use;
		for (int k = 0; k < n_known; k++) {
			if (strcmp(known[k], n->ssid) == 0) n->known = true;
		}
	}
	if (!app.wifi_on) app.n_networks = 0;
}

/* The network being joined with a password just typed, and that password. */
static char wifi_joining[64], wifi_join_ssid[64], wifi_password[80];
static bool wifi_show_password, wifi_typing;

static void wifi_ready(int fd, void *data) {
	ssize_t n = read(fd, wifi_buf + wifi_len, sizeof(wifi_buf) - 1 - wifi_len);
	if (n > 0) {
		wifi_len += (size_t)n;
		if (wifi_len < sizeof(wifi_buf) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(wifi_pipe);
	wifi_pipe = NULL;
	wifi_buf[wifi_len] = 0;
	wifi_parse(wifi_buf);
	app.wifi_loading = false;
	app.wifi_status[0] = 0;
	if (wifi_joining[0]) {
		/* a network was being joined: did it take? */
		bool joined = false;
		for (int i = 0; i < app.n_networks; i++) {
			joined |= app.networks[i].in_use && strcmp(app.networks[i].ssid, wifi_joining) == 0;
		}
		snprintf(app.wifi_status, sizeof(app.wifi_status), joined ? "connected to %.40s" :
			"could not connect to %.40s: check the password", wifi_joining);
		wifi_joining[0] = 0;
	}
	zmc_busy(false);
	zmc_redraw();
}

/* Ask again, after running `first` (a shell command, or NULL). */
static void wifi_refresh(const char *first) {
	if (wifi_pipe) return;	/* an answer is already on its way */
	char command[1024];
	snprintf(command, sizeof(command), "%s%s" WIFI_QUERY, first ? first : "", first ? "; " : "");
	wifi_pipe = popen(command, "r");
	if (!wifi_pipe) return;
	wifi_len = 0;
	app.wifi_loading = true;
	zmc_watch_fd(fileno(wifi_pipe), wifi_ready, NULL);
	zmc_busy(true);
}

/* The same, waiting for the answer: only for drawing a page into a file. */
static void wifi_load(void) {
	FILE *p = popen(WIFI_QUERY, "r");
	if (!p) return;
	wifi_len = fread(wifi_buf, 1, sizeof(wifi_buf) - 1, p);
	pclose(p);
	wifi_buf[wifi_len] = 0;
	wifi_parse(wifi_buf);
}


/* The hub shows the connection under "Wi-Fi". Asking NetworkManager takes a
 * tenth of a second or more, and a page is drawn on the same thread as every
 * frame, so it is asked in the background: the hub shows what it said last,
 * and is drawn again when a different answer arrives. */
static char summary_now[96];
static uint32_t summary_at;
static FILE *summary_pipe;
static char summary_buf[1024];
static size_t summary_len;

static void summary_parse(const char *text, char *out, size_t size) {
	char line[160];
	snprintf(out, size, "off");
	while (*text) {
		size_t n = strcspn(text, "\n");
		snprintf(line, sizeof(line), "%.*s", (int)(n < sizeof(line) - 1 ? n : sizeof(line) - 1), text);
		text += n + (text[n] ? 1 : 0);
		char *cursor = line;
		char *type = nm_field(&cursor), *state = nm_field(&cursor), *name = nm_field(&cursor);
		if (strcmp(type, "wifi") == 0) {
			if (strcmp(state, "connected") == 0) {
				snprintf(out, size, "%s", name);
			} else if (strcmp(state, "unavailable") != 0) {
				snprintf(out, size, "not connected");
			}
			break;
		}
	}
}

static void summary_ready(int fd, void *data) {
	ssize_t n = read(fd, summary_buf + summary_len, sizeof(summary_buf) - 1 - summary_len);
	if (n > 0) {
		summary_len += (size_t)n;
		if (summary_len < sizeof(summary_buf) - 1) return;	/* more to come */
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(summary_pipe);
	summary_pipe = NULL;
	summary_buf[summary_len] = 0;
	char fresh[96];
	summary_parse(summary_buf, fresh, sizeof(fresh));
	if (strcmp(fresh, summary_now) != 0) {
		snprintf(summary_now, sizeof(summary_now), "%s", fresh);
		zmc_redraw();	/* only when it says something new */
	}
}

static void wifi_summary(char *out, size_t size) {
	uint32_t now = zmc_now_ms();
	if (!zmc.configured) {
		/* drawing a page into a file: wait for the answer */
		FILE *p = popen("nmcli -t -f TYPE,STATE,CONNECTION device 2>/dev/null", "r");
		size_t len = p ? fread(summary_buf, 1, sizeof(summary_buf) - 1, p) : 0;
		if (p) pclose(p);
		summary_buf[len] = 0;
		summary_parse(summary_buf, summary_now, sizeof(summary_now));
	} else if (!summary_pipe && (!summary_at || now - summary_at > 5000)) {
		summary_at = now;
		summary_pipe = popen("nmcli -t -f TYPE,STATE,CONNECTION device 2>/dev/null", "r");
		if (summary_pipe) {
			summary_len = 0;
			zmc_watch_fd(fileno(summary_pipe), summary_ready, NULL);
		}
	}
	snprintf(out, size, "%s", summary_now[0] ? summary_now : "\u2026");
}

/* ---- the mobile network: what ztoscorenetworkingd reports, and the access point ---- */

#define APN_FILE "/etc/ztoscorenetworking/apn"

static struct {
	char sim[16], operator[48], registered[16], tech[8];
	bool data, data_on, known;
} cell;
static char apn_field[3][102] = { "dialogbb", "", "" };	/* apn, user, password */
static int apn_auth, apn_focus = -1;
static char apn_note[96];

static void cell_load(void) {
	char line[128];
	FILE *f = fopen("/run/ztoscorenetworking/status", "r");
	if (!f) f = fopen("/run/zrn-modem/status", "r");
	memset(&cell, 0, sizeof(cell));
	cell.known = f != NULL;
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		char *v = eq + 1;
		v[strcspn(v, "\n")] = 0;
		if (!strcmp(line, "sim")) snprintf(cell.sim, sizeof(cell.sim), "%s", v);
		else if (!strcmp(line, "operator")) snprintf(cell.operator, sizeof(cell.operator), "%s", v);
		else if (!strcmp(line, "registered")) snprintf(cell.registered, sizeof(cell.registered), "%s", v);
		else if (!strcmp(line, "tech")) snprintf(cell.tech, sizeof(cell.tech), "%s", v);
		else if (!strcmp(line, "data")) cell.data = atoi(v) > 0;
		else if (!strcmp(line, "data_on")) cell.data_on = atoi(v) > 0;
	}
	if (f) fclose(f);
	app.mobile_data = cell.data_on;
}

static int brightness_now(void);

/* The shell's dead spots: places on the glass whose contacts it does not
 * pass on (a panel firing ghost touches there). One per line in
 * ~/.config/ztmetro/touch-deadspots; the shell owns the file, Settings only
 * counts them and asks the shell (over its pipe) to clear them. */
static int touch_spots(void) {
	char path[512];
	const char *home = getenv("HOME");
	snprintf(path, sizeof(path), "%s/.config/ztmetro/touch-deadspots", home ? home : "");
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	char line[256];
	int n = 0;
	double u, v, r;
	while (fgets(line, sizeof(line), f)) n += sscanf(line, "%lf %lf %lf", &u, &v, &r) == 3;
	fclose(f);
	return n;
}

/* The count follows the file: the touch map changes it while Settings is
 * behind, and the page is drawn again when it does. */
static void touch_changed(int fd, void *data) {
	(void)data;
	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	while (read(fd, buf, sizeof(buf)) > 0) {}
	zmc_redraw();
}

static void touch_watch(void) {
	static bool watching;
	if (watching) return;
	watching = true;
	char dir[512];
	const char *home = getenv("HOME");
	snprintf(dir, sizeof(dir), "%s/.config/ztmetro", home ? home : "");
	int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0) return;
	if (inotify_add_watch(fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) < 0) {
		close(fd);
		return;
	}
	zmc_watch_fd(fd, touch_changed, NULL);
}

static const char *touch_summary(char *out, size_t size) {
	touch_watch();
	int n = touch_spots();
	if (n) snprintf(out, size, "%d spot%s switched off%s", n, n == 1 ? "" : "s", app.dev_touches ? ", touches shown" : "");
	else snprintf(out, size, app.dev_touches ? "touches shown" : "show touches, switch off spots");
	return out;
}

static double draw_touch(cairo_t *cr) {
	double y = zmc_header(cr, "touch");
	touch_watch();
	y = zmc_switch(cr, y, "Show touches", app.dev_touches, ACT_DEV_TOUCHES);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "A dot under every finger, over every app. A touch the screen is ignoring is drawn as a ring.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	int n = touch_spots();
	char detail[96];
	if (n) snprintf(detail, sizeof(detail), "%d spot%s switched off", n, n == 1 ? "" : "s");
	else snprintf(detail, sizeof(detail), "see every touch, switch off a spot");
	y = zmc_entry(cr, y, "touch map", detail, ACT_TOUCH_MAP, 0);
	if (n) y = zmc_entry(cr, y, "turn all spots back on", "the whole screen takes touches again", ACT_TOUCH_CLEAR, 0);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "If the screen touches itself in one place, open the touch map, tap where it happens and "
		"switch that spot off. A finger that starts there and moves out still counts.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	return y;
}

static bool saver_marked(void);
static double draw_main(cairo_t *cr) {
	double y = zmc_pivot_next(cr, "system", "applications", ACT_OPEN_PAGE, PAGE_APPS);
	char detail[128], wifi[96];

	snprintf(detail, sizeof(detail), "accent: %s, %d columns",
		ACCENTS[app.accent].name, app.columns);
	y = zmc_entry(cr, y, "theme", detail, ACT_OPEN_PAGE, PAGE_THEME);
	y = zmc_entry(cr, y, "navigation bar", "choose the centre icon", ACT_OPEN_PAGE, PAGE_NAVIGATION);

	/* the screen's real level: the config's is only where it last started,
	 * and auto brightness moves on from it */
	int bright_now = brightness_now();
	snprintf(detail, sizeof(detail), "%d%% brightness, %s timeout",
		bright_now > 0 ? bright_now : app.brightness, app.timeout_idx == 4 ? "Never" : "1 min");
	y = zmc_entry(cr, y, "display", detail, ACT_OPEN_PAGE, PAGE_DISPLAY);
	y = zmc_entry(cr, y, "touch", touch_summary(detail, sizeof(detail)), ACT_OPEN_PAGE, PAGE_TOUCH);
	y = zmc_entry(cr, y, "passcode", pc_summary(), ACT_OPEN_PAGE, PAGE_PASSCODE);
	y = zmc_entry(cr, y, "find my phone", app.find_on && strlen(app.find_word) >= 4 ? "on: a text with your word rings it" :
		"off", ACT_OPEN_PAGE, PAGE_FIND);

	wifi_summary(wifi, sizeof(wifi));
	y = zmc_entry(cr, y, "Wi-Fi", wifi, ACT_OPEN_PAGE, PAGE_WIFI);

	bt_summary(detail, sizeof(detail));
	y = zmc_entry(cr, y, "Bluetooth", detail, ACT_OPEN_PAGE, PAGE_BLUETOOTH);

	cell_load();
	snprintf(detail, sizeof(detail), "%s%s%s%s", cell.operator[0] ? cell.operator : "no service",
		cell.tech[0] ? ", " : "", cell.tech, !cell.data_on ? ", data off" : cell.data ?
		", data connected" : ", data on");
	y = zmc_entry(cr, y, "cellular + SIM", detail, ACT_OPEN_PAGE, PAGE_MOBILE);

	snprintf(detail, sizeof(detail), "media %d%%, ring %d%%", app.media_vol, app.ring_vol);
	y = zmc_entry(cr, y, "ringtones + sounds", detail, ACT_OPEN_PAGE, PAGE_AUDIO);

	if (!app.haptics) {
		snprintf(detail, sizeof(detail), "off");
	} else {
		int on = 0;
		for (int g = 0; g < N_HAPTIC_GROUPS; g++) on += app.haptic_group[g] > 0;
		snprintf(detail, sizeof(detail), "on, strength %d%%, %d of %d kinds", app.haptic_strength,
			on, N_HAPTIC_GROUPS);
	}
	y = zmc_entry(cr, y, "haptics", detail, ACT_OPEN_PAGE, PAGE_HAPTICS);

	snprintf(detail, sizeof(detail), "%s, %s, %s, %s\u2026", QUICK_NAMES[app.quick[0]],
		QUICK_NAMES[app.quick[1]], QUICK_NAMES[app.quick[2]], QUICK_NAMES[app.quick[3]]);
	y = zmc_entry(cr, y, "notifications + actions", detail, ACT_OPEN_PAGE, PAGE_QUICK);

	char bat_buf[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), bat_buf, sizeof(bat_buf));
	int bat = bat_buf[0] ? atoi(bat_buf) : 51;
	snprintf(detail, sizeof(detail), "%d%%, %s", bat,
		saver_marked() ? "battery saver on" : "profiles, boost, sleep");
	y = zmc_entry(cr, y, "power management", detail, ACT_OPEN_PAGE, PAGE_POWER);
	y = zmc_entry(cr, y, "storage sense", "what uses the phone's space, and cleaning up", ACT_OPEN_PAGE, PAGE_STORAGE);

	const struct hw_info *hw = hw_info();
	snprintf(detail, sizeof(detail), "%s%s%d cores, %s", hw->soc_short, hw->soc_short[0] ? ", " : "", hw->cores, app.cpu_gov);
	y = zmc_entry(cr, y, "processor", detail, ACT_OPEN_PAGE, PAGE_CPU);

	snprintf(detail, sizeof(detail), "%s%sRAM, swappiness %d", hw->ram, hw->ram[0] ? " " : "", app.swappiness);
	y = zmc_entry(cr, y, "virtual memory", detail, ACT_OPEN_PAGE, PAGE_VM);

	snprintf(detail, sizeof(detail), "%s%s%s%s", hw->gpu_short[0] ? hw->gpu_short : "GPU", hw->gpu_short[0] ? " (" : " ", app.gpu_gov, hw->gpu_short[0] ? ")" : "");
	y = zmc_entry(cr, y, "graphics", detail, ACT_OPEN_PAGE, PAGE_GPU);

	y = zmc_entry(cr, y, "date + region", "date, time zone and regional formats", ACT_OPEN_PAGE, PAGE_DATE);

	update_summary(detail, sizeof(detail));
	y = zmc_entry(cr, y, "phone update", detail, ACT_OPEN_PAGE, PAGE_UPDATE);

	about_summary(detail, sizeof(detail));
	y = zmc_entry(cr, y, "about", detail, ACT_OPEN_PAGE, PAGE_ABOUT);

	return y + 20;
}

/* Read ztapps' already sorted and deduplicated list and its cached glyphs.
 * Keep each list page below the core's hit and texture limits. */
#define SETTINGS_MAX_APPS 1024
#define SETTINGS_APPS_BATCH 64
static struct settings_app {
	char name[256], id[256], key[128];
	cairo_surface_t *icon;
	bool icon_loaded;
} installed_apps[SETTINGS_MAX_APPS];
static int installed_count, installed_selected, installed_batch;
static char background_error[160];

static void settings_cache_path(char *path, size_t size, const char *below) {
	const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
	if (cache && *cache) snprintf(path, size, "%s/ztmetro/%s", cache, below);
	else snprintf(path, size, "%s/.cache/ztmetro/%s", home ? home : "", below);
}

static void installed_load(void) {
	for (int i = 0; i < installed_count; i++)
		if (installed_apps[i].icon) cairo_surface_destroy(installed_apps[i].icon);
	memset(installed_apps, 0, sizeof(installed_apps));
	installed_count = installed_batch = 0;
	bg_reload();
	char path[768], line[2048];
	settings_cache_path(path, sizeof(path), "apps");
	FILE *f = fopen(path, "r");
	if (!f) return;
	while (fgets(line, sizeof(line), f) && installed_count < SETTINGS_MAX_APPS) {
		line[strcspn(line, "\r\n")] = 0;
		char *key = strchr(line, '|'), *command = key ? strchr(key + 1, '|') : NULL;
		if (!command || !line[0]) continue;
		*key++ = 0;
		*command++ = 0;
		char *desktop = strrchr(command, '|');
		if (!desktop || !desktop[1]) continue;
		*desktop++ = 0;
		const char *id = strrchr(desktop, '/');
		id = id ? id + 1 : desktop;
		size_t len = strlen(id);
		if (len <= 8 || strcmp(id + len - 8, ".desktop")) continue;
		struct settings_app *a = &installed_apps[installed_count++];
		snprintf(a->name, sizeof(a->name), "%s", line);
		snprintf(a->key, sizeof(a->key), "%s", key);
		snprintf(a->id, sizeof(a->id), "%.*s", (int)len - 8, id);
	}
	fclose(f);
}

static cairo_surface_t *installed_icon(struct settings_app *a) {
	if (a->icon_loaded) return a->icon;
	a->icon_loaded = true;
	if (!a->key[0] || !strcmp(a->key, "-") || strchr(a->key, '/')) return NULL;
	char path[768], below[160];
	snprintf(below, sizeof(below), "icons/%s.a8", a->key);
	settings_cache_path(path, sizeof(path), below);
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	unsigned char head[8];
	if (fread(head, 1, 8, f) == 8 && !memcmp(head, "ZA8", 3)) {
		int w = head[4] | head[5] << 8, h = head[6] | head[7] << 8;
		if (w > 0 && h > 0 && w <= 512 && h <= 512) {
			cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
			unsigned char *data = cairo_image_surface_get_data(surface);
			int stride = cairo_image_surface_get_stride(surface);
			bool ok = cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS;
			for (int y = 0; y < h && ok; y++) {
				unsigned char row[512];
				ok = fread(row, 1, w, f) == (size_t)w;
				for (int x = 0; x < w && ok; x++)
					((uint32_t *)(data + y * stride))[x] = (uint32_t)row[x] * 0x01010101u;
			}
			if (ok) { cairo_surface_mark_dirty(surface); a->icon = surface; }
			else cairo_surface_destroy(surface);
		}
	}
	fclose(f);
	return a->icon;
}

static void installed_draw_icon(cairo_t *cr, struct settings_app *a, double y) {
	cairo_surface_t *icon = installed_icon(a);
	cairo_save(cr);
	cairo_translate(cr, MARGIN, y + 5);
	if (icon) {
		cairo_scale(cr, 40.0 / cairo_image_surface_get_width(icon), 40.0 / cairo_image_surface_get_height(icon));
		cairo_set_source_surface(cr, icon, 0, 0);
		cairo_paint(cr);
	} else {
		zmc_accent(cr);
		cairo_rectangle(cr, 0, 0, 40, 40);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		char letter[2] = { a->name[0], 0 };
		zmc_text(cr, letter, FONT_SEMILIGHT, 26, 10, 1, 0);
	}
	cairo_restore(cr);
}

static double draw_installed_apps(cairo_t *cr) {
	double y = zmc_header(cr, "apps");
	if (!installed_count) {
		cairo_set_source_rgb(cr, .6, .6, .6);
		return y + zmc_text(cr, "No installed apps found. The app list is still being prepared.",
			FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN);
	}
	int end = installed_batch + SETTINGS_APPS_BATCH;
	if (end > installed_count) end = installed_count;
	if (installed_batch) y = zmc_entry(cr, y, "previous apps", "", ACT_APP_BATCH, -1);
	for (int i = installed_batch; i < end; i++) {
		struct settings_app *a = &installed_apps[i];
		installed_draw_icon(cr, a, y);
		zmc_fg(cr);
		zmc_text_line(cr, a->name, FONT_SEMILIGHT, 22, MARGIN + 52, y, zmc.width - 2 * MARGIN - 52);
		cairo_set_source_rgb(cr, .6, .6, .6);
		zmc_text_line(cr, bg_contains(a->id) ? "Background app" :
			!strncmp(a->id, "waydroid.", 9) ? "Waydroid" :
			!strncmp(a->id, "ztos-android-", 13) ? "Android Translation Layer" : "Installed app",
			FONT_REGULAR, 12, MARGIN + 52, y + 30, zmc.width - 2 * MARGIN - 52);
		zmc_add_hit(0, y - 2, zmc.width, 57, ACT_APP_SELECT, i);
		y += 59;
	}
	if (end < installed_count) y = zmc_entry(cr, y, "more apps", "", ACT_APP_BATCH, 1);
	return y + 20;
}

static double draw_app_detail(cairo_t *cr) {
	double y = zmc_header(cr, "app");
	if (installed_selected < 0 || installed_selected >= installed_count) return y;
	struct settings_app *a = &installed_apps[installed_selected];
	installed_draw_icon(cr, a, y);
	zmc_fg(cr);
	y += zmc_text(cr, a->name, FONT_SEMILIGHT, 24, MARGIN + 52, y, zmc.width - 2 * MARGIN - 52) + 28;
	y = zmc_switch(cr, y, "Background app", bg_contains(a->id), ACT_APP_BACKGROUND);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "Keeps running for notifications when closed or while the screen is off. Uses more battery.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	if (background_error[0]) y += zmc_text(cr, background_error, FONT_REGULAR, 14,
		MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	return y;
}

/* ---- storage sense (Windows 10 Mobile) ---------------------------------------
 * What uses the phone's space: the home folders, Android, what is only
 * temporary (thumbnails, pip's downloads, the App Store's finished builds),
 * the rest of the caches, and the system with its apps (what is left). Sizes
 * come from du, off the drawing thread; clean up removes the temporary ones. */
enum { ST_PICTURES, ST_MUSIC, ST_VIDEOS, ST_DOCS, ST_ANDROID, ST_TEMP, ST_CACHE, ST_N };
static const char *const ST_NAMES[ST_N] = { "Pictures", "Music", "Videos", "Documents + downloads",
	"Android apps", "Temporary files", "Other app data" };
static long long st_kb[ST_N];
static bool st_known, st_cleaning;
static FILE *st_pipe;
static char st_buf[4096];
static size_t st_len;

#define ST_DU "cd \"$HOME\" 2>/dev/null || exit 0; " \
	"for d in Pictures Music Videos Documents Downloads .local/share/waydroid .cache " \
	".cache/thumbnails .cache/pip .cache/ztstore/build; do " \
	"[ -e \"$d\" ] && du -sk \"$d\" 2>/dev/null; done"
/* only what is made again by itself; the App Store's builds not while one runs */
#define ST_CLEAN "[ -n \"$HOME\" ] && [ -d \"$HOME/.cache\" ] && " \
	"rm -rf -- \"$HOME/.cache/thumbnails\" \"$HOME/.cache/pip\"; " \
	"[ -n \"$HOME\" ] && [ -d \"$HOME/.cache/ztstore\" ] && ! pgrep -x makepkg >/dev/null && " \
	"rm -rf -- \"$HOME/.cache/ztstore/build\"; "

static void st_ready(int fd, void *data) {
	(void)data;
	ssize_t n = read(fd, st_buf + st_len, sizeof(st_buf) - 1 - st_len);
	if (n > 0) {
		st_len += (size_t)n;
		if (st_len < sizeof(st_buf) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(st_pipe);
	st_pipe = NULL;
	st_buf[st_len] = 0;
	memset(st_kb, 0, sizeof(st_kb));
	long long cache = 0, temp = 0;
	for (char *line = strtok(st_buf, "\n"); line; line = strtok(NULL, "\n")) {
		long long kb = 0;
		char name[200];
		if (sscanf(line, "%lld %199[^\n]", &kb, name) != 2) continue;
		if (!strcmp(name, "Pictures")) st_kb[ST_PICTURES] = kb;
		else if (!strcmp(name, "Music")) st_kb[ST_MUSIC] = kb;
		else if (!strcmp(name, "Videos")) st_kb[ST_VIDEOS] = kb;
		else if (!strcmp(name, "Documents") || !strcmp(name, "Downloads")) st_kb[ST_DOCS] += kb;
		else if (!strcmp(name, ".local/share/waydroid")) st_kb[ST_ANDROID] = kb;
		else if (!strcmp(name, ".cache")) cache = kb;
		else temp += kb;
	}
	st_kb[ST_TEMP] = temp;
	st_kb[ST_CACHE] = cache > temp ? cache - temp : 0;
	st_known = true;
	st_cleaning = false;
	zmc_busy(false);
	zmc_redraw();
}

static void st_refresh(const char *first) {
	if (st_pipe) return;
	char command[1024];
	snprintf(command, sizeof(command), "%s%s", first ? first : "", ST_DU);
	st_pipe = popen(command, "r");
	if (!st_pipe) return;
	st_len = 0;
	zmc_watch_fd(fileno(st_pipe), st_ready, NULL);
	zmc_busy(true);
}

static void st_size(char *out, size_t size, long long kb) {
	if (kb >= 1024LL * 1024) snprintf(out, size, "%.1f GB", kb / (1024.0 * 1024));
	else if (kb >= 1024) snprintf(out, size, "%.0f MB", kb / 1024.0);
	else snprintf(out, size, "%lld KB", kb);
}

static double draw_storage(cairo_t *cr) {
	double y = zmc_header(cr, "storage sense");
	struct statvfs fs;
	long long total = 0, avail = 0;
	if (statvfs("/", &fs) == 0) {
		total = (long long)fs.f_blocks * (long long)fs.f_frsize / 1024;
		avail = (long long)fs.f_bavail * (long long)fs.f_frsize / 1024;
	}
	long long used = total - avail;
	char a[32], b[32], line[160];
	st_size(a, sizeof(a), used);
	st_size(b, sizeof(b), total);
	zmc_fg(cr);
	snprintf(line, sizeof(line), "%s used of %s", a, b);
	y += zmc_text(cr, line, FONT_SEMILIGHT, 22, MARGIN, y, zmc.width - 2 * MARGIN) + 8;
	/* the whole of it: used in the accent, free in grey */
	double bw = zmc.width - 2 * MARGIN;
	cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
	cairo_rectangle(cr, MARGIN, y, bw, 10);
	cairo_fill(cr);
	zmc_accent(cr);
	cairo_rectangle(cr, MARGIN, y, total > 0 ? bw * (double)used / total : 0, 10);
	cairo_fill(cr);
	y += 18;
	st_size(a, sizeof(a), avail);
	snprintf(line, sizeof(line), "%s free", a);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, line, FONT_REGULAR, 13, MARGIN, y, 0) + 22;
	if (!st_known) {
		if (!st_pipe) st_refresh(NULL);
		cairo_set_source_rgb(cr, .6, .6, .6);
		return y + zmc_text(cr, st_cleaning ? "Cleaning up\u2026" : "Adding it up\u2026", FONT_REGULAR, 14,
			MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	}
	long long counted = 0;
	for (int k = 0; k < ST_N; k++) counted += st_kb[k];
	long long rows[ST_N + 1];
	memcpy(rows, st_kb, sizeof(st_kb));
	rows[ST_N] = used > counted ? used - counted : 0;	/* the system and its apps: the rest */
	for (int k = 0; k <= ST_N; k++) {
		zmc_fg(cr);
		zmc_text_line(cr, k < ST_N ? ST_NAMES[k] : "System and apps", FONT_SEMILIGHT, 20, MARGIN, y, bw - 90);
		st_size(a, sizeof(a), rows[k]);
		double tw = zmc_text_width(a, FONT_REGULAR, 14);
		cairo_set_source_rgb(cr, .6, .6, .6);
		zmc_text(cr, a, FONT_REGULAR, 14, MARGIN + bw - tw, y + 6, 0);
		cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
		cairo_rectangle(cr, MARGIN, y + 34, bw, 4);
		cairo_fill(cr);
		zmc_accent(cr);
		double f = used > 0 ? (double)rows[k] / used : 0;
		cairo_rectangle(cr, MARGIN, y + 34, bw * (f > 1 ? 1 : f), 4);
		cairo_fill(cr);
		y += 54;
	}
	st_size(a, sizeof(a), st_kb[ST_TEMP]);
	snprintf(line, sizeof(line), st_kb[ST_TEMP] > 0 ? "frees about %s" : "nothing to clear now", a);
	y = zmc_entry(cr, y + 8, "clean up temporary files", line, ACT_STORAGE_CLEAN, 0);
	return y + 20;
}

/* ---- find my phone -------------------------------------------------------------
 * A text that is the word set here (any case, nothing else in it) rings the
 * phone at full volume for a minute, through silent; the screen coming on, or
 * the power key, stops it. The shell does it (config find_phone, find_word). */
static int find_focus = -1;
static char find_edit[64];
static double draw_find(cairo_t *cr) {
	double y = zmc_header(cr, "find my phone");
	y = zmc_switch(cr, y, "Ring it with a text", app.find_on, ACT_FIND_TOGGLE);
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "From any phone, text the word below to this one. It rings at full volume for a minute, "
		"even when it is silent. Touch its screen or press a key to stop it.", FONT_REGULAR, 14, MARGIN, y,
		zmc.width - 2 * MARGIN) + 18;
	y = zmc_textbox(cr, y, "Secret word (4 letters or more, no spaces)", find_focus == 0 ? find_edit : app.find_word,
		find_focus == 0, ACT_FIND_WORD, 0);
	if (find_focus == 0) y = zmc_entry(cr, y, "save", strlen(find_edit) >= 4 ? "keep this word" : "at least 4 letters",
		ACT_FIND_SAVE, 0);
	return y + 20;
}

/* ---- Apps Corner (Windows 10 Mobile) ----------------------------------------
 * The apps chosen here (their desktop ids, one a line in
 * ~/.config/ztmetro/corner) are all Start has while it is on: nothing else
 * starts, the app list and the settings are out of reach. The shell starts it
 * on "corner on"; unlocking the phone (with its passcode, if it has one) ends it. */
#define CORNER_MAX 16
static char corner_ids[CORNER_MAX][256];
static int corner_n = -1;

static void corner_path(char *out, size_t size) {
	snprintf(out, size, "%s/.config/ztmetro/corner", getenv("HOME") ? getenv("HOME") : "");
}

static void corner_load(void) {
	char path[512], line[300];
	corner_path(path, sizeof(path));
	corner_n = 0;
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f) && corner_n < CORNER_MAX) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0]) snprintf(corner_ids[corner_n++], sizeof(corner_ids[0]), "%s", line);
	}
	if (f) fclose(f);
}

static bool corner_has(const char *id) {
	for (int i = 0; i < corner_n; i++) if (!strcmp(corner_ids[i], id)) return true;
	return false;
}

static void corner_save(void) {
	char path[512], tmp[520];
	corner_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < corner_n; i++) fprintf(f, "%s\n", corner_ids[i]);
	if (fclose(f) == 0) rename(tmp, path);
}

static double draw_corner(cairo_t *cr) {
	double y = zmc_header(cr, "Apps Corner");
	if (corner_n < 0) corner_load();
	static bool listed;
	if (!installed_count && !listed) { listed = true; installed_load(); }
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "Hand the phone to someone with only these apps on Start. To leave Apps Corner, "
		"lock the phone and unlock it. Set a passcode, so that only you can.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 16;
	y = zmc_entry(cr, y, "start Apps Corner", corner_n ? (corner_n == 1 ? "with 1 app" : "with the apps below")
		: "choose at least one app first", ACT_CORNER_START, 0);
	if (!installed_count) {
		return y + zmc_text(cr, "The app list is still being prepared.", FONT_REGULAR, 14, MARGIN, y,
			zmc.width - 2 * MARGIN);
	}
	int end = installed_batch + SETTINGS_APPS_BATCH;
	if (end > installed_count) end = installed_count;
	if (installed_batch) y = zmc_entry(cr, y, "previous apps", "", ACT_APP_BATCH, -1);
	for (int i = installed_batch; i < end; i++) {
		struct settings_app *a = &installed_apps[i];
		bool in = corner_has(a->id);
		installed_draw_icon(cr, a, y);
		zmc_fg(cr);
		zmc_text_line(cr, a->name, FONT_SEMILIGHT, 22, MARGIN + 52, y, zmc.width - 2 * MARGIN - 52 - 64);
		cairo_set_source_rgb(cr, .6, .6, .6);
		zmc_text_line(cr, in ? "In Apps Corner" : "", FONT_REGULAR, 12, MARGIN + 52, y + 30, zmc.width - 2 * MARGIN - 52);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 10, in);
		zmc_add_hit(0, y - 2, zmc.width, 57, ACT_CORNER_APP, i);
		y += 59;
	}
	if (end < installed_count) y = zmc_entry(cr, y, "more apps", "", ACT_APP_BATCH, 1);
	return y + 20;
}

/* The hub's second tab: what belongs to the system's own programs. */
static double draw_apps(cairo_t *cr) {
	double y = zmc_pivot_next(cr, "applications", "system", ACT_OPEN_PAGE, PAGE_MAIN);
	char detail[128];
	y = zmc_entry(cr, y, "apps", "choose apps that run in the background", ACT_OPEN_PAGE, PAGE_INSTALLED_APPS);
	y = zmc_entry(cr, y, "Apps Corner", "only the apps you choose, for someone else", ACT_OPEN_PAGE, PAGE_CORNER);
	droidloom_load();
	if (app.dl_installed) {
		droidloom_summary(detail, sizeof(detail));
		y = zmc_entry(cr, y, "droidloom", detail, ACT_OPEN_PAGE, PAGE_DROIDLOOM);
	}
	y = zmc_entry(cr, y, "keyboard", app.haptics ? "vibrate on touch: on" : "vibrate on touch: off",
		ACT_OPEN_PAGE, PAGE_KEYBOARD);

	/* Performance and Dynamic Boost System now live under Power Management
	 * (system tab). */

	y = zmc_entry(cr, y, "developer tests", "demo tiles, slow motion, ZrnDevTest", ACT_OPEN_PAGE, PAGE_DEV);

	y = zmc_entry(cr, y, "ZrnDevTest", "logs, sensors and system state", ACT_DEV_OPEN_TEST, 0);
	return y + 20;
}

/* ---- wallpapers: the photos to choose from ---------------------------------- */

/* The photos ship in /usr/local/share/backgrounds/ztos, one folder per
 * series (Lumia 1020, Lumia 1520, ..., "Your photos" is ~/Pictures). Each
 * shipped photo has a small cover-cropped copy in .thumbs/<folder>/ made
 * when the set is installed, so the picker never decodes a full photo to
 * draw a tile. */
#define WALL_ROOT	"/usr/local/share/backgrounds/ztos"
#define MAX_WALLS	400
#define MAX_CATS	16
static char walls[MAX_WALLS][256];	/* every photo, grouped by category */
static char wall_thumb_path[MAX_WALLS][256];	/* its shipped thumb, or "" */
static int wall_cat[MAX_WALLS];		/* its category index */
static cairo_surface_t *wall_thumbs[MAX_WALLS];
static char cat_name[MAX_CATS][64];
static int cat_first[MAX_CATS], cat_count[MAX_CATS];	/* walls[cat_first..+count) */
static int n_walls = -1;	/* -1: not looked for yet */
static int n_cats;
static int wall_cat_open = -1;	/* the category on the picker's page; -1: the categories */

/* A photo scaled to cover pw x ph pixels, cropped about its middle. */
static cairo_surface_t *thumb_cover(const char *path, int pw, int ph) {
	GdkPixbuf *src = gdk_pixbuf_new_from_file_at_scale(path, pw * 3, ph * 3, TRUE, NULL);
	if (!src) return NULL;
	GdkPixbuf *up = gdk_pixbuf_apply_embedded_orientation(src);
	g_object_unref(src);
	int sw = gdk_pixbuf_get_width(up), sh = gdk_pixbuf_get_height(up);
	double k = fmax((double)pw / sw, (double)ph / sh);
	int cw = (int)ceil(sw * k), ch = (int)ceil(sh * k);
	GdkPixbuf *sc = gdk_pixbuf_scale_simple(up, cw, ch, GDK_INTERP_BILINEAR);
	g_object_unref(up);
	if (!sc) return NULL;
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
	cairo_surface_flush(out);
	int ox = (cw - pw) / 2, oy = (ch - ph) / 2, n = gdk_pixbuf_get_n_channels(sc);
	int ss = gdk_pixbuf_get_rowstride(sc), ds = cairo_image_surface_get_stride(out);
	const guchar *sp = gdk_pixbuf_read_pixels(sc);
	unsigned char *dp = cairo_image_surface_get_data(out);
	for (int y = 0; y < ph; y++) {
		const guchar *row = sp + (size_t)(y + oy) * ss + (size_t)ox * n;
		uint32_t *d = (uint32_t *)(dp + (size_t)y * ds);
		for (int x = 0; x < pw; x++, row += n) {
			uint32_t a = n == 4 ? row[3] : 255;
			d[x] = a << 24 | (uint32_t)(row[0] * a / 255) << 16 |
				(uint32_t)(row[1] * a / 255) << 8 | (uint32_t)(row[2] * a / 255);
		}
	}
	cairo_surface_mark_dirty(out);
	g_object_unref(sc);
	return out;
}

static int cmp_name(const void *a, const void *b) {
	return strcasecmp(a, b);
}

/* the image files in dir, sorted, into names; how many */
static int list_photos(const char *dir, char names[][256], int max) {
	DIR *d = opendir(dir);
	struct dirent *e;
	int n = 0;
	while (d && (e = readdir(d)) && n < max) {
		const char *dot = strrchr(e->d_name, '.');
		if (!dot || (strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg") &&
				strcasecmp(dot, ".png") && strcasecmp(dot, ".webp"))) continue;
		snprintf(names[n++], 256, "%s", e->d_name);
	}
	if (d) closedir(d);
	qsort(names, n, 256, cmp_name);
	return n;
}

static void walls_add(int cat, const char *dir, const char *file, const char *thumb_dir) {
	if (n_walls >= MAX_WALLS) return;
	int k = n_walls++;
	snprintf(walls[k], sizeof(walls[k]), "%s/%s", dir, file);
	wall_cat[k] = cat;
	wall_thumb_path[k][0] = 0;
	if (thumb_dir) {
		char thumb[300];
		snprintf(thumb, sizeof(thumb), "%s/%s.jpg", thumb_dir, file);	/* the whole name */
		if (access(thumb, R_OK) == 0) snprintf(wall_thumb_path[k], sizeof(wall_thumb_path[k]), "%s", thumb);
	}
	cat_count[cat]++;
}

static void walls_scan(void) {
	static char folders[MAX_CATS][256], photos[MAX_WALLS][256];
	const char *home = getenv("HOME");
	n_walls = n_cats = 0;
	/* the shipped series: one category per folder, in name order */
	DIR *top = opendir(WALL_ROOT);
	struct dirent *e;
	int nd = 0;
	while (top && (e = readdir(top)) && nd < MAX_CATS) {
		if (e->d_name[0] == '.') continue;
		char path[300];
		snprintf(path, sizeof(path), "%s/%s", WALL_ROOT, e->d_name);
		struct stat st;
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) snprintf(folders[nd++], 256, "%s", e->d_name);
	}
	if (top) closedir(top);
	qsort(folders, nd, 256, cmp_name);
	for (int c = 0; c < nd; c++) {
		char dir[300], thumbs[300];
		snprintf(dir, sizeof(dir), "%s/%s", WALL_ROOT, folders[c]);
		snprintf(thumbs, sizeof(thumbs), "%s/.thumbs/%s", WALL_ROOT, folders[c]);
		int np = list_photos(dir, photos, MAX_WALLS);
		if (np == 0) continue;
		int cat = n_cats++;
		snprintf(cat_name[cat], sizeof(cat_name[cat]), "%s", folders[c]);
		cat_first[cat] = n_walls;
		cat_count[cat] = 0;
		for (int j = 0; j < np; j++) walls_add(cat, dir, photos[j], thumbs);
	}
	/* the user's own photos, last */
	if (n_cats < MAX_CATS) {
		char pics[300], wallsdir[300];
		snprintf(pics, sizeof(pics), "%s/Pictures", home ? home : "");
		snprintf(wallsdir, sizeof(wallsdir), "%s/Pictures/Wallpapers", home ? home : "");
		static char mine[MAX_WALLS][256];
		int cat = n_cats, total = 0;
		cat_first[cat] = n_walls;
		cat_count[cat] = 0;
		for (int d = 0; d < 2; d++) {
			const char *dir = d ? wallsdir : pics;
			int np = list_photos(dir, mine, MAX_WALLS - total);
			for (int j = 0; j < np && n_walls < MAX_WALLS; j++) {
				walls_add(cat, dir, mine[j], NULL);
				total++;
			}
		}
		if (cat_count[cat] > 0) {
			snprintf(cat_name[cat], sizeof(cat_name[cat]), "Your photos");
			n_cats++;
		}
	}
}

/* A photo's picker thumbnail: the shipped thumb (a small compressed copy;
 * a photo without one is decoded at a reduced size, never at full size). Made
 * a few a tick on the timer, never while drawing. A grid photo is drawn by
 * wall_overlay on the GPU, swivelling in when it arrives and out when the
 * category goes; the page itself keeps only the grey tile under it. */
#define WALL_PW			216
#define WALL_PH			384
#define WALL_FRAME_MS		16
#define WALL_PER_TICK		2
#define WALL_SWIVEL_IN_MS	((uint32_t)ZB_SWIVEL_IN_MS)	/* see zrnboard.h */
#define WALL_SWIVEL_OUT_MS	((uint32_t)ZB_SWIVEL_OUT_MS)
#define WALL_PHOTO_IN_MS	120.0	/* a photo made late, over its cell */
#define WALL_TURN_MS		480	/* the page's rows turning in, before the photos */
#define WALL_LEAVE_MS		400	/* a category leaving: its cells swivel out, then the page turns */
static unsigned char wall_state[MAX_WALLS];	/* 0 not made, 1 queued, 2 made, 3 failed */
static uint32_t wall_arrive[MAX_WALLS];		/* when a made photo swivels in */
static int wall_queue[MAX_WALLS], wall_q_n, wall_q_head;
static bool wall_ticking;
static uint32_t wall_busy_until;		/* a photo still swivelling in */
static uint32_t wall_leave_at;			/* 0: not leaving */
static double wall_grid_top;			/* the page y of the grid's first row */
static uint32_t wall_open_at;			/* when the category's cells start to swivel in */

static void wall_tick(void);

static void wall_kick(void) {
	if (!wall_ticking) {
		wall_ticking = true;
		zmc_every(WALL_FRAME_MS, wall_tick);
	}
}

/* Only the worker touches compressed images and disk. The UI receives a
 * finished immutable surface through the queue, then uploads it on first draw. */
struct wall_result {
	int k;
	cairo_surface_t *surface;
};
static GAsyncQueue *wall_jobs, *wall_results;
static int wall_pending;
static cairo_surface_t *wall_atlas[MAX_CATS];
static unsigned wall_atlas_revision[MAX_CATS];

static gpointer wall_worker(gpointer unused) {
	(void)unused;
	for (;;) {
		int k = GPOINTER_TO_INT(g_async_queue_pop(wall_jobs)) - 1;
		const char *path = wall_thumb_path[k][0] ? wall_thumb_path[k] : walls[k];
		struct stat st = {0};
		stat(path, &st);
		char *identity = g_strdup_printf("v1:%s:%ld:%ld:%ld:%d:%d", path,
			(long)st.st_mtime, (long)st.st_mtim.tv_nsec, (long)st.st_size, WALL_PW, WALL_PH);
		char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
		char *dir = g_build_filename(g_get_user_cache_dir(), "ztmetro", "wallpaper-thumbs", NULL);
		char *file = g_strdup_printf("%s/%s.png", dir, key);
		cairo_surface_t *surface = cairo_image_surface_create_from_png(file);
		if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS ||
				cairo_image_surface_get_width(surface) != WALL_PW ||
				cairo_image_surface_get_height(surface) != WALL_PH) {
			cairo_surface_destroy(surface);
			surface = thumb_cover(path, WALL_PW, WALL_PH);
			if (surface && g_mkdir_with_parents(dir, 0700) == 0) {
				char *tmp = g_strdup_printf("%s.%ld.tmp", file, (long)getpid());
				if (cairo_surface_write_to_png(surface, tmp) == CAIRO_STATUS_SUCCESS) rename(tmp, file);
				unlink(tmp);
				g_free(tmp);
			}
		}
		struct wall_result *result = g_new(struct wall_result, 1);
		*result = (struct wall_result){ k, surface };
		g_async_queue_push(wall_results, result);
		g_free(identity); g_free(key); g_free(dir); g_free(file);
	}
	return NULL;
}

static void wall_make(int k) {
	if (!wall_jobs) {
		wall_jobs = g_async_queue_new();
		wall_results = g_async_queue_new();
		GThread *thread = g_thread_new("wallpaper-thumbs", wall_worker, NULL);
		g_thread_unref(thread);
	}
	wall_pending++;
	g_async_queue_push(wall_jobs, GINT_TO_POINTER(k + 1));
}

/* the frame timer: a couple of photos made, the category sent away when its
 * time is up, and frames while anything is swivelling */
static void wall_tick(void) {
	uint32_t now = zmc_now_ms();
	int made = 0, submitted = 0;
	while (wall_q_head < wall_q_n && submitted < WALL_PER_TICK) {
		int k = wall_queue[wall_q_head++];
		if (wall_state[k] != 1) continue;
		wall_state[k] = 4; /* decoding on the worker */
		wall_make(k);
		submitted++;
	}
	struct wall_result *result;
	while (wall_results && (result = g_async_queue_try_pop(wall_results))) {
		int k = result->k;
		wall_thumbs[k] = result->surface;
		wall_state[k] = result->surface ? 2 : 3;
		wall_arrive[k] = now;
		uint32_t until = now + WALL_SWIVEL_IN_MS;
		/* A fast cache hit must not end the timer before the category's
		 * delayed, staggered cards have finished coming in. */
		if (!wall_busy_until || (int32_t)(until - wall_busy_until) > 0) wall_busy_until = until;
		if (result->surface) {
			int cat = wall_cat[k], cell = k - cat_first[cat];
			if (!wall_atlas[cat]) wall_atlas[cat] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
				3 * WALL_PW, ((cat_count[cat] + 2) / 3) * WALL_PH);
			cairo_t *cr = cairo_create(wall_atlas[cat]);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_surface(cr, result->surface, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH);
			cairo_rectangle(cr, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH, WALL_PW, WALL_PH);
			cairo_fill(cr);
			cairo_destroy(cr);
			wall_atlas_revision[cat]++;
		}
		wall_pending--;
		made++;
		g_free(result);
	}
	if (wall_leave_at && (int32_t)(now - wall_leave_at) >= WALL_LEAVE_MS) {
		wall_leave_at = 0;
		zmc_turn(-1);			/* the page turns back to the categories */
		wall_cat_open = -1;
	}
	if (made && wall_cat_open < 0 && !wall_pending && wall_q_head == wall_q_n) zmc_redraw();	/* the categories' photos are in their page */
	bool busy = wall_leave_at || wall_pending || wall_q_head < wall_q_n || (int32_t)(wall_busy_until - now) > 0;
	if (busy) {
		zmc_present();
		return;
	}
	wall_q_n = wall_q_head = 0;
	wall_ticking = false;
	zmc_every(0, NULL);
}

/* the thumbnail if it is made; otherwise it is queued (NULL until then) */
static cairo_surface_t *wall_thumb(int k) {
	if (wall_state[k] == 0) {
		wall_state[k] = 1;
		wall_queue[wall_q_n++] = k;
		wall_kick();
	}
	return wall_state[k] == 2 ? wall_thumbs[k] : NULL;
}

/* made now, for the photos a page is about to show, before it turns in */
static void wall_prefetch(int k) {
	(void)wall_thumb(k);
}

/* the curves of DevTest's animations (Iris's Exp and Log, weights as there) */
static void wall_card(cairo_surface_t *img, unsigned rev, double x, double y, double w, double h,
		double deg, double alpha, int cell) {
	double a = deg * M_PI / 180, c[4][3];
	for (int i = 0; i < 4; i++) {
		double lx = (i & 1) ? w : 0, u = ((i & 2) ? h : 0) - h / 2;
		c[i][0] = x + lx;
		c[i][1] = y + h / 2 + u * cos(a);	/* about its own middle */
		c[i][2] = u * sin(a);
	}
	if (cell < 0) zmc_gpu_quad(img, rev, c, alpha);
	else zmc_gpu_quad_region(img, rev, (cell % 3) * WALL_PW, (cell / 3) * WALL_PH,
		WALL_PW, WALL_PH, c, alpha);
}

/* How many photos across the grid has: three in portrait; in landscape one
 * for every 110 points, or a tile (16:9 standing) is taller than the screen. */
static int wall_cols(void) {
	int cols = zmc_landscape() ? zmc.width / 110 : 3;
	return cols < 3 ? 3 : cols;
}

/* the grid's cells and photos, on the GPU over the page: each swivels in by
 * itself, staggered, when the category opens and out when it leaves, then the
 * page turns back. A cell is a grey quad; its photo fades in over it when made.
 * DotMatrix has no turn: each cell fades, as dots do not take perspective. */
static cairo_surface_t *wall_grey;

static void wall_overlay(int page) {
	if (page != PAGE_WALLS || wall_cat_open < 0 || n_walls < 0) return;
	if (!wall_grey) {
		wall_grey = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
		*(uint32_t *)cairo_image_surface_get_data(wall_grey) = 0xff1e1e1e;
		cairo_surface_mark_dirty(wall_grey);
	}
	uint32_t now = zmc_now_ms();
	int cols = wall_cols();
	double gap = 8, tw = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols, th = tw * 16.0 / 9.0;
	int c = wall_cat_open;
	const char *current = app.wall_target == 2 ? app.lock_wall : app.start_wall;
	unsigned col = ACCENTS[app.accent].color;
	double ar = ((col >> 16) & 255) / 255.0, ag = ((col >> 8) & 255) / 255.0, ab = (col & 255) / 255.0;
	bool leaving = wall_leave_at != 0, dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	uint32_t t0 = leaving ? wall_leave_at : wall_open_at;
	if ((int32_t)(now - t0) < 0) return;	/* the page is still turning */
	for (int i = 1; i <= cat_count[c]; i++) {
		int k = cat_first[c] + i - 1;
		double x = MARGIN + (i % cols) * (tw + gap), y = wall_grid_top + (i / cols) * (th + gap) - zmc.scroll;
		if (y + th < zmc_header_h() || y > zmc.height) continue;
		double own = (int32_t)(now - t0) - zb_delay(i), run = leaving ? ZB_SWIVEL_OUT_MS : ZB_SWIVEL_IN_MS;
		if (own < 0 && !leaving) continue;	/* its turn has not come */
		if (own >= run && leaving) continue;	/* gone */
		double e = zb_swivel_ease(own / run, !leaving);
		double deg = leaving ? ZB_SWIVEL_OUT_DEG * e : ZB_SWIVEL_IN_DEG * (1 - e), alpha = 1;
		if (dots) {
			alpha = leaving ? 1 - e : e;
			deg = 0;
		}
		if (alpha > 0) wall_card(wall_grey, 1, x, y, tw, th, deg, alpha, -1);
		/* the photo, over its cell, from when it arrived */
		if (wall_state[k] != 2 || (int32_t)(now - wall_arrive[k]) < 0) continue;
		double photo = leaving ? alpha : alpha * fmin(1, (now - wall_arrive[k]) / WALL_PHOTO_IN_MS);
		if (photo <= 0) continue;
		wall_card(wall_atlas[c], wall_atlas_revision[c], x, y, tw, th, deg, photo, k - cat_first[c]);
		if (!leaving && own >= run && current[0] && strcmp(current, walls[k]) == 0) {
			zmc_gpu_rect(x, y, tw, 4, ar, ag, ab);
			zmc_gpu_rect(x, y + th - 4, tw, 4, ar, ag, ab);
			zmc_gpu_rect(x, y, 4, th, ar, ag, ab);
			zmc_gpu_rect(x + tw - 4, y, 4, th, ar, ag, ab);
		}
	}
}

/* what the GPU draws over the page each frame: the wallpaper grid, the boost network */
static void settings_overlay(int page) {
	wall_overlay(page);
	ib_overlay(page);
}

/* a thumbnail covering a w x h box at (x, y), its image as drawn */
static void draw_wall_tile(cairo_t *cr, cairo_surface_t *img, double x, double y, double w, double h) {
	if (!img) {
		cairo_set_source_rgb(cr, 0.2, 0.2, 0.2);
		cairo_rectangle(cr, x, y, w, h);
		cairo_fill(cr);
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);
	/* cover the tile, cropped about the middle: a photo keeps its shape */
	double iw = cairo_image_surface_get_width(img), ih = cairo_image_surface_get_height(img);
	double k = fmax(w / iw, h / ih);
	cairo_translate(cr, x + (w - iw * k) / 2, y + (h - ih * k) / 2);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, img, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* the picker's first row: what Start and the lock screen take the photo for */
static double draw_wall_targets(cairo_t *cr, double y) {
	static const char *targets[] = { "start + lock", "start", "lock screen" };
	double gap = 8;
	double btn_w = (zmc.width - 2 * MARGIN - 2 * gap) / 3.0;
	for (int i = 0; i < 3; i++) {
		double bx = MARGIN + i * (btn_w + gap);
		if (app.wall_target == i) zmc_set_rgb(cr, ACCENTS[app.accent].color);
		else cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
		cairo_rectangle(cr, bx, y, btn_w, 36);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, targets[i], FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_WALL_TARGET, i);
	}
	return y + 36 + 16;
}

/* the categories, two across, each with its first photo and how many */
static double draw_wall_categories(cairo_t *cr, double y) {
	double gap = 10;
	double tw = (zmc.width - 2 * MARGIN - gap) / 2.0, th = tw * 0.62;
	for (int c = 0; c < n_cats; c++) {
		double x = MARGIN + (c % 2) * (tw + gap), ty = y + (c / 2) * (th + gap);
		int first = cat_first[c];
		draw_wall_tile(cr, wall_thumb(first), x, ty, tw, th);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
		cairo_rectangle(cr, x, ty + th - 46, tw, 46);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, cat_name[c], FONT_SEMILIGHT, 15, x + 8, ty + th - 40, tw - 16);
		char n[24];
		snprintf(n, sizeof(n), "%d", cat_count[c]);
		zmc_text(cr, n, FONT_REGULAR, 12, x + 8, ty + th - 20, tw - 16);
		zmc_add_hit(x, ty, tw, th, ACT_WALL_CAT, c);
	}
	return y + ((n_cats + 1) / 2) * (th + gap);
}

/* one category's photos, three across, "none" first */
static double draw_wall_grid(cairo_t *cr, double y) {
	double gap = 8;
	const char *current = app.wall_target == 2 ? app.lock_wall : app.start_wall;
	int cols = wall_cols();
	double tw = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols, th = tw * 16.0 / 9.0;
	int c = wall_cat_open;
	int count = cat_count[c];
	wall_grid_top = y;
	for (int i = 0; i <= count; i++) {
		double x = MARGIN + (i % cols) * (tw + gap), ty = y + (i / cols) * (th + gap);
		bool chosen;
		if (i == 0) {
			cairo_set_source_rgb(cr, 0.12, 0.12, 0.12);
			cairo_rectangle(cr, x, ty, tw, th);
			cairo_fill(cr);
			cairo_set_source_rgb(cr, 0.75, 0.75, 0.75);
			zmc_text(cr, "none", FONT_SEMILIGHT, 18, x + 10, ty + th - 32, 0);
			chosen = !current[0];
			zmc_add_hit(x, ty, tw, th, ACT_WALL, 0);
		} else {
			int k = cat_first[c] + i - 1;
			wall_thumb(k);		/* made in the background; the cell and photo are wall_overlay's */
			chosen = strcmp(current, walls[k]) == 0;
			zmc_add_hit(x, ty, tw, th, ACT_WALL, k + 1);
		}
		if (chosen) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_set_line_width(cr, 4);
			cairo_rectangle(cr, x + 2, ty + 2, tw - 4, th - 4);
			cairo_stroke(cr);
		}
	}
	return y + ((count + 1 + cols - 1) / cols) * (th + gap);
}

/* the whole picker page: targets, then the categories or one of them */
static double draw_wallpapers(cairo_t *cr) {
	if (n_walls < 0) walls_scan();
	double y = zmc_header(cr, wall_cat_open >= 0 ? cat_name[wall_cat_open] : "background");
	y = draw_wall_targets(cr, y);
	if (wall_cat_open < 0) {
		y = zmc_entry(cr, y, "download backgrounds", "from KDE, GNOME and Wikimedia Commons",
			ACT_OPEN_PAGE, PAGE_WALLGET) + 8;
		y = draw_wall_categories(cr, y);
		if (n_cats == 0) {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
			zmc_text(cr, "No photos found.", FONT_REGULAR, 13, MARGIN, y, 0);
			y += 24;
		}
	} else {
		y = draw_wall_grid(cr, y);
	}
	return y + 24;
}

/* the theme page's row: the photo it has now, opening the picker */
static double draw_wall_row(cairo_t *cr, double y) {
	if (n_walls < 0) walls_scan();
	const char *current = app.start_wall[0] ? app.start_wall : "none";
	const char *slash = strrchr(current, '/');
	char detail[96];
	snprintf(detail, sizeof(detail), "%s", slash ? slash + 1 : current);
	return zmc_entry(cr, y, "background photo", detail, ACT_OPEN_PAGE, PAGE_WALLS) + 24;
}

/* A photo was added to ~/Pictures/Wallpapers: the picker looks again, its
 * thumbnails made again, when nothing is being made now (else next time). */
static void wall_forget(void) {
	if (wall_pending || wall_ticking || n_walls < 0) return;
	for (int k = 0; k < n_walls; k++) {
		if (wall_thumbs[k]) cairo_surface_destroy(wall_thumbs[k]);
		wall_thumbs[k] = NULL;
		wall_state[k] = 0;
	}
	for (int c = 0; c < MAX_CATS; c++) {
		if (wall_atlas[c]) cairo_surface_destroy(wall_atlas[c]);
		wall_atlas[c] = NULL;
	}
	n_walls = -1;
}

#include "wallget.h"

/* The accent picker, as the phone's: four swatches a row, each row a strip
 * that the page change turns in on its own, 33 ms after the one above
 * (TurnstileFeatherList in UIXMobile; the core's ROW_STAGGER_MS). */
/* The DotMatrix style's palettes in the accent picker's place: each its two
 * colours as dots, its name under them. */
static double draw_palettes(cairo_t *cr) {
	double y = zmc_header(cr, "palettes");
	double gap = 10, side = (zmc.width - 2 * MARGIN - 2 * gap) / 3;
	for (int i = 0; i < DM_PALETTES; i++) {
		double x = MARGIN + (i % 3) * (side + gap), sy = y + (i / 3) * (side + 34 + gap);
		dm_map_raw++;	/* its own colours, not the palette in use */
		zmc_set_rgb(cr, dm_palettes[i][0]);
		cairo_rectangle(cr, x, sy, side, side * 0.66);
		cairo_fill(cr);
		zmc_set_rgb(cr, dm_palettes[i][1]);
		cairo_rectangle(cr, x, sy + side * 0.72, side, side * 0.28);
		cairo_fill(cr);
		dm_map_raw--;
		cairo_set_source_rgb(cr, i == app.palette ? 1 : 0.6, i == app.palette ? 1 : 0.6, i == app.palette ? 1 : 0.6);
		zmc_text(cr, dm_palette_names[i], FONT_REGULAR, 14, x, sy + side + 6, 0);
		if (i == app.palette) {
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_set_line_width(cr, 3);
			cairo_rectangle(cr, x - 4, sy - 4, side + 8, side + 30);
			cairo_stroke(cr);
		}
		zmc_add_hit(x, sy, side, side + 30, ACT_PALETTE, i);
	}
	return y + 2 * (side + 34 + gap) + 20;
}

static double draw_accents(cairo_t *cr) {
	if (zmc.style == ZMC_STYLE_DOTMATRIX) return draw_palettes(cr);
	double y = zmc_header(cr, "accents");
	double gap = 10, side = (zmc.width - 2 * MARGIN - 3 * gap) / 4;
	int rows = (N_ACCENTS + 3) / 4;
	for (int row = 0; row < rows; row++) {
		double sy = y + row * (side + gap);
		for (int i = row * 4; i < N_ACCENTS && i < row * 4 + 4; i++) {
			double x = MARGIN + (i % 4) * (side + gap);
			zmc_set_rgb(cr, ACCENTS[i].color);
			cairo_rectangle(cr, x, sy, side, side);
			cairo_fill(cr);
			if (i == app.accent) {
				cairo_set_source_rgb(cr, 1, 1, 1);
				cairo_set_line_width(cr, 3);
				cairo_rectangle(cr, x + 1.5, sy + 1.5, side - 3, side - 3);
				cairo_stroke(cr);
			}
			zmc_add_hit(x, sy, side, side, ACT_ACCENT, i);
		}
		/* the row itself, after its swatches (the first hit under a finger
		 * wins): it is what makes the row one strip of the turnstile */
		zmc_add_hit(0, sy, zmc.width, side, 0, 0);
	}
	return y + rows * (side + gap) + 20;
}

/* ---- the accent picker: Swivel over the page, not a page ---------------------
 * As the phone's (a Lumia 1020's, on video): the box lights up, the old page
 * goes, the label is there and the colours swivel in, each by itself;
 * chosen, they swivel out and the old page is back with it. */

static double accent_box_y;	/* on the theme page */
static bool board_unsaved;

static void accent_closed(void) {
	if (board_unsaved) {
		board_unsaved = false;
		config_save();
	}
}

static void accent_cell(cairo_t *cr, int i, double w, double h) {
	zmc_set_rgb(cr, ACCENTS[i].color);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	if (i == app.accent) {
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, 3);
		cairo_rectangle(cr, 1.5, 1.5, w - 3, h - 3);
		cairo_stroke(cr);
	}
}

static void palette_cell(cairo_t *cr, int i, double w, double h) {
	dm_map_raw++;	/* its own colours, not the palette in use */
	zmc_set_rgb(cr, dm_palettes[i][0]);
	cairo_rectangle(cr, 4, 4, w - 8, w * 0.62);
	cairo_fill(cr);
	zmc_set_rgb(cr, dm_palettes[i][1]);
	cairo_rectangle(cr, 4, 4 + w * 0.68, w - 8, w * 0.26);
	cairo_fill(cr);
	dm_map_raw--;
	double k = i == app.palette ? 1 : 0.6;
	cairo_set_source_rgb(cr, k, k, k);
	zmc_text(cr, dm_palette_names[i], FONT_REGULAR, 14, 4, w + 4, 0);
}

/* the box, lit: the accent behind what it says */
static void accent_box(cairo_t *cr, double w, double h) {
	bool dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	zmc_accent(cr);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text(cr, dots ? dm_palette_names[app.palette] : ACCENTS[app.accent].name, FONT_REGULAR, 16, 42, 10, 0);
}

static void accent_board_open(void) {
	bool dots = zmc.style == ZMC_STYLE_DOTMATRIX;
	double gap = dots ? 10 : 9, cols = dots ? 3 : 4;
	double side = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols;
	struct zmc_board b = { .count = dots ? DM_PALETTES : N_ACCENTS, .cols = (int)cols,
		.x0 = MARGIN, .top = 46, .cell_w = side, .cell_h = dots ? side + 30 : side, .gap = gap,
		.draw_cell = dots ? palette_cell : accent_cell, .action = dots ? ACT_PALETTE : ACT_ACCENT,
		.label = dots ? "PALETTES" : "ACCENTS", .picker = true, .draw_box = accent_box,
		.box_x = MARGIN, .box_y = accent_box_y - zmc.scroll, .box_w = zmc.width - 2 * MARGIN, .box_h = 42,
		.closed = accent_closed };
	zmc_board_open(&b);
}

static double draw_theme(cairo_t *cr) {
	double y = zmc_header(cr, "theme");
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? "Palette" : "Accent colour", FONT_REGULAR, 13.5, MARGIN, y, 0);
	/* Windows Phone's list picker, collapsed: the box shows the choice and
	 * opens the full-screen picker (UIXMobile!ListPicker in full mode) */
	y += 20;
	accent_box_y = y;
	zmc_fg(cr);
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, MARGIN + 1, y + 1, zmc.width - 2 * MARGIN - 2, 40);
	cairo_stroke(cr);
	if (zmc.style == ZMC_STYLE_DOTMATRIX) dm_map_raw++;
	zmc_set_rgb(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? dm_palettes[app.palette][0] : ACCENTS[app.accent].color);
	cairo_rectangle(cr, MARGIN + 10, y + 10, 22, 22);
	cairo_fill(cr);
	if (zmc.style == ZMC_STYLE_DOTMATRIX) dm_map_raw--;
	zmc_fg(cr);
	zmc_text(cr, zmc.style == ZMC_STYLE_DOTMATRIX ? dm_palette_names[app.palette] : ACCENTS[app.accent].name, FONT_REGULAR, 16, MARGIN + 42, y + 10, 0);
	zmc_add_hit(0, y - 4, zmc.width, 50, ACT_ACCENT_OPEN, 0);
	y += 62;
	double gap = 8;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Start screen columns", FONT_REGULAR, 13.5, MARGIN, y, 0);
	y += 24;
	for (int c = 2; c <= 4; c++) {
		double btn_w = (zmc.width - 2 * MARGIN - 2 * gap) / 3.0;
		double bx = MARGIN + (c - 2) * (btn_w + gap);
		if (app.columns == c) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
			cairo_rectangle(cr, bx, y, btn_w, 36);
			cairo_fill(cr);
		} else {
			cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
			cairo_rectangle(cr, bx, y, btn_w, 36);
			cairo_fill(cr);
		}
		cairo_set_source_rgb(cr, 1, 1, 1);
		char label[16];
		snprintf(label, sizeof(label), "%d columns", c);
		zmc_text(cr, label, FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_COLUMNS, c);
	}
	y += 60;

	/* Metro's light or dark theme (the SDK's Z_THEME_DARK / Z_THEME_LIGHT):
	 * the background and the text swap, the accent stays. DotMatrix has its own
	 * palette and ignores this, so the row is shown only under Metro. */
	if (zmc.style != ZMC_STYLE_DOTMATRIX) {
		y = zmc_switch(cr, y, "Light mode", app.theme == ZMC_THEME_LIGHT, ACT_THEME);
		/* the blur behind the shell's bars and the apps' (zrn-frosted-diffusion); off saves the GPU work */
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "bars show what is under them, blurred", FONT_REGULAR, 13.5, MARGIN, y, 0);
		y += 22;
		y = zmc_switch(cr, y, "frosted diffusion", app.frost, ACT_FROST);
	}

	/* ztRetrofit's styles: the same shell, the same apps, another look */
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Shell style", FONT_REGULAR, 13.5, MARGIN, y, 0);
	y += 24;
	static const char *const styles[] = { "Metro", "Windows 10", "DotMatrix" };
	static const int style_of_button[] = { 0, 2, 1 };
	for (int b = 0; b < 3; b++) {
		int k = style_of_button[b];
		double btn_w = (zmc.width - 2 * MARGIN - 2 * gap) / 3.0;
		double bx = MARGIN + b * (btn_w + gap);
		if (app.style == k) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.18, 0.18, 0.18);
		}
		cairo_rectangle(cr, bx, y, btn_w, 36);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, styles[b], FONT_REGULAR, 13, bx + 10, y + 9, 0);
		zmc_add_hit(bx, y, btn_w, 36, ACT_STYLE, k);
	}
	/* DotMatrix never shares a screen: the whole session starts again */
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "DotMatrix restarts the shell and closes open apps", FONT_REGULAR, 12, MARGIN, y + 42, zmc.width - 2 * MARGIN);
	y += 20;
	if (app.style == 2) {
		/* how much of Start's photo shows through its tiles (0: solid) */
		y += 62;
		zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, 100 - app.tile_alpha, "Tile transparency", ACT_TILE_CLEAR);
		y += 4;
		/* Windows 10's choice: the picture full screen behind the tiles, or in them */
		y += 56;
		y = zmc_switch(cr, y, "Show the picture inside the tiles", app.pic_in_tiles, ACT_PIC_TILES) - 60;
	}
	return draw_wall_row(cr, y + 60);	/* under the style row (36 high, 24 below) */
}

/* The brightness as it is now, in percent (the shell or sensord may have
 * changed it); -1 when it cannot be told. The shell publishes its effective
 * brightness to $XDG_RUNTIME_DIR/ztmetro.brightness: on the S9 the panel sits
 * at a band level (20/40/70/100 %) with the rest done in software, so reading
 * /sys would make the slider snap to the band. The file is the real value;
 * /sys is only the fallback when the shell has not written it. */
static int brightness_now(void) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime) {
		char path[256], v[16] = "";
		snprintf(path, sizeof(path), "%s/ztmetro.brightness", runtime);
		read_sys_file(path, v, sizeof(v));
		if (v[0]) {
			int p = atoi(v);
			if (p > 0) return p;
		}
	}
	char a[16], b[16];
	read_sys_file(hw_file(hw_backlight(), "brightness"), a, sizeof(a));
	read_sys_file(hw_file(hw_backlight(), "max_brightness"), b, sizeof(b));
	int level = atoi(a), max = atoi(b);
	return a[0] && max > 0 ? (level * 100 + max / 2) / max : -1;
}

/* While the display page is open the slider follows the screen, except
 * under the finger. */
static void display_tick(void) {
	int now = brightness_now();
	if (zmc.page == PAGE_DISPLAY && !zmc.sliding && now > 0 && now != app.brightness) {
		app.brightness = now < 1 ? 1 : now;
		zmc_redraw();
	}
}

static double draw_display(cairo_t *cr) {
	auto_load();
	double y = zmc_header(cr, "display");

	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.brightness, "Screen brightness", ACT_BRIGHTNESS_STEP);
	y += 62;

	if (light_sensor) {
		zmc_fg(cr);
		zmc_text(cr, "Automatically adjust brightness", FONT_SEMILIGHT, 20, MARGIN, y, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, app.autobrightness ? "On" : "Off", FONT_REGULAR, 13, MARGIN, y + 26, 0);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 6, app.autobrightness);
		zmc_add_hit(0, y - 4, zmc.width, 50, ACT_AUTOBRIGHTNESS, 0);
		y += 66;

		zmc_fg(cr);
		zmc_text(cr, "OpenTone", FONT_SEMILIGHT, 20, MARGIN, y, 0);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, app.opentone ? "On" : "Off", FONT_REGULAR, 13, MARGIN, y + 26, 0);
		zmc_toggle(cr, zmc.width - MARGIN - 54, y + 6, app.opentone);
		zmc_add_hit(0, y - 4, zmc.width, 50, ACT_OPENTONE, 0);
		y += 66;
	}

	static const char *const timeouts[] = { "30 seconds", "1 minute", "3 minutes", "5 minutes", "Never" };
	y = picker(cr, y, "Screen times out after", timeouts, 5, app.timeout_idx, ACT_TIMEOUT_CYCLE);
	y = zmc_switch(cr, y, "Double tap to wake and sleep", app.double_tap, ACT_DOUBLE_TAP);
	y = zmc_switch(cr, y, "Glance screen", app.glance, ACT_GLANCE);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "The time and notifications, dim, while the screen is off. It uses some battery.",
		FONT_REGULAR, 13, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 12;
	if (app.glance) {
		y = zmc_switch(cr, y, "Turn it off at night", app.glance_night, ACT_GLANCE_NIGHT);
		if (app.glance_night) {
			y = picker(cr, y, "Off from", GLANCE_FROM_NAMES, N_GLANCE_HOURS, app.glance_from, ACT_GLANCE_FROM);
			y = picker(cr, y, "Back on at", GLANCE_TO_NAMES, N_GLANCE_HOURS, app.glance_to, ACT_GLANCE_TO);
		}
	}
	/* the shell sizes itself to the panel (360 points across); this is a step either side */
	static const char *const scales[] = { "Compact", "Standard", "Large" };
	y = picker(cr, y, "Display scaling", scales, 3, app.scale_idx, ACT_SCALE_CYCLE);
	static const char *const nav_sizes[] = { "Standard (48 pt)", "Compact (40 pt)", "Expanded (56 pt)" };
	y = picker(cr, y, "Navigation bar widget size", nav_sizes, 3, app.nav_size_idx, ACT_NAV_SIZE_CYCLE);

	return y + 20;
}

/* The network a held row's menu is for (-1: none), and the one the details
 * page shows. */
static int wifi_menu = -1;
static char wifi_net[64], wifi_net_info[400];
static bool wifi_net_auto = true;
static FILE *wifi_net_pipe;
static size_t wifi_net_len;

static int wifi_bars_of(int signal) {
	return signal >= 75 ? 4 : signal >= 55 ? 3 : signal >= 35 ? 2 : signal > 0 ? 1 : 0;
}

/* What a held network offers: by what is known of it. */
static int wifi_menu_items(const struct network *n, const char *items[3]) {
	int count = 0;
	items[count++] = n->in_use ? "disconnect" : "connect";
	if (n->known) {
		items[count++] = "details";
		items[count++] = "delete";
	}
	return count;
}

/* ---- Bluetooth (bluetoothctl; the controller is bluetooth/README.md's) ------ */

#define MAX_BT 24
struct bt_device {
	char mac[18], name[64], icon[32];
	bool paired, connected;
};
static struct {
	bool on, loading;
	struct bt_device dev[MAX_BT];
	int n;
	char status[120];
} bt;

/* "yes|no", then "@devices" and one "MAC|name|paired|connected|icon" each.
 * (From the start of the line: a device with both radios also has
 * "BREDR.Connected" and the like, and two answers would break its line.) */
#define BT_QUERY "p=$(bluetoothctl show 2>/dev/null | sed -n 's/.*Powered: //p'); echo \"${p:-no}\"; " \
	"echo @devices; bluetoothctl devices 2>/dev/null | while read -r _ mac name; do " \
	"i=$(bluetoothctl info \"$mac\" 2>/dev/null); " \
	"echo \"$mac|$name|$(echo \"$i\" | sed -n 's/^[[:space:]]*Paired: //p')|$(echo \"$i\" | sed -n 's/^[[:space:]]*Connected: //p')|" \
	"$(echo \"$i\" | sed -n 's/^[[:space:]]*Icon: //p')\"; done"
static FILE *bt_pipe;
static char bt_buf[8192];
static size_t bt_len;
/* What a tap asked for: it waits for the query under way (a search is cut
 * short for it), and the device it is about, until the answer is in. */
static char bt_next[700], bt_target[18];
static bool bt_acting;

static void bt_parse(char *text) {
	bool devices = false;
	bt.n = 0;
	for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
		if (strcmp(line, "@devices") == 0) {
			devices = true;
		} else if (!devices) {
			bt.on = strncmp(line, "yes", 3) == 0;
		} else if (bt.n < MAX_BT) {
			char *f[5] = { line, "", "", "", "" };
			for (int i = 1; i < 5; i++) {
				char *bar = strchr(f[i - 1], '|');
				if (!bar) break;
				*bar = 0;
				f[i] = bar + 1;
			}
			struct bt_device *d = &bt.dev[bt.n++];
			snprintf(d->mac, sizeof(d->mac), "%s", f[0]);
			snprintf(d->name, sizeof(d->name), "%s", f[1][0] ? f[1] : f[0]);
			d->paired = strncmp(f[2], "yes", 3) == 0;
			d->connected = strncmp(f[3], "yes", 3) == 0;
			snprintf(d->icon, sizeof(d->icon), "%s", f[4]);
		}
	}
	/* connected first, then paired, then the rest */
	for (int i = 1; i < bt.n; i++) {
		struct bt_device d = bt.dev[i];
		int rank = d.connected * 2 + d.paired, j = i;
		while (j > 0 && bt.dev[j - 1].connected * 2 + bt.dev[j - 1].paired < rank) {
			bt.dev[j] = bt.dev[j - 1];
			j--;
		}
		bt.dev[j] = d;
	}
}

static void bt_refresh(const char *first);

static void bt_ready(int fd, void *data) {
	ssize_t n = read(fd, bt_buf + bt_len, sizeof(bt_buf) - 1 - bt_len);
	if (n > 0) {
		bt_len += (size_t)n;
		if (bt_len < sizeof(bt_buf) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(bt_pipe);
	bt_pipe = NULL;
	bt_buf[bt_len] = 0;
	/* an answer from before a tap still waiting (bt_next): the switch
	 * keeps showing what the tap asked for */
	bool asked = bt.on;
	bt_parse(bt_buf);
	if (bt_next[0]) bt.on = asked;
	bt.loading = false;
	zmc_busy(false);
	if (bt_next[0]) {
		char next[sizeof(bt_next)];
		snprintf(next, sizeof(next), "%s", bt_next);
		bt_next[0] = 0;
		bt_acting = true;
		bt_refresh(next);
	} else if (bt_acting) {
		bt_acting = false;
		bt.status[0] = 0;
		for (int i = 0; bt_target[0] && i < bt.n; i++) {
			if (strcmp(bt.dev[i].mac, bt_target) == 0 && !bt.dev[i].connected) {
				snprintf(bt.status, sizeof(bt.status), "Couldn't connect to %.60s. Is it on and nearby?",
					bt.dev[i].name);
			}
		}
	}
	zmc_redraw();
}

/* Ask again, after running `first` (a shell command, or NULL). */
static void bt_refresh(const char *first) {
	if (bt_pipe) return;
	char command[2048];
	snprintf(command, sizeof(command), "%s%s" BT_QUERY, first ? first : "", first ? "; " : "");
	bt_pipe = popen(command, "r");
	if (!bt_pipe) return;
	bt_len = 0;
	bt.loading = true;
	zmc_watch_fd(fileno(bt_pipe), bt_ready, NULL);
	if (zmc.page == PAGE_BLUETOOTH) {
		zmc_busy(true);	/* (the hub's line fills in by itself) */
	}
}

/* What the user asked for; `target` is to be connected afterwards, or NULL. */
static void bt_act(const char *command, const char *target) {
	snprintf(bt_target, sizeof(bt_target), "%s", target ? target : "");
	if (bt_pipe) {
		snprintf(bt_next, sizeof(bt_next), "%s", command);
		if (system("pkill -f '^bluetoothctl --timeout [0-9]+ scan on' &") != 0) {
			/* (it ends by itself in some seconds) */
		}
		return;
	}
	bt_acting = true;
	bt_refresh(command);
}

/* A MAC address, as bluetoothctl prints it, is safe in a command: checked. */
static bool bt_mac_ok(const char *mac) {
	if (strlen(mac) != 17) return false;
	for (int i = 0; i < 17; i++) {
		if (i % 3 == 2 ? mac[i] != ':' : !isxdigit((unsigned char)mac[i])) return false;
	}
	return true;
}

static void bt_summary(char *out, size_t size) {
	if (!bt.on) {
		snprintf(out, size, "off");
		return;
	}
	for (int i = 0; i < bt.n; i++) {
		if (bt.dev[i].connected) {
			snprintf(out, size, "connected to %s", bt.dev[i].name);
			return;
		}
	}
	snprintf(out, size, "on");
}

/* The connected device's battery, as ztos-bt-state has it (-1: not said). */
static int bt_battery(void) {
	char path[256], line[64];
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof(path), "%s/ztos-bt", runtime ? runtime : "/tmp");
	FILE *f = fopen(path, "r");
	int battery = -1;
	while (f && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "battery=", 8) == 0 && line[8] >= '0' && line[8] <= '9') battery = atoi(line + 8);
	}
	if (f) fclose(f);
	return battery;
}

static int bt_menu = -1;	/* the device whose menu is open, or -1 */

/* As Windows Phone 8.1 has it: "Status" with its switch, the line that says
 * the phone can be found, then the devices in one flat list, the name large
 * and its state under it. The page looks for devices by itself while it is
 * open. Tap: pair, connect or disconnect; tap and hold: a menu. */
static double draw_bluetooth(cairo_t *cr) {
	double y = zmc_header(cr, "bluetooth");
	y = zmc_switch(cr, y, "Status", bt.on, ACT_BT_POWER);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	if (!bt.on) {
		return y;
	}
	y += zmc_text(cr, "Now discoverable as \"ztOS Bluetooth Device\". Your phone is searching for "
		"Bluetooth devices.", FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 18;
	if (bt.status[0]) {
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		y += zmc_text(cr, bt.status, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
	}
	int battery = bt_battery();
	double menu_at = -1;
	for (int i = 0; i < bt.n; i++) {
		struct bt_device *d = &bt.dev[i];
		zmc_fg(cr);
		zmc_text_line(cr, d->name, FONT_SEMILIGHT, 26, MARGIN, y, zmc.width - 2 * MARGIN);
		char line[64];
		if (d->connected && battery >= 0) {
			snprintf(line, sizeof(line), "Connected, battery %d%%", battery);
		} else {
			snprintf(line, sizeof(line), "%s", d->connected ? "Connected" : d->paired ? "Not connected" :
				"Tap to pair");
		}
		if (d->connected) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		}
		zmc_text(cr, line, FONT_REGULAR, 14, MARGIN, y + 34, 0);
		zmc_add_hit(0, y - 4, zmc.width, 64, ACT_BT_DEVICE, i);
		if (i == bt_menu) {
			menu_at = y + 60;
		}
		y += 70;
	}
	if (bt.n == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "No devices.", FONT_REGULAR,
			14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	}
	if (bt_menu >= 0 && bt_menu < bt.n && menu_at >= 0) {
		struct bt_device *d = &bt.dev[bt_menu];
		const char *items[2] = { d->connected ? "disconnect" : d->paired ? "connect" : "pair", "delete" };
		zmc_menu(cr, menu_at, items, d->paired ? 2 : 1, ACT_BT_MENU, ACT_BT_MENU_CLOSE);
	}
	return y + 20;
}

/* Whether Bluetooth is on, as ztos-bt-state wrote it (every 2 s). */
static bool bt_file_on(void) {
	char path[160], line[64] = "";
	const char *run = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof(path), "%s/ztos-bt", run ? run : "/tmp");
	zmc_read_file(path, line, sizeof(line));	/* first line: on=0|1 */
	return strcmp(line, "on=1") == 0;
}

/* While the page is open, every 2 s: Bluetooth switched elsewhere (the
 * shade, Devices) shows here within seconds, on or off. Every 16 s it looks
 * again in full, with 8 s of searching while it is on. */
static int bt_ticks;

static void bt_tick(void) {
	if (zmc.page != PAGE_BLUETOOTH || bt_menu >= 0) {
		return;
	}
	if (++bt_ticks % 8 == 0) {
		bt_refresh(bt.on ? "bluetoothctl --timeout 8 scan on >/dev/null 2>&1" : NULL);
	} else if (!bt_pipe && !bt_acting && !bt_next[0] && bt_file_on() != bt.on) {
		bt_refresh(NULL);
	}
}

static double draw_wifi(cairo_t *cr) {
	double y = zmc_header(cr, "Wi-Fi");
	y = zmc_switch(cr, y, "Wi-Fi networking", app.wifi_on, ACT_WIFI_RADIO);
	y = zmc_switch(cr, y, "Suspend Wi-Fi on sleep", app.wifi_suspend, ACT_WIFI_SUSPEND);

	if (app.wifi_status[0]) {
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		y += zmc_text(cr, app.wifi_status, FONT_REGULAR, 13.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 10;
	}
	if (!app.wifi_on) {
		return y;
	}
	if (app.wifi_loading && app.n_networks == 0) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "looking for networks…", FONT_REGULAR, 13.5, MARGIN, y, 0);
		return y + 40;
	}

	double menu_at = -1;
	for (int i = 0; i < app.n_networks; i++) {
		struct network *n = &app.networks[i];
		char detail[96];
		snprintf(detail, sizeof(detail), "%s", n->in_use ? "connected" :
			n->known ? (n->secured ? "saved, secured" : "saved, open") :
			n->secured ? "secured" : "open");
		/* the fan, as many of its arcs lit as the signal has */
		if (n->in_use) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			zmc_fg(cr);
		}
		zmc_wifi_glyph(cr, MARGIN - 2, y + 8, 30, wifi_bars_of(n->signal));
		zmc_text_line(cr, n->ssid, FONT_SEMILIGHT, 22, MARGIN + 42, y, zmc.width - MARGIN - 42 - 12);
		if (n->in_use) {
			zmc_set_rgb(cr, ACCENTS[app.accent].color);
		} else {
			cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		}
		zmc_text(cr, detail, FONT_REGULAR, 12.5, MARGIN + 42, y + 29, 0);
		if (n->secured) {
			/* a small padlock at the fan's foot */
			cairo_set_source_rgb(cr, 0.75, 0.75, 0.75);
			cairo_rectangle(cr, MARGIN + 19, y + 30, 9, 7);
			cairo_fill(cr);
			cairo_set_line_width(cr, 1.5);
			cairo_arc(cr, MARGIN + 23.5, y + 30, 3, M_PI, 2 * M_PI);
			cairo_stroke(cr);
		}
		zmc_add_hit(0, y - 4, zmc.width, 56, ACT_WIFI_CONNECT, i);
		if (i == wifi_menu) {
			menu_at = y + 52;
		}
		y += 60;
	}

	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, "search again", FONT_SEMILIGHT, 19, MARGIN, y + 8, 0);
	zmc_add_hit(0, y, zmc.width, 46, ACT_WIFI_RESCAN, 0);
	y += 72;

	if (wifi_menu >= 0 && wifi_menu < app.n_networks && menu_at >= 0) {
		const char *items[3];
		int count = wifi_menu_items(&app.networks[wifi_menu], items);
		zmc_menu(cr, menu_at, items, count, ACT_WIFI_MENU, ACT_WIFI_MENU_CLOSE);
	}
	return y;
}

/* One network: what the phone knows of it. */
static double draw_wifi_net(cairo_t *cr) {
	double y = zmc_header(cr, "network");
	const struct network *n = NULL;
	for (int i = 0; i < app.n_networks; i++) {
		if (strcmp(app.networks[i].ssid, wifi_net) == 0) n = &app.networks[i];
	}
	zmc_fg(cr);
	if (n) {
		zmc_wifi_glyph(cr, MARGIN - 2, y + 2, 34, wifi_bars_of(n->signal));
	}
	y += zmc_text(cr, wifi_net, FONT_SEMILIGHT, 26, MARGIN + (n ? 46 : 0), y, zmc.width - 2 * MARGIN - 46) + 22;
	char value[64];
	y = zmc_field(cr, y, "Status", !n ? "not in range" : n->in_use ? "Connected" : "Not connected");
	if (n) {
		snprintf(value, sizeof(value), "%d %%", n->signal);
		y = zmc_field(cr, y, "Signal", value);
		y = zmc_field(cr, y, "Security", n->security);
	}
	if (wifi_net_info[0]) {
		/* "IP address|x", one to a line, as the question below returns them */
		char copy[400], *save = NULL;
		snprintf(copy, sizeof(copy), "%s", wifi_net_info);
		for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
			char *bar = strchr(line, '|');
			if (bar && bar[1]) {
				*bar = 0;
				y = zmc_field(cr, y, line, bar + 1);
			}
		}
	}
	y = zmc_switch(cr, y + 6, "Connect automatically", wifi_net_auto, ACT_WIFI_AUTO);
	if (n && n->in_use) {
		y = zmc_entry(cr, y, "disconnect", "", ACT_WIFI_DISCONNECT, 0);
	} else if (n) {
		y = zmc_entry(cr, y, "connect", "", ACT_WIFI_CONNECT, (int)(n - app.networks));
	}
	y = zmc_entry(cr, y, "delete", "", ACT_WIFI_FORGET, 0);
	return y + 20;
}

/* A network met for the first time: its password. */
static double draw_wifi_join(cairo_t *cr) {
	double y = zmc_header(cr, "sign in");
	char shown[80];
	zmc_fg(cr);
	y += zmc_text(cr, wifi_join_ssid, FONT_SEMILIGHT, 24, MARGIN, y, zmc.width - 2 * MARGIN) + 14;
	if (wifi_show_password) {
		snprintf(shown, sizeof(shown), "%s", wifi_password);
	} else {
		size_t n = strlen(wifi_password);
		shown[0] = 0;
		for (size_t i = 0; i < n && i < 25; i++) strcat(shown, "\u2022");
	}
	y = zmc_textbox(cr, y, "Password", shown, wifi_typing, ACT_WIFI_PASSWORD, 0);
	y = zmc_switch(cr, y, "Show password", wifi_show_password, ACT_WIFI_SHOW);
	bool enough = strlen(wifi_password) >= 8;
	y = zmc_entry(cr, y, "done", enough ? "connect to this network" : "at least 8 characters",
		enough ? ACT_WIFI_JOIN : ACT_NONE, 0);
	return y + 20;
}

static void apn_load(void) {
	char line[200];
	FILE *f = fopen(APN_FILE, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		*eq = 0;
		char *key = trim(line), *val = trim(eq + 1);
		if (!strcmp(key, "apn")) snprintf(apn_field[0], sizeof(apn_field[0]), "%s", val);
		else if (!strcmp(key, "user")) snprintf(apn_field[1], sizeof(apn_field[1]), "%s", val);
		else if (!strcmp(key, "password")) snprintf(apn_field[2], sizeof(apn_field[2]), "%s", val);
		else if (!strcmp(key, "auth")) apn_auth = !strcmp(val, "pap") ? 1 : !strcmp(val, "chap") ? 2 : 0;
	}
	if (f) fclose(f);
}

/* ztoscorenetworkingd reads the file when it next connects, and is told to do that now. */
static void apn_save(void) {
	static const char *const auths[] = { "none", "pap", "chap" };
	FILE *f = fopen(APN_FILE, "w");
	if (!f) {
		snprintf(apn_note, sizeof(apn_note), "could not be saved (%s)", strerror(errno));
		return;
	}
	fprintf(f, "# the mobile data access point (Settings > cellular + SIM)\napn = %s\nuser = %s\n"
		"password = %s\nauth = %s\n", apn_field[0], apn_field[1], apn_field[2], auths[apn_auth]);
	fclose(f);
	pipe_tell("/run/ztoscorenetworking.ctl", "apn\n");
	pipe_tell("/run/zrn-modem.ctl", "apn\n");
	snprintf(apn_note, sizeof(apn_note), "saved; reconnecting with it");
}

static double draw_mobile(cairo_t *cr) {
	cell_load();
	double y = zmc_header(cr, "cellular + SIM");
	char value[128];
	if (!cell.known) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, "The modem's daemon (ztoscorenetworkingd) is not running.", FONT_REGULAR, 13.5, MARGIN, y,
			zmc.width - 2 * MARGIN) + 20;
		return y;
	}
	y = zmc_switch(cr, y, "Data connection", app.mobile_data, ACT_MOBILE_DATA);
	snprintf(value, sizeof(value), "%s", !app.mobile_data ? "Off" : cell.data ? "Connected" :
		"Connecting, or no connection yet");
	y = zmc_field(cr, y, "Mobile data", value);

	snprintf(value, sizeof(value), "%s%s%s", strcmp(cell.sim, "ready") ? "No SIM" :
		cell.operator[0] ? cell.operator : "No service", cell.tech[0] ? ", " : "", cell.tech);
	y = zmc_field(cr, y, "Network", value);
	y = zmc_field(cr, y, "Registration", !strcmp(cell.registered, "home") ? "Registered, home network" :
		!strcmp(cell.registered, "roaming") ? "Registered, roaming" :
		!strcmp(cell.registered, "searching") ? "Searching" :
		!strcmp(cell.registered, "denied") ? "Refused by the network" : "Not registered");

	snprintf(value, sizeof(value), "%s%s", apn_field[0], apn_field[1][0] ? ", with a user name" : "");
	y = zmc_entry(cr, y, "access point", value, ACT_OPEN_PAGE, PAGE_APN);
	return y + 20;
}

/* The access point mobile data connects through: its name, and a user name
 * and password where the network wants them. */
static double draw_apn(cairo_t *cr) {
	static const char *const captions[] = { "APN", "User name", "Password" };
	static const char *const auths[] = { "None", "PAP", "CHAP" };
	double y = zmc_header(cr, "access point");
	for (int i = 0; i < 3; i++) {
		y = zmc_textbox(cr, y, captions[i], apn_field[i], apn_focus == i, ACT_APN_FIELD, i);
	}
	y = picker(cr, y, "Authentication", auths, 3, apn_auth, ACT_APN_AUTH);
	y = zmc_entry(cr, y, "save", apn_note[0] ? apn_note : "write it and connect again", ACT_APN_SAVE, 0);
	return y + 20;
}

/* A key of the keyboard, for the box that has it. */
static void wifi_join(void);
static void wifi_net_set(const char *ssid);

/* Date and region jobs run off the drawing thread. */
static const char *const DATE_REGIONS[] = { "United States", "United Kingdom",
    "Sri Lanka (Sinhala)", "Sri Lanka (Tamil)", "India (English)", "Germany",
    "France", "Japan", "Australia", "China", "International" };
static const char *const DATE_LOCALES[] = { "en_US.UTF-8", "en_GB.UTF-8",
    "si_LK.UTF-8", "ta_LK.UTF-8", "en_IN.UTF-8", "de_DE.UTF-8",
    "fr_FR.UTF-8", "ja_JP.UTF-8", "en_AU.UTF-8", "zh_CN.UTF-8", "C.UTF-8" };
/* the display language: LANG, for the programs that are translated */
static const char *const LANG_NAMES[] = { "English (United States)", "English (United Kingdom)",
    "සිංහල", "தமிழ்", "English (India)", "Deutsch", "Français", "日本語", "English (Australia)", "中文",
    "English (plain)" };
static int date_lang = 0;
static char date_fields[4][256]; /* date, time, IANA zone, NTP servers */
static bool date_synced;
static char date_region[96] = "C.UTF-8", date_note[384];
static int date_focus = -1, date_selected = 10;
static bool date_auto = true;
static bool tz_auto = true;	/* the zone found when Wi-Fi or mobile data connects (ztos-auto-timezone) */
static FILE *date_pipe;
static char date_result[4096];
static size_t date_result_len;

/* The time zone as two lists, its part of the world and then its city, from
 * the zones installed under /usr/share/zoneinfo (UTC on its own). */
static const char *const TZ_AREAS[] = { "Africa", "North America", "South America", "Antarctica", "Arctic",
	"Asia", "Atlantic", "Australia", "Europe", "Indian", "Pacific", "UTC" };
/* the folder each is in: North and South America share America/, told apart
 * by the zone's country in zone.tab */
static const char *const TZ_DIRS[] = { "Africa", "America", "America", "Antarctica", "Arctic",
	"Asia", "Atlantic", "Australia", "Europe", "Indian", "Pacific", "" };
#define TZ_SOUTH_AMERICA "AR BO BR CL CO EC FK GF GY PE PY SR UY VE"

#define N_TZ_AREAS ((int)(sizeof(TZ_AREAS) / sizeof(TZ_AREAS[0])))
#define TZ_MAX_CITIES 200
static int tz_area = -1, tz_city = -1, tz_n;
static char tz_raw[TZ_MAX_CITIES][64];	/* "Argentina/Buenos_Aires" */
static char tz_shown[TZ_MAX_CITIES][64];	/* "Argentina/Buenos Aires" */
static const char *tz_names[TZ_MAX_CITIES];
static int tz_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void tz_scan(const char *dir, const char *prefix) {
	DIR *d = opendir(dir);
	struct dirent *e;
	while (d && (e = readdir(d)) && tz_n < TZ_MAX_CITIES) {
		if (e->d_name[0] == '.') continue;
		char path[512], name[64];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		if (snprintf(name, sizeof(name), "%s%s", prefix, e->d_name) >= (int)sizeof(name)) continue;
		struct stat st;
		if (stat(path, &st) != 0) continue;
		if (S_ISDIR(st.st_mode)) {
			if (!prefix[0]) {	/* one level down: America/Argentina/... */
				char sub[80];
				snprintf(sub, sizeof(sub), "%s/", name);
				tz_scan(path, sub);
			}
			continue;
		}
		char magic[4];
		FILE *f = fopen(path, "rb");
		bool zone = f && fread(magic, 1, 4, f) == 4 && !memcmp(magic, "TZif", 4);
		if (f) fclose(f);
		if (zone) snprintf(tz_raw[tz_n++], sizeof(tz_raw[0]), "%s", name);
	}
	if (d) closedir(d);
}

/* the cities of TZ_AREAS[area], sorted, and which of them `zone` is: from
 * zone.tab (each country's zones, without the old duplicate names), else
 * every zone file in the folder */
static void tz_load(int area, const char *zone) {
	tz_area = area;
	tz_n = 0;
	tz_city = -1;
	if (area < 0 || area >= N_TZ_AREAS || !TZ_DIRS[area][0]) return;
	const char *dir = TZ_DIRS[area];
	size_t dl = strlen(dir);
	bool split = !strcmp(dir, "America"), south = !strcmp(TZ_AREAS[area], "South America");
	FILE *f = fopen("/usr/share/zoneinfo/zone.tab", "r");
	char line[512];
	while (f && fgets(line, sizeof(line), f) && tz_n < TZ_MAX_CITIES) {
		if (line[0] == '#') continue;
		char cc[8], coords[32], name[128];
		if (sscanf(line, "%7s %31s %127s", cc, coords, name) != 3) continue;
		if (strncmp(name, dir, dl) || name[dl] != '/') continue;
		if (split && (strstr(TZ_SOUTH_AMERICA, cc) != NULL) != south) continue;
		snprintf(tz_raw[tz_n++], sizeof(tz_raw[0]), "%s", name + dl + 1);
	}
	if (f) fclose(f);
	if (!tz_n && !split) {
		char path[128];
		snprintf(path, sizeof(path), "/usr/share/zoneinfo/%s", dir);
		tz_scan(path, "");
	}
	qsort(tz_raw, (size_t)tz_n, sizeof(tz_raw[0]), tz_cmp);
	int kept = 0;	/* (a zone two countries share is listed once) */
	for (int i = 0; i < tz_n; i++) {
		if (kept && !strcmp(tz_raw[kept - 1], tz_raw[i])) continue;
		if (kept != i) memmove(tz_raw[kept], tz_raw[i], sizeof(tz_raw[0]));
		kept++;
	}
	tz_n = kept;
	for (int i = 0; i < tz_n; i++) {
		snprintf(tz_shown[i], sizeof(tz_shown[0]), "%s", tz_raw[i]);
		for (char *c = tz_shown[i]; *c; c++) if (*c == '_') *c = ' ';
		tz_names[i] = tz_shown[i];
		if (zone && !strncmp(zone, dir, dl) && zone[dl] == '/' && !strcmp(zone + dl + 1, tz_raw[i])) tz_city = i;
	}
}

/* the lists set to the zone the phone has */
static void tz_from_zone(const char *zone) {
	if (tz_area >= 0 && tz_city >= 0) {
		char now[160];
		snprintf(now, sizeof(now), "%s/%s", TZ_DIRS[tz_area], tz_raw[tz_city]);
		if (!strcmp(now, zone)) return;	/* (already there) */
	}
	if (!zone[0] || !strcmp(zone, "UTC") || !strcmp(zone, "Etc/UTC")) {
		tz_load(N_TZ_AREAS - 1, zone);
		return;
	}
	int first = -1;
	for (int i = 0; i < N_TZ_AREAS; i++) {
		size_t dl = strlen(TZ_DIRS[i]);
		if (!dl || strncmp(zone, TZ_DIRS[i], dl) || zone[dl] != '/') continue;
		if (first < 0) first = i;
		tz_load(i, zone);
		if (tz_city >= 0) return;	/* (North or South: the one that lists it) */
	}
	tz_load(first, zone);	/* an old name, in neither list: the region at least */
}

/* Weather's degrees: ~/.config/ztmetro/weather "unit = f|c" (none: by the time
 * zone, Fahrenheit in the United States); ztweatherd reads it at each fetch. */
static const char *const TEMP_UNITS[] = { "Automatic (by time zone)", "Fahrenheit (\u00b0F)", "Celsius (\u00b0C)" };
static int temp_unit = -1;

static void temp_path(char *out, size_t size) {
	const char *home = getenv("HOME");
	snprintf(out, size, "%s/.config/ztmetro/weather", home ? home : "/tmp");
}

static void temp_load(void) {
	char path[512], line[256];
	temp_path(path, sizeof(path));
	temp_unit = 0;
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		if (strcmp(trim(line), "unit")) continue;
		char *v = trim(eq + 1);
		temp_unit = (v[0] == 'f' || v[0] == 'F') ? 1 : (v[0] == 'c' || v[0] == 'C') ? 2 : 0;
	}
	if (f) fclose(f);
}

static void temp_save(int unit) {
	char path[512], tmp[520], line[256];
	temp_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
	if (!out) { if (in) fclose(in); return; }
	while (in && fgets(line, sizeof(line), in)) {
		char key[256];
		snprintf(key, sizeof(key), "%s", line);
		char *eq = strchr(key, '=');
		if (eq) { *eq = 0; if (!strcmp(trim(key), "unit")) continue; }	/* (the other lines kept) */
		fputs(line, out);
	}
	if (in) fclose(in);
	if (unit == 1) fputs("unit = f\n", out);
	else if (unit == 2) fputs("unit = c\n", out);
	fclose(out);
	rename(tmp, path);
	temp_unit = unit;
	/* the weather fetched again in these degrees (its refresh signal) */
	if (system("pkill -USR1 -x ztweatherd 2>/dev/null") != 0) {}
}

static void date_ready(int fd, void *data) {
    ssize_t n = read(fd, date_result + date_result_len, sizeof(date_result)-1-date_result_len);
    if (n > 0) {
        date_result_len += n;
        if (date_result_len < sizeof(date_result)-1) return;
    } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    zmc_watch_fd(fd, NULL, NULL);
    int result = pclose(date_pipe); date_pipe = NULL;
    date_result[date_result_len] = 0;
    char *save;
    for (char *line = strtok_r(date_result, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(line, "Timezone")) {
            snprintf(date_fields[2], sizeof(date_fields[2]), "%s", eq);
            tz_from_zone(eq);
        }
        else if (!strcmp(line, "Date")) snprintf(date_fields[0], sizeof(date_fields[0]), "%s", eq);
        else if (!strcmp(line, "Time")) snprintf(date_fields[1], sizeof(date_fields[1]), "%s", eq);
        else if (!strcmp(line, "ZoneAuto")) tz_auto = !strcmp(eq, "yes");
        else if (!strcmp(line, "NTP")) date_auto = !strcmp(eq, "yes");
        else if (!strcmp(line, "NTPSynchronized")) date_synced = !strcmp(eq, "yes");
        else if (!strcmp(line, "Servers")) snprintf(date_fields[3], sizeof(date_fields[3]), "%s", eq);
        else if (!strcmp(line, "Region")) {
            snprintf(date_region, sizeof(date_region), "%s", eq);
            date_selected = -1;
            for (int i=0; i<11; i++) if (!strcmp(eq, DATE_LOCALES[i])) date_selected = i;
        } else if (!strcmp(line, "Language")) {
            for (int i=0; i<11; i++) if (!strcmp(eq, DATE_LOCALES[i])) date_lang = i;
        } else if (!strcmp(line, "Note")) snprintf(date_note, sizeof(date_note), "%s", eq);
    }
    if (result && !date_note[0]) snprintf(date_note, sizeof(date_note), "Could not update date and region. Try again.");
    if (!result) {
        const char *runtime = getenv("XDG_RUNTIME_DIR");
        char path[300];
        if (runtime) {
            snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime);
            pipe_tell(path, "clock\n");
        }
    }
    zmc_redraw();
}

static void date_job(int operation) {
    if (date_pipe) return;
    char command[8192];
    if (operation) {
        char zone[1600], region[600], date[1600], clock[1600], servers[1600];
        shell_quote(zone, sizeof(zone), date_fields[2]);
        shell_quote(region, sizeof(region), date_region);
        shell_quote(date, sizeof(date), date_fields[0]);
        shell_quote(clock, sizeof(clock), date_fields[1]);
        shell_quote(servers, sizeof(servers), date_fields[3]);
        if (operation == 3)
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region language %s 2>&1",
                DATE_LOCALES[date_lang]);
        else if (operation == 2)
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region sync %s 2>&1", servers);
        else
            snprintf(command, sizeof(command), "ztos-auth /usr/local/libexec/ztos-date-region apply %s %s %s %s %s %s %s 2>&1",
                zone, region, date_auto ? "yes" : "no", date, clock, servers, tz_auto ? "yes" : "no");
        snprintf(date_note, sizeof(date_note), "Saving...");
    } else {
        snprintf(command, sizeof(command), "/usr/local/libexec/ztos-date-region status 2>&1");
        date_note[0] = 0;
    }
    date_result_len = 0;
    date_pipe = popen(command, "r");
    if (!date_pipe) { snprintf(date_note, sizeof(date_note), "Unable to open date settings."); return; }
    int fd = fileno(date_pipe);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    zmc_watch_fd(fd, date_ready, NULL);
}

static double draw_date(cairo_t *cr) {
    double y = zmc_header(cr, "date + region");
    y = zmc_switch(cr, y, "Set time automatically", date_auto, ACT_DATE_AUTO);
    if (!date_auto) {
        y = zmc_textbox(cr, y, "Date (YYYY-MM-DD)", date_fields[0], date_focus == 0, ACT_DATE_FIELD, 0);
        y = zmc_textbox(cr, y, "Time (HH:MM)", date_fields[1], date_focus == 1, ACT_DATE_FIELD, 1);
    }
    y = zmc_switch(cr, y, "Set time zone automatically", tz_auto, ACT_TZ_AUTO);
    if (tz_auto) {
        char now[256];
        snprintf(now, sizeof(now), "%s", date_fields[2][0] ? date_fields[2] : "Not known yet");
        for (char *c = now; *c; c++) if (*c == '_') *c = ' ';
        y = zmc_entry(cr, y, "time zone", now, ACT_NONE, 0);
    } else {
        if (tz_area < 0 && date_fields[2][0]) tz_from_zone(date_fields[2]);
        y = picker(cr, y, "Time zone: region", TZ_AREAS, N_TZ_AREAS, tz_area, ACT_TZ_AREA);
        if (tz_area >= 0 && tz_n > 0) {
            y = picker(cr, y, "Time zone: city", tz_names, tz_n, tz_city, ACT_TZ_CITY);
        }
    }
    y = picker(cr, y, "Display language", LANG_NAMES, 11, date_lang, ACT_DATE_LANG);
    y = picker(cr, y, "Regional formats", DATE_REGIONS, 11, date_selected, ACT_DATE_REGION);
    if (temp_unit < 0) temp_load();
    y = picker(cr, y, "Weather temperature", TEMP_UNITS, 3, temp_unit, ACT_TEMP_UNIT);
    y = zmc_textbox(cr, y, "NTP servers", date_fields[3], date_focus == 3, ACT_DATE_FIELD, 3);
    y = zmc_entry(cr, y, "sync now", date_synced ? "Time synchronized" : "Request time from your NTP server",
        ACT_DATE_SYNC, 0);
    y = zmc_entry(cr, y, date_pipe ? "please wait" : "save",
        date_note[0] ? date_note : "Apply date, time zone and regional formats", ACT_DATE_SAVE, 0);
    return y+20;
}

static void activate(int action, int arg);
static void typed(const char *text) {
	if (zmc.page == PAGE_PASSCODE_ENTRY && pc.typing) { pc_type(text); return; }
    if (zmc.page == PAGE_DATE && date_focus >= 0 && !date_pipe) {
        char *field = date_fields[date_focus]; size_t len = strlen(field);
        if (text[0] == '\b') { if (len) field[len-1] = 0; }
        else if (text[0] == '\n') { date_focus = -1; zmc_keyboard(false); }
        else if (text[0] >= ' ' && text[0] < 127 && len+1 < sizeof(date_fields[0])) {
            field[len] = text[0]; field[len+1] = 0;
        }
        date_note[0] = 0;
        return;
    }
	if (zmc.page == PAGE_WIFI_JOIN && wifi_typing) {
		size_t len = strlen(wifi_password);
		if (text[0] == '\b') {
			if (len) wifi_password[len - 1] = 0;
		} else if (text[0] == '\n') {
			if (len >= 8) wifi_join();
		} else if (len < 63 && text[0] >= ' ') {
			wifi_password[len] = text[0];
			wifi_password[len + 1] = 0;
		}
		return;
	}
	if (zmc.page == PAGE_FIND && find_focus == 0) {
		size_t len = strlen(find_edit);
		if (text[0] == '\b') {
			if (len) find_edit[len - 1] = 0;
		} else if (text[0] == '\n') {
			activate(ACT_FIND_SAVE, 0);
		} else if (len + 1 < sizeof(find_edit) && text[0] > ' ' && text[0] < 127) {
			find_edit[len] = text[0];
			find_edit[len + 1] = 0;
		}
		return;
	}
	if (zmc.page != PAGE_APN || apn_focus < 0) return;
	char *field = apn_field[apn_focus];
	size_t len = strlen(field), max = apn_focus == 0 ? 100 : 32;
	apn_note[0] = 0;
	if (text[0] == '\b') {
		if (len) field[len - 1] = 0;
	} else if (text[0] == '\n') {
		apn_focus = apn_focus < 2 ? apn_focus + 1 : -1;	/* on to the next box */
		if (apn_focus < 0) zmc_keyboard(false);
	} else if (len < max && text[0] > ' ') {
		field[len] = text[0];
		field[len + 1] = 0;
	}
}

/* Ringtones are local sound-pack assets, outside the public repository. */
static char ringtone_files[64][80];
static int n_ringtones;
static pid_t ringtone_preview;

static void ringtone_path(char *out, size_t size) {
	snprintf(out, size, "%s/.config/ztmetro/ringtone", getenv("HOME") ?: "");
}

static pid_t vibe_preview;
static void ringtone_stop(void) {
	vibe_stop(&vibe_preview);
	if (ringtone_preview > 0) {
		if (waitpid(ringtone_preview, NULL, WNOHANG) == 0) {
			kill(ringtone_preview, SIGTERM);
			waitpid(ringtone_preview, NULL, 0);
		}
		ringtone_preview = 0;
	}
}

/* The ring vibration is read by ztphone as it is saved, from the same file */
static char vibe_pattern[40] = VIBE_DEFAULT;

static void ring_preferences(bool save) {
	int ring = app.vibrate_ring, silent = app.vibrate_silent;
	if (save) {
		vibe_config_save(ring, silent, vibe_pattern);
	} else {
		vibe_config_load(&ring, &silent, vibe_pattern, sizeof(vibe_pattern));
		app.vibrate_ring = ring != 0;
		app.vibrate_silent = silent != 0;
	}
}

static const char *ringtone_selected(char *out, size_t size) {
	char path[512];
	snprintf(out, size, "Nokia-Tune.wav");
	ringtone_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (f) {
		if (fgets(out, (int)size, f)) out[strcspn(out, "\r\n")] = 0;
		fclose(f);
	}
	return out;
}

/* the vibration alone, once through (the notes of a ringtone are felt with it) */
static void vibe_preview_play(bool with_sound) {
	char file[80];
	vibe_stop(&vibe_preview);
	ringtone_selected(file, sizeof(file));
	bool match = !strcmp(vibe_pattern, "match");
	if (with_sound && match) ringtone_stop();
	vibe_preview = vibe_start(vibe_pattern, file, true);
	if (with_sound && match) {
		ringtone_preview = fork();
		if (ringtone_preview == 0) {
			char volume[24], path[512];
			snprintf(volume, sizeof(volume), "%.2f", app.ring_vol / 100.0);
			snprintf(path, sizeof(path), "/usr/local/share/sounds/ztos/phone/%s", file);
			execlp("pw-play", "pw-play", "--volume", volume, path, (char *)NULL);
			_exit(127);
		}
	}
}

static void ringtone_choose(int index) {
	if (index < 0 || index >= n_ringtones) return;
	char path[512], tmp[520];
	ringtone_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (f) {
		fprintf(f, "%s\n", ringtone_files[index]);
		fclose(f);
		rename(tmp, path);
	}
	ringtone_stop();
	vibe_stop(&vibe_preview);
	ringtone_preview = fork();
	if (ringtone_preview == 0) {
		char volume[24];
		snprintf(volume, sizeof(volume), "%.2f", app.ring_vol / 100.0);
		snprintf(path, sizeof(path), "/usr/local/share/sounds/ztos/phone/%s", ringtone_files[index]);
		execlp("pw-play", "pw-play", "--volume", volume, path, (char *)NULL);
		_exit(127);
	}
	/* a pattern that follows the tune is made from the tune just chosen */
	if (!strcmp(vibe_pattern, "match")) vibe_preview = vibe_start("match", ringtone_files[index], true);
}

static void ringtones_scan(void) {
	n_ringtones = 0;
	struct dirent **files = NULL;
	int count = scandir("/usr/local/share/sounds/ztos/phone", &files, NULL, alphasort);
	for (int i = 0; i < count; i++) {
		const char *name = files[i]->d_name;
		if (n_ringtones < 64 && (!strncmp(name, "Ring", 4) || !strcmp(name, "Nokia-Tune.wav")) &&
			strlen(name) < 80 && strstr(name, ".wav"))
			snprintf(ringtone_files[n_ringtones++], 80, "%s", name);
		free(files[i]);
	}
	free(files);
}

/* a section of the page: its name in the accent colour, small, above its rows */
static double audio_section(cairo_t *cr, double y, const char *title) {
	zmc_accent(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 19, MARGIN, y, 0);
	return y + 34;
}

static double draw_audio(cairo_t *cr) {
	double y = zmc_header(cr, "ringtones + sounds");

	y = audio_section(cr, y, "volume");
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.media_vol, "Media + Apps", ACT_MEDIA_VOL_STEP);
	y += 62;
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.ring_vol, "Ringer + Notifications", ACT_RING_VOL_STEP);
	y += 74;

	/* the equalizer and effects live in their own app */
	y = zmc_entry(cr, y, "equalizer + effects", "presets, surround, crossfade: the Sound app", ACT_OPEN_SOUND, 0);
	y += 10;

	/* the ringtone: one box that opens into the list, not the list itself */
	y = audio_section(cr, y, "ringtone");
	ringtones_scan();
	static char label[64][80];
	const char *names[64];
	char selected[80];
	ringtone_selected(selected, sizeof(selected));
	int current = 0;
	for (int i = 0; i < n_ringtones; i++) {
		snprintf(label[i], 80, "%s", ringtone_files[i]);
		char *dot = strrchr(label[i], '.');
		if (dot) *dot = 0;
		names[i] = label[i];
		if (!strcmp(selected, ringtone_files[i])) current = i;
	}
	if (n_ringtones > 0) {
		y = picker(cr, y, "Ringtone", names, n_ringtones, current, ACT_RINGTONE);
	} else {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "no ringtones installed", FONT_REGULAR, 14, MARGIN, y, 0);
		y += 40;
	}
	y += 14;

	/* the vibration: when, which pattern, and a way to feel it */
	y = audio_section(cr, y, "vibration");
	y = zmc_switch(cr, y, "Vibrate when ringing", app.vibrate_ring, ACT_VIBRATE_RING);
	y = zmc_switch(cr, y, "Vibrate when silent", app.vibrate_silent, ACT_VIBRATE_SILENT);
	const char *kinds[VIBE_N_KINDS];
	char kind_label[VIBE_N_KINDS][64];
	int kind = vibe_kind_index(vibe_pattern);
	if (kind < 0) kind = vibe_kind_index(VIBE_DEFAULT);
	for (int i = 0; i < VIBE_N_KINDS; i++) {
		snprintf(kind_label[i], 64, "%s", VIBE_KINDS[i].title);
		kinds[i] = kind_label[i];
	}
	y = picker(cr, y, "Pattern", kinds, VIBE_N_KINDS, kind, ACT_VIBE_PATTERN);
	if (strcmp(vibe_pattern, "off")) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, VIBE_KINDS[kind].detail, FONT_REGULAR, 13, MARGIN, y - 6, zmc.width - 2 * MARGIN);
		zmc_accent(cr);
		zmc_text(cr, "feel it", FONT_SEMILIGHT, 21, MARGIN, y + 22, 0);
		zmc_add_hit(0, y + 16, zmc.width, 44, ACT_VIBE_PREVIEW, 0);
		y += 58;
	}
	y += 26;

	y = audio_section(cr, y, "system");
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Sound engine", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "PipeWire 1.6.9 / PulseAudio Server", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 66;
}

static bool saver_marked(void) {
	const char *home = getenv("HOME");
	char path[512];
	snprintf(path, sizeof(path), "%s/.local/share/ztmetro/battery-saver", home ? home : "/tmp");
	return access(path, F_OK) == 0;
}

static double draw_battery(cairo_t *cr) {
	double y = zmc_header(cr, "battery saver");

	char cap[32], stat[32], volt[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), cap, sizeof(cap));
	read_sys_file(hw_file(hw_battery(), "status"), stat, sizeof(stat));
	read_sys_file(hw_file(hw_battery(), "voltage_now"), volt, sizeof(volt));
	int pct = cap[0] ? atoi(cap) : 51;
	double v = volt[0] ? atoi(volt) / 1000000.0 : 3.80;

	char big_str[16];
	snprintf(big_str, sizeof(big_str), "%d%%", pct);
	zmc_fg(cr);
	zmc_text(cr, big_str, FONT_LIGHT, 56, MARGIN, y, 0);
	y += 64;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	char est[64];
	const char *gauge = hw_info()->gauge;
	snprintf(est, sizeof(est), "%s, %.2f V%s%s", stat[0] ? stat : "Discharging", v, gauge[0] ? ", " : "", gauge);
	zmc_text(cr, est, FONT_REGULAR, 14, MARGIN, y, 0);
	y += 36;

	zmc_fg(cr);
	zmc_text(cr, "Battery Saver mode", FONT_SEMILIGHT, 21, MARGIN, y, 0);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	app.battery_saver = saver_marked();	/* (the shell's say, by tile or by itself) */
	zmc_text(cr, app.battery_saver ? "Conserving power" : "Standard performance", FONT_REGULAR, 13, MARGIN, y + 26, 0);
	zmc_toggle(cr, zmc.width - MARGIN - 54, y + 4, app.battery_saver);
	zmc_add_hit(0, y - 4, zmc.width, 52, ACT_BATTERY_SAVER, 0);
	y += 60;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, "Dims the screen to 40% at most, uses the power saver profile, pauses apps in the "
		"background harder and updates the weather less often. It turns on by itself at 20% and off "
		"again when the phone is charging.", FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 20;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Battery information", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, hw_info()->battery[0] ? hw_info()->battery : "Not reported", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_cpu(cairo_t *cr) {
	double y = zmc_header(cr, "processor");

	const struct hw_info *hw = hw_info();
	char load[64];
	read_sys_file("/proc/loadavg", load, sizeof(load));

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "SoC Architecture", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	char soc[96];
	snprintf(soc, sizeof(soc), "%s, %d cores", hw->soc[0] ? hw->soc : "Unknown", hw->cores);
	zmc_text(cr, soc, FONT_SEMILIGHT, 20, MARGIN, y + 18, 0);
	y += 56;

	for (int i = 0; i < hw->nr_clusters; i++) {
		const struct hw_cluster *c = &hw->cluster[i];
		const char *size = hw->nr_clusters < 2 ? "CPU" : i == 0 ? "LITTLE Cluster" :
			i == hw->nr_clusters - 1 ? "BIG Cluster" : "Middle Cluster";
		char title[128], path[96], cur[32], freq[64];
		snprintf(title, sizeof(title), "%s (%s%s%s)", size, c->cores, c->core_name[0] ? ", " : "", c->core_name);
		snprintf(path, sizeof(path), "%s/scaling_cur_freq", c->policy);
		read_sys_file(path, cur, sizeof(cur));
		if (cur[0]) snprintf(freq, sizeof(freq), "%d MHz (%d - %d MHz)", atoi(cur) / 1000, c->min_mhz, c->max_mhz);
		else snprintf(freq, sizeof(freq), "%d - %d MHz", c->min_mhz, c->max_mhz);
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, title, FONT_REGULAR, 13, MARGIN, y, 0);
		zmc_fg(cr);
		zmc_text(cr, freq, FONT_REGULAR, 16, MARGIN, y + 20, 0);
		y += 52;
	}

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "CPU Governor (tap to switch)", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, app.cpu_gov, FONT_SEMILIGHT, 22, MARGIN, y + 20, 0);
	zmc_add_hit(0, y - 4, zmc.width, 54, ACT_CPU_GOVERNOR, 0);
	y += 62;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "System Load Average", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, load[0] ? load : "0.05 0.10 0.08", FONT_REGULAR, 14, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_vm(cairo_t *cr) {
	double y = zmc_header(cr, "virtual memory");

	struct sysinfo si;
	sysinfo(&si);
	double total_ram = si.totalram * si.mem_unit / 1e9;
	double free_ram = si.freeram * si.mem_unit / 1e9;
	double used_ram = total_ram - free_ram;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	char ram_title[48];
	snprintf(ram_title, sizeof(ram_title), "Physical Memory%s%s%s", hw_info()->ram[0] ? " (" : "", hw_info()->ram, hw_info()->ram[0] ? ")" : "");
	zmc_text(cr, ram_title, FONT_REGULAR, 13, MARGIN, y, 0);
	char ram_str[64];
	snprintf(ram_str, sizeof(ram_str), "%.2f GB used of %.2f GB", used_ram, total_ram);
	zmc_fg(cr);
	zmc_text(cr, ram_str, FONT_SEMILIGHT, 20, MARGIN, y + 20, 0);
	y += 58;

	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.swappiness, "Kernel swappiness", ACT_SWAPPINESS_STEP);
	y += 62;

	static const char *const algos[] = { "lzo-rle (Fastest)", "zstd (High Ratio)", "lz4 (Balanced)" };
	y = picker(cr, y, "ZRAM compression algorithm", algos, 3, app.comp_algo_idx, ACT_COMP_ALGO_CYCLE);

	struct statvfs fs;
	if (statvfs("/", &fs) == 0) {
		double total_disk = (double)fs.f_blocks * fs.f_frsize / 1e9;
		double free_disk = (double)fs.f_bavail * fs.f_frsize / 1e9;
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		char disk_title[48];
		snprintf(disk_title, sizeof(disk_title), "%s%sStorage", hw_info()->storage, hw_info()->storage[0] ? " " : "");
		zmc_text(cr, disk_title, FONT_REGULAR, 13, MARGIN, y, 0);
		char disk_str[64];
		snprintf(disk_str, sizeof(disk_str), "%.1f GB free of %.1f GB", free_disk, total_disk);
		zmc_fg(cr);
		zmc_text(cr, disk_str, FONT_REGULAR, 16, MARGIN, y + 20, 0);
		y += 52;
	}

	return y + 20;
}

static double draw_gpu(cairo_t *cr) {
	double y = zmc_header(cr, "graphics");

	char cur_f[32];
	read_sys_file(hw_file(hw_gpu(), "cur_freq"), cur_f, sizeof(cur_f));
	const struct hw_info *hw = hw_info();

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "GPU Engine", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, hw->gpu[0] ? hw->gpu : "Unknown", FONT_SEMILIGHT, 21, MARGIN, y + 18, 0);
	y += 56;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Clock frequency", FONT_REGULAR, 13, MARGIN, y, 0);
	char f_str[64];
	if (cur_f[0]) snprintf(f_str, sizeof(f_str), "%.0f MHz%s%s%s", atol(cur_f) / 1e6, hw->gpu_freqs[0] ? " (" : "", hw->gpu_freqs, hw->gpu_freqs[0] ? ")" : "");
	else snprintf(f_str, sizeof(f_str), "%s", hw->gpu_freqs[0] ? hw->gpu_freqs : "Not reported");
	zmc_fg(cr);
	zmc_text(cr, f_str, FONT_REGULAR, 16, MARGIN, y + 20, 0);
	y += 52;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Devfreq Governor (tap to switch)", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_set_rgb(cr, ACCENTS[app.accent].color);
	zmc_text(cr, app.gpu_gov, FONT_SEMILIGHT, 22, MARGIN, y + 20, 0);
	zmc_add_hit(0, y - 4, zmc.width, 54, ACT_GPU_GOVERNOR, 0);
	y += 62;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Display Hardware", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, hw->display[0] ? hw->display : "Not reported", FONT_REGULAR, 15, MARGIN, y + 20, 0);
	y += 52;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Display Compositor", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "Wayland / wlroots 0.20 + OpenGL ES 2.0", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

static double draw_keyboard(cairo_t *cr) {
	double y = zmc_header(cr, "keyboard");
    char height[64];
    snprintf(height, sizeof(height), "Key height: %d", app.key_height);
    zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN,
        (app.key_height - 42) * 100 / 30, height, ACT_KEY_HEIGHT);
    y += 76;
    y = zmc_switch(cr, y, "Keyboard sounds", app.key_sound, ACT_KEY_SOUND);
    y = zmc_switch(cr, y, "Correct misspelled words", app.autocorrect, ACT_AUTOCORRECT);
    y = zmc_switch(cr, y, "Swipe to type", app.swipe, ACT_SWIPE);
	zmc_fg(cr);
	zmc_text(cr, "Vibrate on touch and typing", FONT_SEMILIGHT, 21, MARGIN, y, 0);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, app.haptics ? "On" : "Off", FONT_REGULAR, 13.5, MARGIN, y + 28, 0);
	zmc_toggle(cr, zmc.width - MARGIN - 54, y + 4, app.haptics);
	zmc_add_hit(0, y - 4, zmc.width, 56, ACT_HAPTICS, 0);
	y += 68;

	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "Keyboard layout", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	zmc_text(cr, "English (United States)", FONT_REGULAR, 15, MARGIN, y + 20, 0);

	return y + 60;
}

/* What is felt, and how strongly. The shell plays every pulse (it has the
 * motor) and reads these as soon as they are saved. */
static double draw_haptics(cairo_t *cr) {
	double y = zmc_header(cr, "haptics");
	y = zmc_switch(cr, y, "Vibrate on touch", app.haptics, ACT_HAPTICS);
	if (!app.haptics) {
		return y + 20;
	}
	zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.haptic_strength, "Overall strength", ACT_HAPTIC_STRENGTH);
	y += 70;
	/* a bar for each kind of touch: all the way left is off */
	for (int g = 0; g < N_HAPTIC_GROUPS; g++) {
		char caption[64];
		if (app.haptic_group[g] > 0) {
			snprintf(caption, sizeof(caption), "%s: %d%%", HAPTIC_GROUPS[g].title, app.haptic_group[g]);
		} else {
			snprintf(caption, sizeof(caption), "%s: off", HAPTIC_GROUPS[g].title);
		}
		zmc_slider(cr, MARGIN, y, zmc.width - 2 * MARGIN, app.haptic_group[g], caption, ACT_HAPTIC_GROUP + 1000 * g);
		y += 58;
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, HAPTIC_GROUPS[g].about, FONT_REGULAR, 12.5, MARGIN, y - 6, zmc.width - 2 * MARGIN) + 10;
	}
	zmc_fg(cr);
	zmc_text(cr, "Try them", FONT_SEMILIGHT, 26, MARGIN, y + 6, 0);
	y += 50;
	static const char *const pulses[] = { "tick", "tap", "click", "heavy" };
	static const char *const what[] = { "a press, a key, a notch", "something opening",
		"a switch thrown, a tile resized", "a long press, a notification" };
	for (int k = 0; k < 4; k++) {
		y = zmc_entry(cr, y, pulses[k], what[k], ACT_HAPTIC_TRY, k);
	}
	return y + 20;
}

/* The action centre's eight quick actions: which one stands in each place. */
static double draw_quick(cairo_t *cr) {
	double y = zmc_header(cr, "notifications + actions");
	for (int i = 0; i < 8; i++) {
		char caption[32];
		snprintf(caption, sizeof(caption), "Row %d, place %d", i / 4 + 1, i % 4 + 1);
		y = picker(cr, y, caption, QUICK_NAMES, N_QUICK, app.quick[i], ACT_QUICK_SLOT + i);
	}
	return y + 20;
}

/* About: what this phone is and runs, read from the system rather than written
 * in here: ztOSIAL (Device1), the device tree and the bootloader's command line,
 * /etc/os-release, the kernel, and the running shell itself
 * ($XDG_RUNTIME_DIR/ztmetro.version, which ztmetro writes when it starts). */
#ifndef ZTMETRO_VERSION
#define ZTMETRO_VERSION "unknown"
#endif

struct about_info {
	char phone[128];	/* Device1.Name, or the device tree's model */
	char hardware[256];	/* the device tree's model and ztOSIAL's codename */
	char bootloader[96];	/* androidboot.bootloader, when the bootloader passes it */
	char os[160];		/* os-release: NAME VERSION_ID */
	char os_detail[128];	/* what it is built on, and the GSI */
	char kernel[160], kernel_build[160];
	char shell[128], shell_detail[128];
};

/* a whole small file as one string: trailing newlines and NULs (the device
 * tree's strings end in one) dropped */
static bool about_file(const char *path, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (!f) return false;
	size_t n = fread(out, 1, size - 1, f);
	fclose(f);
	out[n] = 0;
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\0' || out[n - 1] == ' ')) out[--n] = 0;
	return n > 0;
}

/* KEY=value from an os-release style file, its quotes taken off */
static bool about_key(const char *path, const char *key, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char line[512];
	size_t klen = strlen(key);
	bool found = false;
	while (!found && fgets(line, sizeof(line), f)) {
		if (strncmp(line, key, klen) != 0 || line[klen] != '=') continue;
		char *v = line + klen + 1;
		v[strcspn(v, "\r\n")] = 0;
		size_t n = strlen(v);
		if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) {
			v[n - 1] = 0;
			v++;
		}
		snprintf(out, size, "%s", v);
		found = out[0] != 0;
	}
	fclose(f);
	return found;
}

static bool about_ial(const char *property, char *out, size_t size) {
	out[0] = 0;
#ifdef HAVE_ZTOS_IAL
	if (ztos_ial_get_string(NULL, "Device1", property, out, size) < 0) out[0] = 0;
#else
	(void)property; (void)size;
#endif
	return out[0] != 0;
}

static void about_load(struct about_info *a) {
	char model[128], codename[64], name[64], version[64], like[64], gsi[32];
	memset(a, 0, sizeof(*a));

	/* the phone: ztOSIAL's name for it, and what its firmware calls it */
	if (!about_file("/sys/firmware/devicetree/base/model", model, sizeof(model)))
		about_file("/sys/devices/virtual/dmi/id/product_name", model, sizeof(model));
	about_ial("Codename", codename, sizeof(codename));
	if (!about_ial("Name", a->phone, sizeof(a->phone)))
		snprintf(a->phone, sizeof(a->phone), "%s", model[0] ? model : "Unknown");
	if (model[0] && strcmp(model, a->phone) != 0)
		snprintf(a->hardware, sizeof(a->hardware), "%s%s%s", model, codename[0] ? ", " : "", codename);
	else
		snprintf(a->hardware, sizeof(a->hardware), "%s", codename);

	char cmdline[2048];
	if (about_file("/proc/cmdline", cmdline, sizeof(cmdline))) {
		const char *b = strstr(cmdline, "androidboot.bootloader=");
		if (b) {
			b += strlen("androidboot.bootloader=");
			snprintf(a->bootloader, sizeof(a->bootloader), "%.*s", (int)strcspn(b, " \n"), b);
		}
	}

	/* the system */
	const char *rel = access("/etc/os-release", R_OK) == 0 ? "/etc/os-release" : "/usr/lib/os-release";
	if (!about_key(rel, "NAME", name, sizeof(name))) snprintf(name, sizeof(name), "ztOS");
	if (about_key(rel, "VERSION_ID", version, sizeof(version)))
		snprintf(a->os, sizeof(a->os), "%s %s", name, version);
	else if (!about_key(rel, "PRETTY_NAME", a->os, sizeof(a->os)))
		snprintf(a->os, sizeof(a->os), "%s", name);

	struct utsname uts;
	bool have_uts = uname(&uts) == 0;
	const char *base = "";
	if (about_key(rel, "ID_LIKE", like, sizeof(like)) && strstr(like, "arch"))
		base = have_uts && strcmp(uts.machine, "aarch64") == 0 ? "Arch Linux ARM" : "Arch Linux";
	about_ial("GsiVersion", gsi, sizeof(gsi));
	if (strcmp(gsi, "unknown") == 0) gsi[0] = 0;
	snprintf(a->os_detail, sizeof(a->os_detail), "%s%s%s%s%s", base[0] ? "on " : "", base,
		base[0] && gsi[0] ? ", " : "", gsi[0] ? "GSI " : "", gsi);

	if (have_uts) {
		snprintf(a->kernel, sizeof(a->kernel), "Linux %s (%s)", uts.release, uts.machine);
		snprintf(a->kernel_build, sizeof(a->kernel_build), "%s", uts.version);
	}

	/* the shell that is running, as it said when it started */
	char path[512], shell_version[48], commit[24], wlroots[24];
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime) snprintf(path, sizeof(path), "%s/ztmetro.version", runtime);
	else snprintf(path, sizeof(path), "/run/user/%u/ztmetro.version", (unsigned)getuid());
	if (about_key(path, "version", shell_version, sizeof(shell_version))) {
		about_key(path, "commit", commit, sizeof(commit));
		about_key(path, "wlroots", wlroots, sizeof(wlroots));
		snprintf(a->shell, sizeof(a->shell), "ztMETRO %s%s%s%s", shell_version, commit[0] ? " (" : "", commit,
			commit[0] ? ")" : "");
		snprintf(a->shell_detail, sizeof(a->shell_detail), "Wayland, wlroots %s", wlroots[0] ? wlroots : "unknown");
	} else {
		/* a shell from before it said, or none: this Settings' own build */
		snprintf(a->shell, sizeof(a->shell), "ztMETRO %s", ZTMETRO_VERSION);
		snprintf(a->shell_detail, sizeof(a->shell_detail), "the running shell did not say which it is");
	}
}

/* a caption and its value, and a smaller line under it when there is one */
static double about_row(cairo_t *cr, double y, const char *caption, const char *value, const char *detail) {
	double w = zmc.width - 2 * MARGIN;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, caption, FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	double h = zmc_text(cr, value, FONT_SEMILIGHT, 19, MARGIN, y + 18, w);
	if (!detail || !detail[0]) return y + h + 30;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	double dh = zmc_text(cr, detail, FONT_REGULAR, 13, MARGIN, y + 18 + h + 2, w);
	return y + h + dh + 32;
}

/* read again at most every few seconds: the page draws every frame of a turn */
static const struct about_info *about_get(void) {
	static struct about_info info;
	static uint32_t loaded_at;
	static bool loaded;
	uint32_t now = zmc_now_ms();
	if (!loaded || now - loaded_at > 3000) {
		about_load(&info);
		loaded_at = now;
		loaded = true;
	}
	return &info;
}

/* the main list's line under "about" */
static void about_summary(char *out, size_t size) {
	const struct about_info *a = about_get();
	snprintf(out, size, "%s, %s", a->phone, a->os);
}

static double draw_about(cairo_t *cr) {
	char value[256];
	const struct about_info *a = about_get();
	double y = zmc_header(cr, "about");

	y = about_row(cr, y, "Phone", a->phone, a->hardware);
	if (a->bootloader[0]) y = about_row(cr, y, "Bootloader", a->bootloader, NULL);
	y = about_row(cr, y, "Operating System", a->os, a->os_detail);
	if (a->kernel[0]) y = about_row(cr, y, "Kernel", a->kernel, a->kernel_build);
	y = about_row(cr, y, "Shell", a->shell, a->shell_detail);

	struct sysinfo si;
	if (sysinfo(&si) == 0) {
		long up = si.uptime;
		snprintf(value, sizeof(value), "%ld hours, %ld mins", up / 3600, (up % 3600) / 60);
		y = about_row(cr, y, "Uptime", value, NULL);
	}

	double start_y = y;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, "a project by", FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	y += zmc_text(cr, "Zerone Brianstorm AKA Ometh Abeyrathne", FONT_SEMILIGHT, 19, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 26;

	if (app.about_show_repo) {
		zmc_accent(cr);
		y += zmc_text(cr, "https://github.com/Zerone-Laboratories/ztOS", FONT_REGULAR, 13, MARGIN, y, zmc.width - 2 * MARGIN) + 24;
	} else {
		y += 4;
	}
	zmc_add_hit(0, start_y - 4, zmc.width, y - start_y + 4, ACT_ABOUT_REPO, 0);

	return y + 10;
}

/* zrnperfd's settings: it runs as root and does the work; this only asks. */
/* Power Management: the power-related pages gathered under one category, plus
 * the SoC-sleep helper (zrn-sleepd) and the WoWLAN wake toggle. */
static double draw_power(cairo_t *cr) {
	double y = zmc_header(cr, "power");
	char detail[128];

	static const char *const profiles[] = { "Power saver", "Balanced", "Performance" };
	snprintf(detail, sizeof(detail), "%s, low power when off: %s", profiles[app.perf_profile],
		app.perf_deepsleep ? "on" : "off");
	y = zmc_entry(cr, y, "Performance", detail, ACT_OPEN_PAGE, PAGE_PERF);
	y = zmc_entry(cr, y, "Dynamic Boost System", "RapidBoost and IntelligentBoost: what they do, live",
		ACT_OPEN_PAGE, PAGE_BOOST);

	char bat_buf[32];
	read_sys_file(hw_file(hw_battery(), "capacity"), bat_buf, sizeof(bat_buf));
	int bat = bat_buf[0] ? atoi(bat_buf) : 51;
	snprintf(detail, sizeof(detail), "%d%%, %s", bat, saver_marked() ? "battery saver on" : "discharging");
	y = zmc_entry(cr, y, "Battery Saver", detail, ACT_OPEN_PAGE, PAGE_BATTERY);

	/* the SoC-sleep helper: zrn-sleepd (s2idle ~190 mA, 90 s screen-off settle,
	 * 120 s doze poll). On/off runs `sudo zrn-sleepd enable|disable`. */
	zmc_fg(cr);
	zmc_text(cr, "Sleep", FONT_SEMILIGHT, 26, MARGIN, y + 12, 0);
	y += 56;
	y = zmc_switch(cr, y, "Sleep the SoC when idle", app.sleepd_on, ACT_SLEEPD_TOGGLE);
	y = zmc_field(cr, y, "Status", app.sleep_status);

	/* wake Waydroid for notifications (WoWLAN): on a push, thaw the container
	 * to decode the notification, or leave it frozen until the next doze window */
	y = zmc_switch(cr, y, "Wake Waydroid on push", app.wowlan_on, ACT_WOWLAN_TOGGLE);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	y += zmc_text(cr, app.wowlan_on ?
		"On a push, Android is thawed at once to show the notification." :
		"Android stays frozen; the notification waits for the next sleep window.",
		FONT_REGULAR, 13, MARGIN, y - 2, zmc.width - 2 * MARGIN) + 12;

	return y + 20;
}

static double draw_perf(cairo_t *cr) {
	static const char *const profiles[] = { "Power saver", "Balanced", "Performance" };
	double y = zmc_header(cr, "performance");
	y = picker(cr, y, "Power profile", profiles, 3, app.perf_profile, ACT_PERF_PROFILE);
	y = zmc_switch(cr, y, "Low power, screen off", app.perf_deepsleep, ACT_PERF_DEEPSLEEP);

	static const char *const tickle_modes[] = { "None", "Nominal", "Moderate", "High" };
	zmc_fg(cr);
	zmc_text(cr, "Tickle", FONT_SEMILIGHT, 26, MARGIN, y, 0);
	y += 44;
	y = picker(cr, y, "On battery", tickle_modes, 4, app.tickle[0], ACT_TICKLE_BATTERY);
	y = picker(cr, y, "Plugged in", tickle_modes, 4, app.tickle[1], ACT_TICKLE_CHARGING);
	y = picker(cr, y, "Power saver profile", tickle_modes, 4, app.tickle[2], ACT_TICKLE_SAVER);
	y = zmc_field(cr, y, "Tickle now", app.tickle_now);

	char value[160], a[32], b[32], online[32];
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", a, sizeof(a));
	read_sys_file("/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq", b, sizeof(b));
	read_sys_file("/sys/devices/system/cpu/online", online, sizeof(online));
	snprintf(value, sizeof(value), "little %d MHz, big %d MHz, cores %s online",
		atoi(a) / 1000, atoi(b) / 1000, online);
	(void)0;
	y = zmc_field(cr, y, "Limits now", value);
	read_sys_file("/run/zrnperfd.status", a, sizeof(a));
	y = zmc_field(cr, y, "Daemon", a[0] ? "zrnperfd running" : "zrnperfd is not running");
	return y + 20;
}

static double draw_dev(cairo_t *cr) {
	double y = zmc_header(cr, "developer tests");
	y = zmc_switch(cr, y, "Demo tiles on Start", app.dev_demo_tiles, ACT_DEV_DEMO_TILES);
	y = zmc_switch(cr, y, "Slow motion (5x)", app.dev_slow, ACT_DEV_SLOW);
	static const char *const speeds[] = { "50 % (slow)", "75 %", "100 % (as on a Lumia)", "125 %",
		"150 %", "200 % (fast)" };
	y = picker(cr, y, "Animation speed", speeds, N_MENU_SPEEDS, app.menu_speed_idx, ACT_DEV_MENU_SPEED);
	y = zmc_switch(cr, y, "Show touches", app.dev_touches, ACT_DEV_TOUCHES);
	y = zmc_switch(cr, y, "Lock screen on wake", app.dev_lock, ACT_DEV_LOCK);
	char demo_flag[256];
	bool demoloop = access(runtime_file(demo_flag, sizeof(demo_flag), "ztos-demoloop.active"), F_OK) == 0;
	y = zmc_entry(cr, y, "DemoLoop", demoloop ? "running: tap to stop" : "start the repeating demo", ACT_DEV_DEMOLOOP, 0);
	y = zmc_entry(cr, y, "Stop DemoLoop", demoloop ? "stop and restore normal policies" : "stop a running demo", ACT_DEV_DEMOLOOP_STOP, 0);
	y = zmc_entry(cr, y, "ZrnDevTest", "logs, sensors and system state", ACT_DEV_OPEN_TEST, 0);
	return y + 20;
}

static double render_page_content(cairo_t *cr, int p) {
	switch (p) {
	case PAGE_DATE: return draw_date(cr);
	case PAGE_PERF: return draw_perf(cr);
	case PAGE_POWER: return draw_power(cr);
	case PAGE_BOOST: return draw_boost(cr);
	case PAGE_DEV: return draw_dev(cr);
	case PAGE_TOUCH: return draw_touch(cr);
	case PAGE_MAIN: return draw_main(cr);
	case PAGE_APPS: return draw_apps(cr);
	case PAGE_INSTALLED_APPS: return draw_installed_apps(cr);
	case PAGE_APP_DETAIL: return draw_app_detail(cr);
	case PAGE_DROIDLOOM: return draw_droidloom(cr);
	case PAGE_UPDATE: return draw_update(cr);
	case PAGE_THEME: return draw_theme(cr);
	case PAGE_ACCENTS: return draw_accents(cr);
	case PAGE_WALLS: return draw_wallpapers(cr);
	case PAGE_WALLGET: return draw_wallget(cr);
	case PAGE_NAVIGATION: {
		static const char *names[] = { "ztMETRO logo", "ZRN text", "Start square", "Four panes", "Circle" };
		double y = zmc_header(cr, "navigation bar");
		double gap = 12, w = (zmc.width - 2 * MARGIN - gap) / 2, h = 88;
		for (int i = 0; i < 5; i++) {
			double x = MARGIN + (i % 2) * (w + gap), ty = y + (i / 2) * (h + gap);
			cairo_set_source_rgb(cr, .08, .08, .08); cairo_rectangle(cr, x, ty, w, h); cairo_fill(cr);
			cairo_set_source_rgb(cr, 1, 1, 1);
			if (i == 1) zmc_text(cr, "ZRN", FONT_SEMILIGHT, 18, x + w / 2 - 20, ty + 24, 40);
			else if (i == 2) { cairo_rectangle(cr, x + w / 2 - 9, ty + 23, 18, 18); cairo_fill(cr); }
			else if (i == 3) { for (int q = 0; q < 4; q++) { cairo_rectangle(cr, x + w / 2 - 10 + (q % 2) * 11, ty + 22 + (q / 2) * 11, 9, 9); cairo_fill(cr); } }
			else if (i == 4) { cairo_arc(cr, x + w / 2, ty + 32, 9, 0, 2 * M_PI); cairo_fill(cr); }
			else {
				cairo_save(cr); cairo_translate(cr, x + w / 2 - 9, ty + 22); cairo_scale(cr, 18.0 / 73.65, 18.0 / 73.65);
				cairo_move_to(cr, 46.47, 10.87); cairo_line_to(cr, 0, 18.23); cairo_line_to(cr, 0, 65.35); cairo_close_path(cr); cairo_fill(cr);
				cairo_move_to(cr, 73.65, 68.49); cairo_line_to(cr, 23.23, 61.63); cairo_line_to(cr, 73.64, 0); cairo_close_path(cr); cairo_fill(cr); cairo_restore(cr);
			}
			cairo_set_source_rgb(cr, .8, .8, .8); zmc_text(cr, names[i], FONT_REGULAR, 13, x + 6, ty + 58, w - 12);
			if (app.nav_icon_idx == i) { zmc_set_rgb(cr, ACCENTS[app.accent].color); cairo_set_line_width(cr, 2); cairo_rectangle(cr, x + 1, ty + 1, w - 2, h - 2); cairo_stroke(cr); }
			zmc_add_hit(x, ty, w, h, ACT_NAV_ICON, i);
		}
		return y + 3 * (h + gap);
	}
	case PAGE_DISPLAY: return draw_display(cr);
	case PAGE_WIFI: return draw_wifi(cr);
	case PAGE_BLUETOOTH: return draw_bluetooth(cr);
	case PAGE_MOBILE: return draw_mobile(cr);
	case PAGE_AUDIO: return draw_audio(cr);
	case PAGE_BATTERY: return draw_battery(cr);
	case PAGE_CPU: return draw_cpu(cr);
	case PAGE_VM: return draw_vm(cr);
	case PAGE_GPU: return draw_gpu(cr);
	case PAGE_KEYBOARD: return draw_keyboard(cr);
	case PAGE_ABOUT: return draw_about(cr);
	case PAGE_HAPTICS: return draw_haptics(cr);
	case PAGE_QUICK: return draw_quick(cr);
	case PAGE_CORNER: return draw_corner(cr);
	case PAGE_FIND: return draw_find(cr);
	case PAGE_STORAGE: return draw_storage(cr);
	case PAGE_APN: return draw_apn(cr);
	case PAGE_WIFI_JOIN: return draw_wifi_join(cr);
	case PAGE_WIFI_NET: return draw_wifi_net(cr);
	case PAGE_PASSCODE: return draw_passcode(cr);
	case PAGE_PASSCODE_ENTRY: return draw_passcode_entry(cr);
	case PAGE_PASSCODE_KEY: return draw_passcode_key(cr);
	}
	return 0;
}

static bool is_picker(int action) {
	switch (action) {
	case ACT_TIMEOUT_CYCLE: case ACT_SCALE_CYCLE: case ACT_NAV_SIZE_CYCLE:
	case ACT_NETWORK_MODE: case ACT_COMP_ALGO_CYCLE: case ACT_PERF_PROFILE: case ACT_IB_MODE: case ACT_IB_ENGINE:
	case ACT_RINGTONE: case ACT_VIBE_PATTERN: case ACT_GLANCE_FROM: case ACT_GLANCE_TO:
	case ACT_TICKLE_BATTERY: case ACT_TICKLE_CHARGING: case ACT_TICKLE_SAVER:
	case ACT_DEV_MENU_SPEED: case ACT_APN_AUTH: case ACT_DATE_REGION: case ACT_DATE_LANG:
	case ACT_TZ_AREA: case ACT_TZ_CITY: case ACT_TEMP_UNIT:
		return true;
	}
	return action >= ACT_QUICK_SLOT && action <= ACT_QUICK_LAST;
}

static int board_choice;

/* The page first, with the new one; the shell is told when it is back (.closed),
 * because the shell's own redraw of everything then takes the cores. */
static void accent_apply(void) {
	app.accent = board_choice;
	zmc.accent = ACCENTS[app.accent].color;
	board_unsaved = true;
}

static void palette_apply(void) {
	app.palette = board_choice;
	board_unsaved = true;
	config_save();
	zmc_config_style();
	board_unsaved = false;
}

static void activate(int action, int arg) {
	/* a picker's box opens or closes it; one of its options is the choice */
	if (is_picker(action) && arg < 0) {
		open_picker = open_picker == action ? 0 : action;
		zmc_redraw();
		return;
	}
	open_picker = 0;
	if (pc_activate(action, arg)) return;
	if (action >= ACT_QUICK_SLOT && action <= ACT_QUICK_LAST) {
		if (arg >= 0 && arg < N_QUICK) {
			app.quick[action - ACT_QUICK_SLOT] = arg;
			config_save();
		}
		return;
	}
	switch (action) {
	case ACT_NONE:
		break;
	case ACT_NAV_ICON:
		if (arg >= 0 && arg <= 4) { app.nav_icon_idx = arg; config_save(); }
		break;
	case ACT_APN_FIELD:
		apn_focus = arg;
		zmc_keyboard(true);
		break;
	case ACT_APN_AUTH:
		apn_auth = arg;
		apn_note[0] = 0;
		break;
	case ACT_APN_SAVE:
		apn_focus = -1;
		zmc_keyboard(false);
		apn_save();
		break;
	case ACT_ABOUT_REPO:
		app.about_show_repo = !app.about_show_repo;
		break;
	case ACT_HAPTIC_TRY: {
		static const char *const pulses[] = { "tick system", "tap system", "click system", "heavy system" };
		zmc_haptic(pulses[arg & 3]);
		break;
	}
    case ACT_DATE_AUTO:
        if (!date_pipe) { date_auto = !date_auto; date_focus = -1; zmc_keyboard(false); }
        break;
    case ACT_DATE_FIELD:
        if (!date_pipe && arg >= 0 && arg < 4) { date_focus = arg; zmc_keyboard(true); }
        break;
    case ACT_DATE_REGION:
        if (!date_pipe && arg >= 0 && arg < 11) {
            date_selected = arg;
            snprintf(date_region, sizeof(date_region), "%s", DATE_LOCALES[arg]);
            static const char *const pools[] = { "us", "uk", "lk", "lk", "in", "de", "fr", "jp", "au", "cn", "" };
            snprintf(date_fields[3], sizeof(date_fields[3]), "%s%spool.ntp.org", pools[arg], pools[arg][0] ? "." : "");
        }
        break;
    case ACT_TZ_AUTO:
        if (!date_pipe) {
            tz_auto = !tz_auto;
            snprintf(date_note, sizeof(date_note), "%s", tz_auto ? "Tap save to find the time zone" : "Choose a region and a city, then tap save");
        }
        break;
    case ACT_TZ_AREA:
        if (!date_pipe && arg >= 0 && arg < N_TZ_AREAS && arg != tz_area) {
            tz_load(arg, NULL);
            /* UTC is a zone itself; elsewhere, a city is chosen next */
            if (!TZ_DIRS[arg][0]) snprintf(date_fields[2], sizeof(date_fields[2]), "UTC");
            snprintf(date_note, sizeof(date_note), "%s", tz_n ? "Now choose a city, then tap save" : "Tap save to apply");
        }
        break;
    case ACT_TZ_CITY:
        if (!date_pipe && tz_area >= 0 && arg >= 0 && arg < tz_n) {
            tz_city = arg;
            snprintf(date_fields[2], sizeof(date_fields[2]), "%s/%s", TZ_DIRS[tz_area], tz_raw[arg]);
            snprintf(date_note, sizeof(date_note), "Tap save to apply %s", tz_shown[arg]);
        }
        break;
    case ACT_TEMP_UNIT:
        if (arg >= 0 && arg < 3) temp_save(arg);
        break;
    case ACT_DATE_LANG:
        if (!date_pipe && arg >= 0 && arg < 11 && arg != date_lang) {
            date_lang = arg;
            date_job(3);	/* applied at once, not with save */
        }
        break;
    case ACT_DATE_SYNC:
        date_focus = -1; zmc_keyboard(false); date_job(2);
        break;
    case ACT_DATE_SAVE:
        date_focus = -1; zmc_keyboard(false); date_job(true);
        break;
	case ACT_APP_SELECT:
		if (arg >= 0 && arg < installed_count) {
			installed_selected = arg;
			background_error[0] = 0;
			bg_reload();
			zmc_go(PAGE_APP_DETAIL, 1);
		}
		break;
	case ACT_CORNER_APP:
		if (arg >= 0 && arg < installed_count) {
			const char *id = installed_apps[arg].id;
			int k = -1;
			for (int i = 0; i < corner_n; i++) if (!strcmp(corner_ids[i], id)) k = i;
			if (k >= 0) {
				memmove(corner_ids[k], corner_ids[k + 1], (size_t)(corner_n - 1 - k) * sizeof(corner_ids[0]));
				corner_n--;
			} else if (corner_n < CORNER_MAX) {
				snprintf(corner_ids[corner_n++], sizeof(corner_ids[0]), "%s", id);
			}
			corner_save();
		}
		break;
	case ACT_STORAGE_CLEAN:
		if (st_known && st_kb[ST_TEMP] > 0 && !st_pipe) {
			st_known = false;
			st_cleaning = true;
			st_refresh(ST_CLEAN);
		}
		break;
	case ACT_FIND_TOGGLE:
		app.find_on = !app.find_on;
		config_save();
		break;
	case ACT_FIND_WORD:
		find_focus = 0;
		snprintf(find_edit, sizeof(find_edit), "%s", app.find_word);
		zmc_keyboard(true);
		break;
	case ACT_FIND_SAVE:
		if (strlen(find_edit) >= 4) {
			snprintf(app.find_word, sizeof(app.find_word), "%s", find_edit);
			find_focus = -1;
			zmc_keyboard(false);
			config_save();
		}
		break;
	case ACT_CORNER_START:
		if (corner_n > 0) {
			char ctl[256];
			corner_save();
			pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "corner on\n");
		}
		break;
	case ACT_APP_BATCH:
		zmc_turn(arg);
		installed_batch += arg * SETTINGS_APPS_BATCH;
		if (installed_batch < 0) installed_batch = 0;
		break;
	case ACT_APP_BACKGROUND:
		if (installed_selected >= 0 && installed_selected < installed_count) {
			const char *id = installed_apps[installed_selected].id;
			bg_reload();
			bool on = !bg_contains(id);
			if (!bg_set(id, on)) {
				int error = errno;
				bg_reload();
				snprintf(background_error, sizeof(background_error), "Could not save background apps: %s", strerror(error));
			} else {
				background_error[0] = 0;
				char ctl[768];
				pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "background\n");
			}
		}
		break;
	case ACT_OPEN_PAGE:
		if (arg == PAGE_INSTALLED_APPS || arg == PAGE_CORNER) installed_load();
		if (arg == PAGE_CORNER) corner_load();
		if (arg == PAGE_STORAGE) { st_known = false; st_refresh(NULL); }
		if (arg == PAGE_MAIN || arg == PAGE_APPS) {
			hub_tab = arg;	/* where back returns to from a page under it */
		}
		if (arg == PAGE_WALLGET) wg_start();	/* the network, from here only */
		if (arg == PAGE_WALLS) {
			wall_cat_open = -1;	/* opens on the categories */
			wall_leave_at = 0;
			if (n_walls < 0) walls_scan();
			for (int c = 0; c < n_cats; c++) wall_prefetch(cat_first[c]);	/* their first photos */
			wall_kick();
		}
		zmc_go(arg, 1);
		break;
	case ACT_PALETTE:
		if (zmc_board_up()) {
			board_choice = arg;
			zmc_board_choose(palette_apply);
			break;
		}
		app.palette = arg;
		config_save();
		zmc_config_style();	/* this app's dots in it at once */
		if (zmc.page == PAGE_ACCENTS) {
			zmc_go(PAGE_THEME, -1);
		} else {
			zmc_redraw();
		}
		break;
	case ACT_ACCENT_OPEN:
		accent_board_open();
		break;
	case ACT_ACCENT:
		if (zmc_board_up()) {
			board_choice = arg;
			zmc_board_choose(accent_apply);
			break;
		}
		app.accent = arg;
		config_save();
		if (zmc.page == PAGE_ACCENTS) {
			zmc_go(PAGE_THEME, -1);	/* (opened directly, by name) */
		}
		break;
	case ACT_WALL_TARGET:
		app.wall_target = arg;
		break;
	case ACT_WALL_CAT:
		/* the first screen of photos made, then the rows swivel out and the
		 * category's rows swivel in, the photos on them */
		{
			uint32_t now = zmc_now_ms();
			int n = cat_count[arg];
			for (int i = 0; i < n && i < 6; i++) wall_prefetch(cat_first[arg] + i);
			wall_open_at = now + WALL_TURN_MS;	/* the cells, once the rows are in */
			for (int i = 0; i < n && i < 6; i++) {	/* their photos come in with them */
				wall_arrive[cat_first[arg] + i] = wall_open_at - (uint32_t)WALL_PHOTO_IN_MS;
			}
			wall_busy_until = now + WALL_TURN_MS + (uint32_t)(zb_delay(n) + ZB_SWIVEL_IN_MS) + 50;	/* the last cell's swivel */
			wall_kick();
			zmc_turn(1);
			wall_cat_open = arg;
		}
		break;
	case ACT_WG_FORM:
		wg_form = arg;
		break;
	case ACT_WG_GET:
		wg_get_one(arg);
		break;
	case ACT_WG_CANCEL:
		g_atomic_int_set(&wg_cancel, 1);
		break;
	case ACT_WALL: {
		const char *path = arg > 0 && arg <= n_walls ? walls[arg - 1] : "";
		if (app.wall_target != 2) snprintf(app.start_wall, sizeof(app.start_wall), "%s", path);
		if (app.wall_target != 1) snprintf(app.lock_wall, sizeof(app.lock_wall), "%s", path);
		config_save();
		break;
	}
	case ACT_COLUMNS:
		app.columns = arg;
		config_save();
		break;
	case ACT_STYLE:
		app.style = arg;
		config_save();	/* the shell reads it on SIGHUP and starts the session again in it */
		break;
	case ACT_THEME:
		app.theme = !app.theme;	/* toggle dark <-> light */
		config_save();	/* sets zmc.theme and SIGHUPs the shell, which re-reads the theme */
		break;
	case ACT_FROST:
		app.frost = !app.frost;
		config_save();	/* SIGHUPs the shell; apps follow the file by inotify */
		break;
	case ACT_HAPTICS:
		app.haptics = !app.haptics;
		config_save();
		break;
	case ACT_BT_POWER:
		bt.on = !bt.on;
		bt.status[0] = 0;
		/* bt_act: a search under way (8 s from opening the page) is cut
		 * short for it; bt_refresh would drop the tap */
		bt_act(bt.on ? "bluetoothctl power on >/dev/null 2>&1; bluetoothctl discoverable on >/dev/null 2>&1; "
			"bluetoothctl --timeout 8 scan on >/dev/null 2>&1" :
			"bluetoothctl power off >/dev/null 2>&1", NULL);
		break;
	case ACT_BT_MENU_CLOSE:
		bt_menu = -1;
		break;
	case ACT_BT_MENU: {
		int which = bt_menu;
		bt_menu = -1;
		if (which < 0 || which >= bt.n) break;
		activate(arg == 1 ? ACT_BT_FORGET : ACT_BT_DEVICE, which);
		return;
	}
	case ACT_BT_SCAN:
		snprintf(bt.status, sizeof(bt.status), "searching for 10 seconds…");
		bt_refresh("bluetoothctl --timeout 10 scan on >/dev/null 2>&1");
		zmc_redraw();
		break;
	case ACT_BT_DEVICE:
	case ACT_BT_FORGET: {
		if (arg < 0 || arg >= bt.n || !bt_mac_ok(bt.dev[arg].mac)) break;
		struct bt_device *d = &bt.dev[arg];
		char cmd[640];
		const char *target = NULL;
		if (action == ACT_BT_FORGET) {
			snprintf(cmd, sizeof(cmd), "bluetoothctl remove %s >/dev/null 2>&1", d->mac);
			snprintf(bt.status, sizeof(bt.status), "forgot %.60s", d->name);
		} else if (d->connected) {
			snprintf(cmd, sizeof(cmd), "bluetoothctl disconnect %s >/dev/null 2>&1", d->mac);
			snprintf(bt.status, sizeof(bt.status), "disconnecting %.60s…", d->name);
		} else if (d->paired) {
			snprintf(cmd, sizeof(cmd), "timeout 20 bluetoothctl connect %s >/dev/null 2>&1", d->mac);
			target = d->mac;
			snprintf(bt.status, sizeof(bt.status), "connecting to %.60s…", d->name);
		} else {
			/* headsets pair with "just works": no code to compare. Not
			 * pairable, the keys would not be kept for the next time. */
			snprintf(cmd, sizeof(cmd), "bluetoothctl pairable on >/dev/null 2>&1; "
				"timeout 30 bluetoothctl --agent NoInputNoOutput pair %s >/dev/null 2>&1; "
				"bluetoothctl trust %s >/dev/null 2>&1; timeout 20 bluetoothctl connect %s >/dev/null 2>&1",
				d->mac, d->mac, d->mac);
			target = d->mac;
			snprintf(bt.status, sizeof(bt.status), "pairing with %.60s…", d->name);
		}
		bt_act(cmd, target);
		zmc_redraw();
		break;
	}
	case ACT_WIFI_RADIO:
		if (app.wifi_on) {
			if (system("nmcli radio wifi off 2>/dev/null &") != 0) {}
		} else {
			if (system("nmcli radio wifi on 2>/dev/null &") != 0) {}
		}
		app.wifi_on = !app.wifi_on;
		wifi_refresh(app.wifi_on ? "sleep 3" : NULL);
		break;
	case ACT_GLANCE_NIGHT:
		app.glance_night = !app.glance_night;
		config_save();
		break;
	case ACT_GLANCE_FROM:
		app.glance_from = arg;
		config_save();
		break;
	case ACT_GLANCE_TO:
		app.glance_to = arg;
		config_save();
		break;
	case ACT_GLANCE:
		app.glance = !app.glance;
		config_save();	/* (the shell takes it on its reload) */
		break;
	case ACT_DOUBLE_TAP:
		app.double_tap = !app.double_tap;
		config_save();
		{
			const char *runtime = getenv("XDG_RUNTIME_DIR");
			char ctl_path[256];
			snprintf(ctl_path, sizeof(ctl_path), "%s/ztmetro.ctl", runtime ? runtime : "/tmp");
			pipe_tell(ctl_path, app.double_tap ? "double_tap on\n" : "double_tap off\n");
		}
		break;
	case ACT_WIFI_SUSPEND:
		app.wifi_suspend = !app.wifi_suspend;
		config_save();
		{
			const char *runtime = getenv("XDG_RUNTIME_DIR");
			char ctl_path[256];
			snprintf(ctl_path, sizeof(ctl_path), "%s/ztmetro.ctl", runtime ? runtime : "/tmp");
			pipe_tell(ctl_path, app.wifi_suspend ? "wifi_suspend on\n" : "wifi_suspend off\n");
		}
		break;
	case ACT_WIFI_MENU_CLOSE:
		wifi_menu = -1;
		break;
	case ACT_WIFI_MENU: {
		/* an item of the held network's menu: connect or disconnect, details, delete */
		int which = wifi_menu;
		wifi_menu = -1;
		if (which < 0 || which >= app.n_networks) {
			break;
		}
		struct network *n = &app.networks[which];
		if (arg == 0 && n->in_use) {
			wifi_net_set(n->ssid);
			activate(ACT_WIFI_DISCONNECT, 0);
		} else if (arg == 0) {
			activate(ACT_WIFI_CONNECT, which);
		} else if (arg == 1) {
			activate(ACT_WIFI_DETAILS, which);
		} else if (arg == 2) {
			wifi_net_set(n->ssid);
			activate(ACT_WIFI_FORGET, 0);
		}
		return;
	}
	case ACT_WIFI_DETAILS:
		if (arg >= 0 && arg < app.n_networks) {
			wifi_net_set(app.networks[arg].ssid);
			zmc_go(PAGE_WIFI_NET, 1);
		}
		break;
	case ACT_WIFI_FORGET: {
		char first[300], quoted[200];
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(first, sizeof(first), "nmcli connection delete id %s >/dev/null 2>&1", quoted);
		snprintf(app.wifi_status, sizeof(app.wifi_status), "deleting %.40s...", wifi_net);
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		wifi_refresh(first);
		break;
	}
	case ACT_WIFI_DISCONNECT: {
		char first[300], quoted[200];
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(first, sizeof(first), "nmcli connection down id %s >/dev/null 2>&1", quoted);
		snprintf(app.wifi_status, sizeof(app.wifi_status), "disconnecting from %.40s...", wifi_net);
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		wifi_refresh(first);
		break;
	}
	case ACT_WIFI_AUTO: {
		char command[320], quoted[200];
		wifi_net_auto = !wifi_net_auto;
		shell_quote(quoted, sizeof(quoted), wifi_net);
		snprintf(command, sizeof(command), "nmcli connection modify id %s connection.autoconnect %s "
			">/dev/null 2>&1 &", quoted, wifi_net_auto ? "yes" : "no");
		if (system(command) != 0) {}
		break;
	}
	case ACT_WIFI_CONNECT: {
		if (arg < 0 || arg >= app.n_networks) {
			break;
		}
		struct network *n = &app.networks[arg];
		if (n->in_use) {
			/* the one it is on: its details */
			wifi_net_set(n->ssid);
			zmc_go(PAGE_WIFI_NET, 1);
			break;
		}
		if (zmc.page == PAGE_WIFI_NET) {
			zmc_go(PAGE_WIFI, -1);
		}
		if (strlen(n->ssid) >= 64) {
			break;
		}
		if (n->known || !n->secured) {
			/* one it has been on before, or an open one: straight on */
			char first[400], quoted[200];
			shell_quote(quoted, sizeof(quoted), n->ssid);
			snprintf(first, sizeof(first), n->known ? "nmcli -w 15 connection up id %s >/dev/null 2>&1" :
				"nmcli -w 20 device wifi connect %s >/dev/null 2>&1", quoted);
			snprintf(app.wifi_status, sizeof(app.wifi_status), "connecting to %.40s...", n->ssid);
			snprintf(wifi_joining, sizeof(wifi_joining), "%s", n->ssid);
			wifi_refresh(first);
		} else {
			/* a new one with a password: asked for on a page of its own */
			snprintf(wifi_join_ssid, sizeof(wifi_join_ssid), "%s", n->ssid);
			wifi_password[0] = 0;
			wifi_show_password = false;
			wifi_typing = true;
			zmc_go(PAGE_WIFI_JOIN, 1);
			zmc_keyboard(true);
		}
		break;
	}
	case ACT_WIFI_PASSWORD:
		wifi_typing = true;
		zmc_keyboard(true);
		break;
	case ACT_WIFI_SHOW:
		wifi_show_password = !wifi_show_password;
		break;
	case ACT_WIFI_JOIN:
		wifi_join();
		break;
	case ACT_WIFI_RESCAN:
		wifi_refresh("nmcli device wifi rescan 2>/dev/null; sleep 2");
		break;
	case ACT_PERF_PROFILE: {
		static const char *names[] = { "powersave", "balanced", "performance" };
		char command[48];
		app.perf_profile = arg;
		snprintf(command, sizeof(command), "profile %s\n", names[app.perf_profile]);
		perf_tell(command);
		break;
	}
	case ACT_IB_MODE: {
		static const char *names[] = { "off", "shadow", "on" };
		char command[32];
		snprintf(command, sizeof(command), "ib %s\n", names[arg < 0 || arg > 2 ? 1 : arg]);
		perf_tell(command);
		snprintf(ib.mode, sizeof(ib.mode), "%s", names[arg < 0 || arg > 2 ? 1 : arg]);
		break;
	}
	case ACT_IB_ENGINE:
		perf_tell(arg == 1 ? "ib engine score\n" : "ib engine cpu\n");
		snprintf(ib.prefer, sizeof(ib.prefer), "%s", arg == 1 ? "score" : "cpu");
		break;
	case ACT_PERF_DEEPSLEEP:
		app.perf_deepsleep = !app.perf_deepsleep;
		perf_tell(app.perf_deepsleep ? "deepsleep on\n" : "deepsleep off\n");
		break;
	case ACT_SLEEPD_TOGGLE:
		/* needs root: the same passwordless sudo path the Power app uses */
		if (system(app.sleepd_on ? "sudo -n /usr/local/sbin/zrn-sleepd disable >/dev/null 2>&1" :
				"sudo -n /usr/local/sbin/zrn-sleepd enable >/dev/null 2>&1") != 0) {}
		sleep_load();	/* reflect the new state at once */
		break;
	case ACT_WOWLAN_TOGGLE:
		/* writes /var/lib/zrn-sleep/wake_waydroid (1 on, 0 off); zrn-pushd reads
		 * it to decide whether a push thaws Waydroid or waits for the doze window */
		app.wowlan_on = !app.wowlan_on;
		if (system(app.wowlan_on ? "sudo -n /usr/local/sbin/zrn-sleepd wowlan on >/dev/null 2>&1" :
				"sudo -n /usr/local/sbin/zrn-sleepd wowlan off >/dev/null 2>&1") != 0) {}
		break;
	case ACT_DROIDLOOM_TOGGLE: {
		bool target = !app.dl_on;
		app.dl_on = target;
		app.dl_busy = true;
		app.dl_want = target ? 1 : 0;
		app.dl_busy_since = zmc_now_ms();
		snprintf(app.dl_busy_msg, sizeof(app.dl_busy_msg), target ? "Turning on..." : "Turning off...");
		if (system(target ? "sudo -n " DROIDLOOM_CTL " on >/dev/null 2>&1 &" :
				"sudo -n " DROIDLOOM_CTL " off >/dev/null 2>&1 &") != 0) {}
		zmc_redraw();
		break;
	}
	case ACT_UPDATE_CHECK:
	case ACT_UPDATE_INSTALL:
		if (update_busy()) break;
		if (action == ACT_UPDATE_INSTALL && !upd.confirm) {
			upd.confirm = true;	/* a whole-system upgrade: asked twice */
			zmc_redraw();
			break;
		}
		upd.confirm = false;
		upd.asked_ms = zmc_now_ms();
		if (system(action == ACT_UPDATE_CHECK ?
				"systemctl start --no-block ztos-update-check.service >/dev/null 2>&1 &" :
				"systemctl start --no-block ztos-update-apply.service >/dev/null 2>&1 &") != 0) {}
		zmc_redraw();
		break;
	case ACT_DROIDLOOM_RESTART:
		if (app.dl_on && !app.dl_busy) {
			app.dl_busy = true;
			app.dl_want = 2;
			app.dl_busy_since = zmc_now_ms();
			snprintf(app.dl_busy_msg, sizeof(app.dl_busy_msg), "Restarting...");
			if (system("sudo -n " DROIDLOOM_CTL " restart >/dev/null 2>&1 &") != 0) {}
			zmc_redraw();
		}
		break;
	case ACT_TICKLE_BATTERY:
	case ACT_TICKLE_CHARGING:
	case ACT_TICKLE_SAVER: {
		static const char *const conditions[] = { "battery", "charging", "saver" };
		static const char *const modes[] = { "none", "nominal", "moderate", "high" };
		int c = action - ACT_TICKLE_BATTERY;
		char command[48];
		app.tickle[c] = arg;
		snprintf(command, sizeof(command), "tickle %s %s\n", conditions[c], modes[app.tickle[c]]);
		perf_tell(command);
		break;
	}
	case ACT_DEV_DEMO_TILES:
		app.dev_demo_tiles = !app.dev_demo_tiles;
		config_save();
		break;
	case ACT_DEV_MENU_SPEED:
		app.menu_speed_idx = arg;
		config_save();
		break;
	case ACT_DEV_SLOW:
		app.dev_slow = !app.dev_slow;
		config_save();
		break;
	case ACT_DEV_TOUCHES:
		app.dev_touches = !app.dev_touches;
		config_save();
		break;
	case ACT_TOUCH_MAP: {
		char ctl[768];
		pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "touchmap open\n");
		break;
	}
	case ACT_TOUCH_CLEAR: {
		char ctl[768];
		pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "deadspots clear\n");
		usleep(150000);	/* the shell writes the file; the page counts it again */
		break;
	}
	case ACT_DEV_LOCK:
		app.dev_lock = !app.dev_lock;
		config_save();
		break;
	case ACT_DEV_DEMOLOOP: {
		char demo_flag[256];
		if (access(runtime_file(demo_flag, sizeof(demo_flag), "ztos-demoloop.active"), F_OK) == 0)
			system("systemctl --user stop ztos-demoloop.service >/dev/null 2>&1");
		else
			system("systemctl --user start ztos-demoloop.service >/dev/null 2>&1");
		break;
	}
	case ACT_DEV_DEMOLOOP_STOP:
		system("systemctl --user stop ztos-demoloop.service >/dev/null 2>&1");
		break;
	case ACT_DEV_OPEN_TEST:
		if (system("zrndevtest >/dev/null 2>&1 &") != 0) {}
		break;
	case ACT_BRIGHTNESS_STEP:
		app.brightness = (app.brightness >= 100) ? 25 : app.brightness + 25;
		config_save();
		break;
	case ACT_OPENTONE:
		app.opentone = !app.opentone;
		pipe_tell("/run/ztoscsf-sensord.ctl", app.opentone ? "opentone on\n" : "opentone off\n");
		break;
	case ACT_AUTOBRIGHTNESS:
		app.autobrightness = !app.autobrightness;
		pipe_tell("/run/ztoscsf-sensord.ctl", app.autobrightness ? "auto on\n" : "auto off\n");
		pipe_tell("/run/zrn-sensord.ctl", app.autobrightness ? "auto on\n" : "auto off\n");
		if (!app.autobrightness) {
			config_save();	/* back to the level the slider shows */
		}
		break;
	case ACT_TIMEOUT_CYCLE:
		app.timeout_idx = arg;
		config_save();
		break;
	case ACT_SCALE_CYCLE:
		if (app.scale_idx != arg) {
			app.scale_idx = arg;
			config_save();
			/* the shell takes a new scale only as it starts: it restarts
			 * (greetd starts it again), and the apps with it */
			char ctl[512];
			pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), "restart\n");
		}
		break;
	case ACT_KEY_SOUND:
		app.key_sound = !app.key_sound;
		config_save();
		break;
	case ACT_SWIPE:
		app.swipe = !app.swipe;
		config_save();
		break;
	case ACT_PIC_TILES:
		app.pic_in_tiles = !app.pic_in_tiles;
		config_save();
		break;
	case ACT_AUTOCORRECT:
		app.autocorrect = !app.autocorrect;
		config_save();	/* (the shell takes it on its reload) */
		break;
	case ACT_NAV_SIZE_CYCLE:
		app.nav_size_idx = arg;
		break;
	case ACT_MOBILE_DATA:
		/* ztoscorenetworkingd's: the same thing the action centre's tile asks */
		app.mobile_data = !app.mobile_data;
		cell.data_on = app.mobile_data;
		pipe_tell("/run/ztoscorenetworking.ctl", app.mobile_data ? "data on\n" : "data off\n");
		pipe_tell("/run/zrn-modem.ctl", app.mobile_data ? "data on\n" : "data off\n");
		break;
	case ACT_ROAMING:
		app.roaming = !app.roaming;
		break;
	case ACT_NETWORK_MODE:
		app.network_mode = arg;
		break;
	case ACT_MEDIA_VOL_STEP:
		app.media_vol = (app.media_vol >= 100) ? 0 : app.media_vol + 20;
		config_save();
		{
			char cmd[64];
			snprintf(cmd, sizeof(cmd), "pactl set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null &", app.media_vol);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_RING_VOL_STEP:
		app.ring_vol = (app.ring_vol >= 100) ? 0 : app.ring_vol + 20;
		config_save();
		break;
	case ACT_RINGTONE:
		ringtone_choose(arg);
		break;
	case ACT_VIBE_PATTERN:
		if (arg >= 0 && arg < VIBE_N_KINDS) {
			snprintf(vibe_pattern, sizeof(vibe_pattern), "%s", VIBE_KINDS[arg].id);
			ring_preferences(true);
			ringtone_stop();
			vibe_preview_play(true);
		}
		break;
	case ACT_OPEN_SOUND:
		if (system("ztsound >/dev/null 2>&1 &") != 0) {}
		break;
	case ACT_VIBE_PREVIEW:
		ringtone_stop();
		vibe_preview_play(true);
		break;
	case ACT_VIBRATE_RING:
		app.vibrate_ring = !app.vibrate_ring;
		ring_preferences(true);
		break;
	case ACT_VIBRATE_SILENT:
		app.vibrate_silent = !app.vibrate_silent;
		ring_preferences(true);
		break;
	case ACT_BATTERY_SAVER: {
		/* the shell's: the profile, the light, and its mark (saver_set) */
		char ctl[300];
		app.battery_saver = !app.battery_saver;
		pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), app.battery_saver ? "saver on\n" : "saver off\n");
		break;
	}
	case ACT_CPU_GOVERNOR:
		if (strcmp(app.cpu_gov, "schedutil") == 0) {
			snprintf(app.cpu_gov, sizeof(app.cpu_gov), "performance");
		} else {
			snprintf(app.cpu_gov, sizeof(app.cpu_gov), "schedutil");
		}
		{
			char cmd[256];
			snprintf(cmd, sizeof(cmd),
				"ztos-auth sh -c 'echo %s > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor && echo %s > /sys/devices/system/cpu/cpufreq/policy4/scaling_governor' 2>/dev/null &",
				app.cpu_gov, app.cpu_gov);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_ZRAM_TOGGLE:
		app.zram_enabled = !app.zram_enabled;
		break;
	case ACT_SWAPPINESS_STEP:
		app.swappiness = (app.swappiness >= 100) ? 10 : app.swappiness + 20;
		{
			char cmd[128];
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %d > /proc/sys/vm/swappiness' 2>/dev/null &", app.swappiness);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_COMP_ALGO_CYCLE:
		app.comp_algo_idx = arg;
		break;
	case ACT_GPU_GOVERNOR:
		if (strcmp(app.gpu_gov, "simple_ondemand") == 0) {
			snprintf(app.gpu_gov, sizeof(app.gpu_gov), "userspace");
		} else {
			snprintf(app.gpu_gov, sizeof(app.gpu_gov), "simple_ondemand");
		}
		{
			char cmd[128];
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %s > %s/governor' 2>/dev/null &", app.gpu_gov, hw_gpu());
			if (system(cmd) != 0) {}
		}
		break;
	}
}

/* Where a point on the screen is on the page: the title does not scroll. */

/* A slider is being dragged, or has just been let go. */
/* The shell's control pipe stays open for a drag's sixty lines a second, and
 * is opened again if the shell has gone. */
static void brightness_tell(int permille) {
	static int fd = -1;
	char line[40];
	int n = snprintf(line, sizeof(line), "brightness-fine %d\n", permille);
	signal(SIGPIPE, SIG_IGN);
	for (int attempt = 0; attempt < 2; attempt++) {
		if (fd < 0) {
			const char *runtime = getenv("XDG_RUNTIME_DIR");
			char path[256];
			snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime ? runtime : "/tmp");
			fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
			if (fd < 0) return;
		}
		if (write(fd, line, n) == n || errno != EPIPE) return;
		close(fd);
		fd = -1;
	}
}

static void slide(int action, int value, bool done) {
	static uint32_t saved;
	char cmd[160];
	if (action >= ACT_HAPTIC_GROUP && action % 1000 == ACT_HAPTIC_GROUP && action / 1000 < N_HAPTIC_GROUPS) {
		/* one kind of touch's own strength; under 5 % is off */
		int g = action / 1000;
		app.haptic_group[g] = value < 5 ? 0 : value;
		if (done) {
			static const char *const sample[] = { "tap system", "tap nav", "tap tiles", "tick slide",
				"tap apps", "key keys" };
			config_save();
			zmc_haptic(sample[g]);	/* how it feels now */
		}
		return;
	}
	switch (action) {
	case ACT_TILE_CLEAR:
		app.tile_alpha = 100 - (value > 80 ? 80 : value);	/* (never quite clear: the names must read) */
		if (done) config_save();	/* the shell lays Start out again on it */
		break;
	case ACT_BRIGHTNESS_STEP:
		app.brightness = value < 2 ? 2 : value;
		if (app.autobrightness) {
			/* a hand on the slider takes over from the light sensor */
			app.autobrightness = false;
			pipe_tell("/run/ztoscsf-sensord.ctl", "auto off\n");
		}
		/* live to the shell, which eases between these: a step every frame,
		 * finer than a percent. The lifted position always goes */
		if (done || zmc_now_ms() - saved >= 16) {
			saved = zmc_now_ms();
			brightness_tell(zmc.slider_permille < 20 ? 20 : zmc.slider_permille);
		}
		if (done) {
			config_save();
		}
		break;
	case ACT_HAPTIC_STRENGTH:
		app.haptic_strength = value < 10 ? 10 : value;
		if (done) {
			config_save();	/* the shell plays a click at the new strength */
		}
		break;
	case ACT_KEY_HEIGHT:
        app.key_height = 42 + value * 30 / 100;
        if (done) config_save();
        break;
    case ACT_MEDIA_VOL_STEP:
        app.media_vol = value;
		if (done) {
			config_save();
			snprintf(cmd, sizeof(cmd), "pactl set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null &", value);
			if (system(cmd) != 0) {}
		}
		break;
	case ACT_RING_VOL_STEP:
		app.ring_vol = value;
		if (done) config_save();
		break;
	case ACT_SWAPPINESS_STEP:
		app.swappiness = value;
		if (done) {
			snprintf(cmd, sizeof(cmd), "ztos-auth sh -c 'echo %d > /proc/sys/vm/swappiness' 2>/dev/null &", value);
			if (system(cmd) != 0) {}
		}
		break;
	}
}

static void cell_tick(void) {
	cell_load();
	zmc_redraw();
}

/* What NetworkManager knows of the network on the details page: its address
 * and the rest while it is connected, and whether it joins by itself. Asked in
 * the background, drawn when the answer is here. */
static void wifi_net_ready(int fd, void *data) {
	static char buf[1200];
	ssize_t n = read(fd, buf + wifi_net_len, sizeof(buf) - 1 - wifi_net_len);
	if (n > 0) {
		wifi_net_len += (size_t)n;
		if (wifi_net_len < sizeof(buf) - 1) return;
	}
	zmc_watch_fd(fd, NULL, NULL);
	pclose(wifi_net_pipe);
	wifi_net_pipe = NULL;
	buf[wifi_net_len] = 0;
	wifi_net_info[0] = 0;
	char *save = NULL;
	for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *colon = strchr(line, ':');
		if (!colon || !colon[1]) continue;
		*colon = 0;
		const char *name = !strncmp(line, "IP4.ADDRESS", 11) ? "IP address" :
			!strncmp(line, "IP4.GATEWAY", 11) ? "Gateway" : !strncmp(line, "IP4.DNS", 7) ? "DNS server" :
			!strcmp(line, "GENERAL.HWADDR") ? "MAC address" : NULL;
		if (!strcmp(line, "connection.autoconnect")) {
			wifi_net_auto = strcmp(colon + 1, "no") != 0;
		} else if (name && !strstr(wifi_net_info, name)) {
			size_t at = strlen(wifi_net_info);
			char value[80];
			/* (nmcli writes a colon inside a value as "\:") */
			size_t o = 0;
			for (const char *c = colon + 1; *c && o + 1 < sizeof(value); c++) {
				if (*c != '\\') value[o++] = *c;
			}
			value[o] = 0;
			snprintf(wifi_net_info + at, sizeof(wifi_net_info) - at, "%s|%s\n", name, value);
		}
	}
	zmc_redraw();
}

static void wifi_net_set(const char *ssid) {
	char command[700], quoted[200];
	snprintf(wifi_net, sizeof(wifi_net), "%s", ssid);
	wifi_net_info[0] = 0;
	wifi_net_auto = true;
	if (wifi_net_pipe) return;
	shell_quote(quoted, sizeof(quoted), ssid);
	/* the profile's own setting; and the device's addresses if it is the one in use */
	snprintf(command, sizeof(command), "nmcli -t -f connection.autoconnect connection show id %s 2>/dev/null; "
		"D=$(nmcli -t -f DEVICE,TYPE device | sed -n 's/:wifi$//p' | head -1); "
		"[ \"$(nmcli -t -f GENERAL.CONNECTION device show \"$D\" 2>/dev/null | cut -d: -f2-)\" = %s ] && "
		"nmcli -t -f GENERAL.HWADDR,IP4.ADDRESS,IP4.GATEWAY,IP4.DNS device show \"$D\" 2>/dev/null",
		quoted, quoted);
	wifi_net_pipe = popen(command, "r");
	if (!wifi_net_pipe) return;
	wifi_net_len = 0;
	zmc_watch_fd(fileno(wifi_net_pipe), wifi_net_ready, NULL);
}

/* Join the network on the sign-in page with what was typed, and go back to
 * the list to see what comes of it. */
static void wifi_join(void) {
	char first[600], ssid[200], password[260];
	shell_quote(ssid, sizeof(ssid), wifi_join_ssid);
	shell_quote(password, sizeof(password), wifi_password);
	/* a failed try leaves a profile with the wrong password behind: removed,
	 * so that the next tap asks again */
	snprintf(first, sizeof(first), "nmcli -w 25 device wifi connect %s password %s >/dev/null 2>&1 || "
		"nmcli connection delete id %s >/dev/null 2>&1", ssid, password, ssid);
	snprintf(app.wifi_status, sizeof(app.wifi_status), "connecting to %.40s...", wifi_join_ssid);
	snprintf(wifi_joining, sizeof(wifi_joining), "%s", wifi_join_ssid);
	wifi_typing = false;
	wifi_password[0] = 0;
	zmc_keyboard(false);
	zmc_go(PAGE_WIFI, -1);
	wifi_refresh(first);
}

static void perf_tick(void) {
	perf_load();
	zmc_redraw();
}

static void sleep_tick(void) {
	sleep_load();
	zmc_redraw();	/* the sleep status line is live while the page is open */
}

static bool back(void) {
	if (open_picker) {	/* back closes an open picker first, as on the phone */
		open_picker = 0;
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_MAIN || zmc.page == PAGE_APPS) {
		return false;	/* either tab of the hub: back leaves the app */
	}
	if (pc_back()) return true;
	if (zmc.page == PAGE_APP_DETAIL) { zmc_go(PAGE_INSTALLED_APPS, -1); return true; }
	if (zmc.page == PAGE_INSTALLED_APPS) { zmc_go(PAGE_APPS, -1); return true; }
	zmc_every(0, NULL);	/* the performance page's refresh, if it was running */
	if (zmc.page == PAGE_WIFI && wifi_menu >= 0) {
		wifi_menu = -1;	/* back puts the menu away first */
		zmc_redraw();
		return true;
	}
	if (zmc.page == PAGE_WIFI_NET) {
		zmc_go(PAGE_WIFI, -1);
		return true;
	}
	if (zmc.page == PAGE_WIFI_JOIN) {
		wifi_typing = false;
		wifi_password[0] = 0;
		zmc_keyboard(false);
		zmc_go(PAGE_WIFI, -1);
		return true;
	}
	if (zmc.page == PAGE_ACCENTS) {
		zmc_go(PAGE_THEME, -1);	/* the picker is under the theme page */
		return true;
	}
	if (zmc.page == PAGE_WALLGET) {
		zmc_go(PAGE_WALLS, -1);
		return true;
	}
	if (zmc.page == PAGE_WALLS) {
		if (wall_cat_open >= 0) {	/* a category: its photos swivel out, then back to the categories */
			if (!wall_leave_at) {
				wall_leave_at = zmc_now_ms();
				wall_kick();
			}
			return true;
		}
		zmc_go(PAGE_THEME, -1);
		return true;
	}
	if (zmc.page == PAGE_DATE) { date_focus = -1; zmc_keyboard(false); }
	if (zmc.page == PAGE_FIND && find_focus >= 0) { find_focus = -1; zmc_keyboard(false); }
	if (zmc.page == PAGE_APN) {
		apn_focus = -1;
		zmc_keyboard(false);
		zmc_go(PAGE_MOBILE, -1);	/* it is under the cellular page */
		return true;
	}
	if (zmc.page == PAGE_PERF || zmc.page == PAGE_BOOST || zmc.page == PAGE_BATTERY) {
		zmc_go(PAGE_POWER, -1);	/* these three live under Power Management now */
		return true;
	}
	zmc_go(hub_tab, -1);
	return true;
}

static void arrived(int page) {
	if (page != PAGE_AUDIO) ringtone_stop();
	if (page == PAGE_MAIN || page == PAGE_PASSCODE) pc_refresh();	/* the hub's line and the page */
	if (page == PAGE_PASSCODE || page == PAGE_PASSCODE_ENTRY) zmc_every(1000, pc_tick);	/* a wait counts down */
    if (page == PAGE_DATE) { date_focus = -1; date_job(false); }
	if (page == PAGE_MAIN || page == PAGE_APPS) {
		hub_tab = page;	/* swiped to: where back returns to from under it */
		if (page == PAGE_APPS) droidloom_load();
	}
	if (page == PAGE_DROIDLOOM) {
		droidloom_load();
		zmc_every(1500, droidloom_tick);
	}
	if (page == PAGE_UPDATE) {
		update_load();
		upd.confirm = false;
		zmc_every(2000, update_tick);	/* how a check or an install goes, live */
	}
	if (page == PAGE_MOBILE) {
		cell_load();
		zmc_every(3000, cell_tick);	/* "connecting" becomes "connected" by itself */
	} else if (page == PAGE_APN) {
		zmc_every(0, NULL);
		apn_load();
	}
	if (page == PAGE_BLUETOOTH) {
		/* found by others while it is open, and looking for them */
		bt.status[0] = 0;
		bt_menu = -1;
		bt_refresh("bluetoothctl discoverable on >/dev/null 2>&1; bluetoothctl --timeout 8 scan on >/dev/null 2>&1");
		bt_ticks = 0;
		zmc_every(2000, bt_tick);
	} else if (page == PAGE_MAIN) {
		bt_refresh(NULL);	/* the hub's line says whether it is on */
	}
	if (page == PAGE_WIFI) {
		wifi_refresh(NULL);
	} else if (page == PAGE_PERF) {
		perf_load();
		zmc_every(2000, perf_tick);	/* "Tickle now", while this page is open */
	} else if (page == PAGE_POWER) {
		sleep_load();
		zmc_every(2000, sleep_tick);	/* the sleep status line is live here */
	} else if (page == PAGE_BOOST) {
		ib.text_at = 0;
		ib_tick();
		zmc_every(IB_FRAME_MS, ib_tick);	/* the network moves while this page is open */
	} else if (page == PAGE_DISPLAY) {
		display_tick();
		zmc_every(700, display_tick);
	}
}

/* A finger held on something: a network's menu. */
static bool held(int action, int arg) {
	if (zmc.page == PAGE_BLUETOOTH && action == ACT_BT_DEVICE && arg >= 0 && arg < bt.n && bt_menu < 0) {
		bt_menu = arg;
		return true;
	}
	if (zmc.page == PAGE_WIFI && action == ACT_WIFI_CONNECT && arg >= 0 && arg < app.n_networks &&
			wifi_menu < 0) {
		wifi_menu = arg;
		return true;
	}
	return false;
}

/* The Windows 10 style's menu: the hub's places, each straight to its page
 * (and back from it to the hub's tab it is under, as from the hub). */
static const struct { const char *label; enum page page; } nav_places[] = {
	{ "system", PAGE_MAIN }, { "applications", PAGE_APPS }, { "theme", PAGE_THEME },
	{ "display", PAGE_DISPLAY }, { "Wi-Fi", PAGE_WIFI }, { "Bluetooth", PAGE_BLUETOOTH },
	{ "cellular + SIM", PAGE_MOBILE }, { "ringtones + sounds", PAGE_AUDIO },
	{ "notifications + actions", PAGE_QUICK }, { "power management", PAGE_POWER },
	{ "date + region", PAGE_DATE }, { "phone update", PAGE_UPDATE }, { "about", PAGE_ABOUT },
};
#define N_NAV_PLACES (int)(sizeof(nav_places) / sizeof(nav_places[0]))

static int settings_nav(const char **labels, int max, int *current) {
	int n = N_NAV_PLACES < max ? N_NAV_PLACES : max;
	*current = -1;
	for (int i = 0; i < n; i++) {
		labels[i] = nav_places[i].label;
		if ((int)nav_places[i].page == zmc.page) *current = i;
	}
	return n;
}

static void settings_nav_go(int index) {
	if (index < 0 || index >= N_NAV_PLACES || (int)nav_places[index].page == zmc.page) return;
	enum page p = nav_places[index].page;
	if (p != PAGE_MAIN && p != PAGE_APPS) hub_tab = PAGE_MAIN;	/* (back from it: the hub) */
	activate(ACT_OPEN_PAGE, p);
}

static const struct zmc_app settings = {
	.app_id = "ztsettings", .title = "Settings", .caps = "SETTINGS",
	.render = render_page_content, .activate = activate, .slide = slide,
	.back = back, .arrived = arrived, .text = typed, .hold = held, .overlay = settings_overlay,
	.nav = settings_nav, .nav_go = settings_nav_go,
};

/* --render PAGE FILE: draw one page into a PNG and leave, touching no display.
 * That is how the look is checked without opening the app on the phone. */
/* Pages by name: --render PAGE, and `ztsettings PAGE` (Hyperscan opens one). */
static const struct { const char *name; enum page page; } pages[] = {
	{ "date", PAGE_DATE }, { "main", PAGE_MAIN }, { "apps", PAGE_APPS }, { "installed-apps", PAGE_INSTALLED_APPS }, { "theme", PAGE_THEME }, { "accents", PAGE_ACCENTS }, { "wallpapers", PAGE_WALLS }, { "wallget", PAGE_WALLGET }, { "display", PAGE_DISPLAY },
	{ "wifi", PAGE_WIFI }, { "bluetooth", PAGE_BLUETOOTH }, { "mobile", PAGE_MOBILE }, { "audio", PAGE_AUDIO },
	{ "battery", PAGE_BATTERY }, { "cpu", PAGE_CPU }, { "vm", PAGE_VM },
	{ "gpu", PAGE_GPU }, { "keyboard", PAGE_KEYBOARD }, { "about", PAGE_ABOUT },
	{ "perf", PAGE_PERF }, { "power", PAGE_POWER }, { "boost", PAGE_BOOST }, { "dev", PAGE_DEV }, { "haptics", PAGE_HAPTICS }, { "quick", PAGE_QUICK }, { "corner", PAGE_CORNER }, { "find", PAGE_FIND }, { "storage", PAGE_STORAGE }, { "apn", PAGE_APN }, { "wifijoin", PAGE_WIFI_JOIN }, { "wifinet", PAGE_WIFI_NET },
	{ "passcode", PAGE_PASSCODE }, { "passcode-entry", PAGE_PASSCODE_ENTRY }, { "passcode-key", PAGE_PASSCODE_KEY }, { "touch", PAGE_TOUCH },
	{ "droidloom", PAGE_DROIDLOOM }, { "update", PAGE_UPDATE },
};

static int page_named(const char *name) {
	for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
		if (strcmp(pages[i].name, name) == 0) return pages[i].page;
	}
	return -1;
}

static int render_to_file(const char *name, const char *path) {
	for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
		if (strcmp(pages[i].name, name) == 0) {
			if (pages[i].page == PAGE_WIFI) {
				wifi_load();
			}
			if (pages[i].page == PAGE_INSTALLED_APPS) installed_load();
			if (pages[i].page == PAGE_BOOST) ib_render_prepare();
			if (pages[i].page == PAGE_POWER) sleep_load();
			if (pages[i].page == PAGE_DROIDLOOM) droidloom_load();
			if (pages[i].page == PAGE_UPDATE) update_load();
			if (pages[i].page == PAGE_WALLGET) wg_render_prepare();
			if (pages[i].page >= PAGE_PASSCODE && pages[i].page <= PAGE_PASSCODE_KEY) pc_render_prepare(pages[i].page);
			/* 664 points: the app area on the phone; ZT_RENDER_HEIGHT for a whole long page */
			int height = getenv("ZT_RENDER_HEIGHT") ? atoi(getenv("ZT_RENDER_HEIGHT")) : 664;
			return zmc_render_png(&settings, pages[i].page, height > 0 ? height : 664, path);
		}
	}
	fprintf(stderr, "ztsettings: no page called %s\n", name);
	return 2;
}

int main(int argc, char **argv) {
	signal(SIGCHLD, SIG_DFL);
	config_load();
	ring_preferences(false);
	atexit(ringtone_stop);
	if (argc == 4 && strcmp(argv[1], "--render") == 0) {
		/* ZT_OPEN_PICKER=ACTION draws that list picker open, for reviews */
		if (getenv("ZT_OPEN_PICKER")) {
			open_picker = atoi(getenv("ZT_OPEN_PICKER"));
		}
		if (getenv("ZT_ABOUT_REPO")) {
			app.about_show_repo = true;
		}
		return render_to_file(argv[2], argv[3]);
	}
	if (argc == 2 && page_named(argv[1]) >= 0) {
		int page = page_named(argv[1]);
		if (page == PAGE_WIFI) wifi_load();
		if (page == PAGE_INSTALLED_APPS) installed_load();
		if (page == PAGE_DROIDLOOM) droidloom_load();
		if (page == PAGE_UPDATE) { update_load(); zmc_every(2000, update_tick); }
		if (page == PAGE_WALLGET) wg_start();
		return zmc_run(&settings, page);
	}
	if (argc > 1) {
		fprintf(stderr, "usage: ztsettings [PAGE] [--render PAGE FILE]\n");
		return 2;
	}
	return zmc_run(&settings, PAGE_MAIN);
}
