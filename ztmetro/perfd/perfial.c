/* perfial: see perfial.h */
#include "perfial.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* the Galaxy S9's, as zrnperfd had them built in until ztOSIAL */
#define S9_GPU		"/sys/class/devfreq/17500000.gpu"
#define S9_TEMP_DIR	"/sys/module/s9p_cpufreq/parameters/"
#define S9_BATTERY	"/sys/class/power_supply/max170xx_battery/current_now"
#define S9_BIG_POLICY	4

#define MAX_POLICY	16
#define MAX_ONLINE	16

static struct {
	bool loaded;
	time_t mtime;
	long cap[MAX_POLICY][MAX_ONLINE + 1];	/* [policy][cores online] kHz, 0 unset */
	bool has_caps;
	char thermal[3][192];			/* big, little, gpu, as the file names them */
	/* or, when it names none of those, the sensors of each: the kernel's
	 * thermal zones ("cpu4-thermal", "cluster1-thermal", "gpu-top-thermal"),
	 * sorted by the clusters' cpus; the hottest of a group counts */
	char group[3][8][96];
	int n_group[3];
	int cluster_cpus[MAX_POLICY][MAX_ONLINE];	/* -1 ended */
	int n_clusters;
	bool celsius;
	char gpu[192];
	char battery[192];
} ial;

static const char *const thermal_names[] = { "big", "little", "gpu" };

/* the cluster (0 the first, the efficiency one) cpu `cpu` is in, or -1 */
static int cluster_of(int cpu)
{
	for (int c = 0; c < ial.n_clusters; c++)
		for (int k = 0; ial.cluster_cpus[c][k] >= 0; k++)
			if (ial.cluster_cpus[c][k] == cpu)
				return c;
	return -1;
}

/* a thermal zone the file names by the kernel's name: into big, little or gpu */
static void thermal_sort(const char *name, const char *path)
{
	int group = -1, n;
	if (strstr(name, "gpu")) {
		group = 2;
	} else if (sscanf(name, "cpu%d-thermal", &n) == 1 || sscanf(name, "cpu%d", &n) == 1) {
		int c = cluster_of(n);
		group = c < 0 ? -1 : c == ial.n_clusters - 1 && ial.n_clusters > 1 ? 0 : 1;
	} else if (sscanf(name, "cluster%d", &n) == 1) {
		group = ial.n_clusters > 1 && n == ial.n_clusters - 1 ? 0 : 1;
	}
	if (group < 0 || ial.n_group[group] >= 8)
		return;
	snprintf(ial.group[group][ial.n_group[group]++], sizeof(ial.group[0][0]), "%s", path);
}

bool perfial_load(void)
{
	struct stat st;
	if (stat(PERFIAL_ENV, &st) != 0)
		return ial.loaded;
	if (ial.loaded && st.st_mtime == ial.mtime)
		return true;
	FILE *f = fopen(PERFIAL_ENV, "r");
	if (!f)
		return ial.loaded;
	memset(&ial, 0, sizeof(ial));
	ial.celsius = true;
	char line[256];
	static char zones[48][2][96];
	int n_zones = 0;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *value = strchr(line, '=');
		if (!value)
			continue;
		*value++ = 0;
		int policy, online;
		if (sscanf(line, "cap.policy%d.%d", &policy, &online) == 2 &&
		    policy >= 0 && policy < MAX_POLICY && online >= 1 && online <= MAX_ONLINE) {
			ial.cap[policy][online] = atol(value);
			ial.has_caps = true;
		} else if (!strncmp(line, "cluster.policy", 14) && ial.n_clusters < MAX_POLICY) {
			int *cpus = ial.cluster_cpus[ial.n_clusters++];
			int k = 0;
			for (char *t = strtok(value, ","); t && k < MAX_ONLINE - 1; t = strtok(NULL, ","))
				cpus[k++] = atoi(t);
			cpus[k] = -1;
		} else if (!strncmp(line, "thermal.", 8)) {
			bool named = false;
			for (int i = 0; i < 3; i++)
				if (!strcmp(line + 8, thermal_names[i])) {
					snprintf(ial.thermal[i], sizeof(ial.thermal[i]), "%s", value);
					named = true;
				}
			if (!named && n_zones < 48) {
				snprintf(zones[n_zones][0], sizeof(zones[0][0]), "%.95s", line + 8);
				snprintf(zones[n_zones][1], sizeof(zones[0][1]), "%.95s", value);
				n_zones++;
			}
		} else if (!strcmp(line, "thermal_unit")) {
			ial.celsius = strcmp(value, "millicelsius") != 0;
		} else if (!strcmp(line, "gpu_devfreq")) {
			snprintf(ial.gpu, sizeof(ial.gpu), "%s", value);
		} else if (!strcmp(line, "battery_current")) {
			snprintf(ial.battery, sizeof(ial.battery), "%s", value);
		}
	}
	fclose(f);
	for (int z = 0; z < n_zones; z++)
		thermal_sort(zones[z][0], zones[z][1]);
	ial.loaded = true;
	ial.mtime = st.st_mtime;
	fprintf(stderr, "zrnperfd: ztOSIAL topology from %s\n", PERFIAL_ENV);
	return true;
}

bool perfial_loaded(void)
{
	return ial.loaded;
}

long perfial_cap(int policy, int online)
{
	if (ial.loaded && !ial.has_caps)
		return 0;	/* the phone names none: its clusters run to their top */
	if (!ial.loaded) {
		/* the S9's big-core ceilings by cores up (2026-10-25: four at 2.3-2.7 GHz
		 * drew more than the battery and PMIC deliver) */
		if (policy != S9_BIG_POLICY)
			return 0;
		return online >= 3 ? 1794000 : online == 2 ? 2314000 : 2704000;
	}
	if (policy < 0 || policy >= MAX_POLICY)
		return 0;
	/* that many cores, or the nearest count below that has one: the safe side */
	for (int n = online > MAX_ONLINE ? MAX_ONLINE : online; n >= 1; n--)
		if (ial.cap[policy][n])
			return ial.cap[policy][n];
	return 0;
}

const char *perfial_thermal(const char *name)
{
	for (int i = 0; i < 3; i++) {
		if (strcmp(name, thermal_names[i]))
			continue;
		if (ial.loaded && ial.thermal[i][0])
			return ial.thermal[i];
		if (ial.loaded)
			return NULL;	/* the phone names no such sensor */
		static char fallback[3][96];
		snprintf(fallback[i], sizeof(fallback[i]), S9_TEMP_DIR "temp_%s", name);
		return fallback[i];
	}
	return NULL;
}

int perfial_temp(const char *name)
{
	int i = !strcmp(name, "big") ? 0 : !strcmp(name, "little") ? 1 : !strcmp(name, "gpu") ? 2 : -1;
	if (i < 0)
		return -1;
	const char *one = perfial_thermal(name);
	int hot = -1;
	for (int k = -1; k < (one ? 0 : ial.n_group[i]); k++) {
		const char *path = k < 0 ? one : ial.group[i][k];
		if (!path)
			continue;
		FILE *f = fopen(path, "r");
		int t;
		if (f && fscanf(f, "%d", &t) == 1) {
			if (!perfial_celsius())
				t /= 1000;
			if (t > hot)
				hot = t;
		}
		if (f)
			fclose(f);
	}
	return hot;
}

bool perfial_celsius(void)
{
	return !ial.loaded || ial.celsius;
}

const char *perfial_gpu(void)
{
	return ial.loaded && ial.gpu[0] ? ial.gpu : S9_GPU;
}

const char *perfial_battery_current(void)
{
	if (ial.loaded && ial.battery[0])
		return ial.battery;
	/* else the first supply of type Battery that reports a current (the
	 * OnePlus 6T's bq27411-0), and only then the S9's */
	static char found[160];
	static bool looked;
	if (!looked) {
		looked = true;
		DIR *d = opendir("/sys/class/power_supply");
		struct dirent *e;
		while (d && !found[0] && (e = readdir(d))) {
			char path[160], type[16] = "";
			if (e->d_name[0] == '.')
				continue;
			snprintf(path, sizeof(path), "/sys/class/power_supply/%.100s/type", e->d_name);
			FILE *f = fopen(path, "r");
			if (!f)
				continue;
			if (!fgets(type, sizeof(type), f))
				type[0] = 0;
			fclose(f);
			snprintf(path, sizeof(path), "/sys/class/power_supply/%.100s/current_now", e->d_name);
			struct stat st;
			if (!strncmp(type, "Battery", 7) && stat(path, &st) == 0)
				snprintf(found, sizeof(found), "%s", path);
		}
		if (d)
			closedir(d);
	}
	return found[0] ? found : S9_BATTERY;
}

const char *perfial_gpu_file(const char *leaf)
{
	static char buf[4][224];
	static int next;
	char *out = buf[next++ % 4];
	snprintf(out, sizeof(buf[0]), "%s/%s", perfial_gpu(), leaf);
	return out;
}
