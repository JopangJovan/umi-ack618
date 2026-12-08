// SPDX-License-Identifier: GPL-2.0-only
/*
 * umi-fod-bridge — Clean, low-latency native FOD HBM bridge for Xiaomi Mi 10 (umi)
 *
 * Architecture:
 *   1. Direct kernel evdev thread on "fts" touchscreen (/dev/input/eventX):
 *      - Tracks multi-touch slots (ABS_MT_SLOT / TRACKING_ID / X / Y) + BTN_INFO.
 *      - Sub-millisecond detection when a finger enters/leaves the Goodix optical
 *        FOD sensor circle (center 539, 1906, radius 115).
 *   2. Event-driven GF_HAL state thread (reads line-buffered logcat from GF_HAL):
 *      - Tracks whether fingerprint auth/enroll is actually active so HBM never
 *        fires during normal touch usage.
 *      - Forces HBM off immediately on auth success / enroll complete / cancel /
 *        finger up.
 *   3. Safety watchdog (4s max HBM on-time) so the OLED panel can never get
 *      stuck in HBM if an up event is missed.
 *
 * Kernel interface:
 *   - /sys/class/drm/card0-DSI-1/fod_ui_ready  ("1" = HBM on + sysfs_notify, "0" = HBM off)
 *   - /data/local/tmp/fod-display-ready        ("1" = enable libfodui.so DRM ready check)
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FOD_CENTER_X        539
#define FOD_CENTER_Y        1906
#define FOD_RADIUS          115
#define FOD_RADIUS_SQ       (FOD_RADIUS * FOD_RADIUS)
#define MAX_SLOTS           16
#define HBM_WATCHDOG_MS     4000

#define SYSFS_FOD_UI_READY  "/sys/class/drm/card0-DSI-1/fod_ui_ready"
#define SYSFS_AOD_KEEP_ON   "/sys/devices/platform/soc/ae00000.display-subsystem/ae94000.dsi/ae94000.dsi.0/aod_keep_on"
#define SYSFS_BL_POWER      "/sys/class/backlight/panel0-backlight/bl_power"
#define SYSFS_BL_BRIGHTNESS "/sys/class/backlight/panel0-backlight/brightness"
#define DEV_XIAOMI_TOUCH    "/dev/xiaomi-touch"
#define TMP_DISPLAY_READY   "/data/local/tmp/fod-display-ready"
#define LIGHT_FIFO_PATH     "/data/local/tmp/umi-fod-light.fifo"
#define ACK_FIFO_PATH       "/data/local/tmp/umi-fod-ack.fifo"
#define LOG_FILE            "/data/local/tmp/umi-fod-bridge.log"

#ifndef BTN_INFO
#define BTN_INFO            0x166
#endif

struct mt_slot {
	int tracking_id;
	int x;
	int y;
};

enum disp_state {
	DISP_ON = 0,
	DISP_DOZE = 1,
	DISP_DOZE_SUSPEND = 2,
	DISP_OFF = 3,
};

static volatile sig_atomic_t g_running = 1;
static atomic_bool g_fod_active = false;
static atomic_bool g_enrolling = false;
static atomic_bool g_in_fod = false;
static atomic_int g_disp_state = DISP_ON;
static atomic_bool g_screen_off_fod = false;
static atomic_int g_saved_on_bl = 600;
static atomic_int_fast64_t g_last_wake_ms = 0;
static atomic_bool g_hbm_on = false;
static atomic_int_fast64_t g_hbm_on_ts_ms = 0;

static pthread_mutex_t g_hbm_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log = NULL;

static int64_t now_ms(void);
static void log_msg(const char *fmt, ...);
static int write_sysfs_val(const char *path, const char *val);

static bool is_dt2w_enabled(void)
{
	int fd = open(DEV_XIAOMI_TOUCH, O_RDWR);
	if (fd < 0)
		return false;
	int buf[2] = { 14, 0 };
	int rc = ioctl(fd, 0x5401, buf);
	close(fd);
	return (rc == 0 && buf[0] != 0);
}

static void send_xiaomi_touch_extcmd(int mode, int val)
{
	int fd = open(DEV_XIAOMI_TOUCH, O_RDWR);
	if (fd < 0) {
		log_msg("xiaomi-touch open failed: %s", strerror(errno));
		return;
	}
	int buf[4] = { mode, val, 0, 0 };
	int rc = ioctl(fd, 0x5400, buf);
	close(fd);
	log_msg("xiaomi-touch extcmd(%d,%d) rc=%d", mode, val, rc);
}

static int read_bl_brightness(void)
{
	char buf[32] = {0};
	int fd = open(SYSFS_BL_BRIGHTNESS, O_RDONLY);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	return (n > 0) ? atoi(buf) : -1;
}

/* Wait briefly for ColorOS wake brightness ramp to start settling */
static void wait_bl_settled(void)
{
	int prev = read_bl_brightness();
	int stable = 0;
	for (int i = 0; i < 6; i++) { /* max 120ms */
		usleep(20000);
		int cur = read_bl_brightness();
		if (cur >= 200 && cur == prev) {
			stable++;
			if (stable >= 2)
				return;
		} else {
			stable = 0;
			prev = cur;
		}
	}
}

static void clamp_doze_brightness(void)
{
	if (atomic_load(&g_disp_state) != DISP_DOZE_SUSPEND || atomic_load(&g_hbm_on))
		return;
	if (now_ms() - atomic_load(&g_last_wake_ms) < 1500)
		return;
	int br = read_bl_brightness();
	/* Panoramic AOD requests OPlus DOZE-mode nit curve (~1567/2047 on linear panel).
	 * Clamp to ~110/2047 (~5.4%) ONLY while settled in DOZE_SUSPEND. */
	if (br > 160)
		write_sysfs_val(SYSFS_BL_BRIGHTNESS, "110");
}

static void restore_on_brightness_if_clamped(void)
{
	int br = read_bl_brightness();
	if (br == 110) {
		int saved = atomic_load(&g_saved_on_bl);
		if (saved < 220)
			saved = 600;
		char v[16];
		snprintf(v, sizeof(v), "%d", saved);
		write_sysfs_val(SYSFS_BL_BRIGHTNESS, v);
		log_msg("restored ON brightness %d (was clamped at 110)", saved);
	}
}

static bool is_panel_powered_off(void)
{
	char buf[32] = {0};
	int fd = open(SYSFS_BL_POWER, O_RDONLY);
	if (fd >= 0) {
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0 && atoi(buf) != 0)
			return true;
	}
	return (atomic_load(&g_disp_state) == DISP_OFF);
}

static bool is_screen_off(void)
{
	if (atomic_load(&g_disp_state) != DISP_ON)
		return true;
	char buf[32] = {0};
	int fd = open(SYSFS_BL_POWER, O_RDONLY);
	if (fd >= 0) {
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0 && atoi(buf) != 0)
			return true;
	}
	return false;
}

static int g_light_fd = -1;
static int g_ack_fd = -1;
static int g_uinput_fd = -1;

static void init_uinput_wakeup(void)
{
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		log_msg("uinput open failed: %s (fallback to input keyevent)", strerror(errno));
		return;
	}
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	ioctl(fd, UI_SET_KEYBIT, KEY_WAKEUP);
	ioctl(fd, UI_SET_KEYBIT, KEY_SLEEP);
	ioctl(fd, UI_SET_KEYBIT, KEY_F4);

	struct uinput_setup usetup;
	memset(&usetup, 0, sizeof(usetup));
	usetup.id.bustype = BUS_VIRTUAL;
	usetup.id.vendor = 0x18d1;
	usetup.id.product = 0xf0d1;
	snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "umi-fod-wake");

	if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
		log_msg("uinput setup/create failed: %s", strerror(errno));
		close(fd);
		return;
	}
	g_uinput_fd = fd;
	log_msg("uinput KEY_WAKEUP device ready (0.05ms wakeup)");
}

static void wakeup_screen(void)
{
	static int64_t last_wake_ms = 0;
	int64_t now = now_ms();
	if (now - last_wake_ms < 500)
		return;
	last_wake_ms = now;
	atomic_store(&g_last_wake_ms, now);

	if (g_uinput_fd >= 0) {
		struct input_event ev[4];
		memset(ev, 0, sizeof(ev));
		ev[0].type = EV_KEY; ev[0].code = KEY_WAKEUP; ev[0].value = 1;
		ev[1].type = EV_SYN; ev[1].code = SYN_REPORT; ev[1].value = 0;
		ev[2].type = EV_KEY; ev[2].code = KEY_WAKEUP; ev[2].value = 0;
		ev[3].type = EV_SYN; ev[3].code = SYN_REPORT; ev[3].value = 0;
		ssize_t n = write(g_uinput_fd, ev, sizeof(ev));
		log_msg("FOD touch -> uinput KEY_WAKEUP (bytes=%zd)", n);
	} else {
		int rc = system("/system/bin/input keyevent 224 >/dev/null 2>&1 &");
		log_msg("FOD touch -> input keyevent 224 (rc=%d)", rc);
	}
}

static void send_aod_tap_f4(void)
{
	static int64_t last_f4_ms = 0;
	int64_t now = now_ms();
	if (now - last_f4_ms < 350)
		return;
	last_f4_ms = now;
	if (g_uinput_fd >= 0) {
		struct input_event ev[4];
		memset(ev, 0, sizeof(ev));
		ev[0].type = EV_KEY; ev[0].code = KEY_F4; ev[0].value = 1;
		ev[1].type = EV_SYN; ev[1].code = SYN_REPORT; ev[1].value = 0;
		ev[2].type = EV_KEY; ev[2].code = KEY_F4; ev[2].value = 0;
		ev[3].type = EV_SYN; ev[3].code = SYN_REPORT; ev[3].value = 0;
		ssize_t n = write(g_uinput_fd, ev, sizeof(ev));
		log_msg("AOD touch -> uinput KEY_F4 (bytes=%zd)", n);
	}
}

static void sleep_screen(void)
{
	if (g_uinput_fd >= 0) {
		struct input_event ev[4];
		memset(ev, 0, sizeof(ev));
		ev[0].type = EV_KEY; ev[0].code = KEY_SLEEP; ev[0].value = 1;
		ev[1].type = EV_SYN; ev[1].code = SYN_REPORT; ev[1].value = 0;
		ev[2].type = EV_KEY; ev[2].code = KEY_SLEEP; ev[2].value = 0;
		ev[3].type = EV_SYN; ev[3].code = SYN_REPORT; ev[3].value = 0;
		ssize_t n = write(g_uinput_fd, ev, sizeof(ev));
		log_msg("screen-off FOD abort -> uinput KEY_SLEEP (bytes=%zd)", n);
	}
}

static void set_sf_disable_hwc(bool disable)
{
	int rc = system(disable ? "service call SurfaceFlinger 1008 i32 1 >/dev/null 2>&1"
				: "service call SurfaceFlinger 1008 i32 0 >/dev/null 2>&1");
	log_msg("SF disable_hwc=%d (rc=%d)", disable ? 1 : 0, rc);
}

static void send_light_char(char c)
{
	if (g_light_fd < 0)
		g_light_fd = open(LIGHT_FIFO_PATH, O_WRONLY | O_NONBLOCK);
	if (g_light_fd >= 0) {
		char cmd[2] = { c, '\n' };
		if (write(g_light_fd, cmd, 2) < 0 && errno == EPIPE) {
			close(g_light_fd);
			g_light_fd = -1;
		}
	}
}

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void log_msg(const char *fmt, ...)
{
	va_list ap;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	if (!g_log)
		return;
	fprintf(g_log, "[%ld.%03ld] ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fputc('\n', g_log);
	fflush(g_log);
}

static int write_str_file(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
	if (fd < 0)
		return -1;
	ssize_t n = write(fd, val, strlen(val));
	close(fd);
	return (n < 0) ? -1 : 0;
}

static int write_sysfs_val(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return -1;
	ssize_t n = write(fd, val, strlen(val));
	close(fd);
	return (n < 0) ? -1 : 0;
}

static void wait_light_ack(int timeout_ms)
{
	if (g_ack_fd < 0)
		return;
	struct pollfd pfd = { .fd = g_ack_fd, .events = POLLIN };
	if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
		char buf[32];
		while (read(g_ack_fd, buf, sizeof(buf)) > 0)
			;
	}
}

static void drain_light_ack(void)
{
	if (g_ack_fd < 0)
		return;
	char buf[32];
	while (read(g_ack_fd, buf, sizeof(buf)) > 0)
		;
}

static void set_fod_cpu_boost(bool boost)
{
	if (boost) {
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "1612800");
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "2246400");
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "2649600");
	} else {
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "691200");
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "710400");
		write_sysfs_val("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "844800");
	}
}

static void set_hbm_state(bool enable, const char *reason)
{
	pthread_mutex_lock(&g_hbm_lock);
	bool cur = atomic_load(&g_hbm_on);
	if (cur == enable) {
		pthread_mutex_unlock(&g_hbm_lock);
		return;
	}

	bool enrolling = atomic_load(&g_enrolling);
	if (enable) {
		set_fod_cpu_boost(true);
		/*
		 * Wait for UmiFodLight's txApplySync(true) ACK so UmiFodDim is
		 * guaranteed committed to SurfaceFlinger regardless of vsync phase.
		 */
		drain_light_ack();
		send_light_char('1');
		wait_light_ack(enrolling ? 80 : 150);
		if (!enrolling)
			usleep(4000); /* allow DPU scanout of latched UmiFodDim before HBM */
		if (write_sysfs_val(SYSFS_FOD_UI_READY, "1") == 0) {
			write_str_file(TMP_DISPLAY_READY, "1\n");
			chmod(TMP_DISPLAY_READY, 0666);
			atomic_store(&g_hbm_on, true);
			atomic_store(&g_hbm_on_ts_ms, now_ms());
			log_msg("HBM ON (%s)", reason);
		} else {
			send_light_char('0');
			if (!enrolling)
				set_fod_cpu_boost(false);
			log_msg("HBM ON FAILED (%s): %s", reason, strerror(errno));
		}
	} else {
		write_str_file(TMP_DISPLAY_READY, "0\n");
		/* Turn off HBM first, then hide dim layer to match panel restore. */
		int rc = write_sysfs_val(SYSFS_FOD_UI_READY, "0");
		if (!enrolling)
			usleep(5000);
		send_light_char('0');
		if (!enrolling)
			set_fod_cpu_boost(false);
		if (rc == 0) {
			atomic_store(&g_hbm_on, false);
			atomic_store(&g_hbm_on_ts_ms, 0);
			log_msg("HBM OFF (%s)", reason);
		} else {
			log_msg("HBM OFF FAILED (%s): %s", reason, strerror(errno));
		}
	}
	pthread_mutex_unlock(&g_hbm_lock);
}

static int find_fts_event_device(char *out_path, size_t out_sz)
{
	DIR *dir = opendir("/sys/class/input");
	if (!dir)
		return -1;

	struct dirent *de;
	while ((de = readdir(dir)) != NULL) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;

		char name_path[128];
		snprintf(name_path, sizeof(name_path),
			 "/sys/class/input/%s/device/name", de->d_name);

		int fd = open(name_path, O_RDONLY);
		if (fd < 0)
			continue;

		char name[64] = {0};
		ssize_t n = read(fd, name, sizeof(name) - 1);
		close(fd);
		if (n <= 0)
			continue;

		while (n > 0 && (name[n - 1] == '\n' || name[n - 1] == '\r'))
			name[--n] = '\0';

		if (strcmp(name, "fts") == 0 || strstr(name, "fts") != NULL) {
			snprintf(out_path, out_sz, "/dev/input/%s", de->d_name);
			closedir(dir);
			return 0;
		}
	}

	closedir(dir);
	return -1;
}

static bool any_slot_in_fod(const struct mt_slot *slots, bool btn_info)
{
	if (btn_info)
		return true;

	for (int i = 0; i < MAX_SLOTS; i++) {
		if (slots[i].tracking_id < 0)
			continue;
		int dx = slots[i].x - FOD_CENTER_X;
		int dy = slots[i].y - FOD_CENTER_Y;
		if (dx * dx + dy * dy <= FOD_RADIUS_SQ)
			return true;
	}
	return false;
}

static void *hal_monitor_thread(void *arg)
{
	(void)arg;
	char line[512];

	while (g_running) {
		FILE *fp = popen(
			"logcat -T 1 -s "
			"\"[GF_HAL]:D\" "
			"\"FodBridge:I\" "
			"\"android.hardware.biometrics.fingerprint@2.1-service:D\" "
			"\"DisplayPowerController[display=0]:D\" "
			"2>/dev/null",
			"r");
		if (!fp) {
			sleep(1);
			continue;
		}

		while (g_running && fgets(line, sizeof(line), fp)) {
			if (strstr(line, "[GF_HAL]: authenticate") ||
			    strstr(line, "fingerprint_authenticate") ||
			    strstr(line, "fingerprint_enroll")) {
				bool is_enroll = strstr(line, "fingerprint_enroll") != NULL;
				if (is_enroll) {
					atomic_store(&g_enrolling, true);
					set_fod_cpu_boost(true);
				}
				if (!atomic_exchange(&g_fod_active, true))
					set_sf_disable_hwc(true);
				log_msg("FOD ACTIVE (%s)", is_enroll ? "enroll started" : "auth started");
				if (atomic_load(&g_in_fod) && !is_screen_off())
					set_hbm_state(true, "auth_while_held");
			} else if (strstr(line, "fingerprint_cancel") ||
				   strstr(line, "fingerprint_post_enroll")) {
				if (atomic_exchange(&g_enrolling, false))
					set_fod_cpu_boost(false);
				set_hbm_state(false, "fingerprint_cancel");
				if (atomic_exchange(&g_fod_active, false))
					set_sf_disable_hwc(false);
				log_msg("FOD IDLE (cancel/post_enroll)");
			} else if (strstr(line, "onAuthenticated")) {
				/* fid=0 means reject (stay active for retry); fid!=0 means unlocked */
				if (!strstr(line, "fid=0")) {
					set_hbm_state(false, "authenticated");
					if (atomic_exchange(&g_fod_active, false))
						set_sf_disable_hwc(false);
					log_msg("FOD IDLE (authenticated)");
				}
			} else if (strstr(line, "onEnrollResult") && strstr(line, "rem=0")) {
				if (atomic_exchange(&g_enrolling, false))
					set_fod_cpu_boost(false);
				set_hbm_state(false, "enroll_done");
				if (atomic_exchange(&g_fod_active, false))
					set_sf_disable_hwc(false);
				log_msg("FOD IDLE (enroll complete)");
			} else if (strstr(line, "EVENT_FINGER_UP")) {
				/* Ignore spurious HAL finger-up while a finger is still physically held on the FOD sensor
				 * (e.g. second finger touching/lifting outside the FOD area). */
				if (atomic_load(&g_hbm_on) && !atomic_load(&g_in_fod))
					set_hbm_state(false, "hal_finger_up");
			} else if (strstr(line, "DisplayPowerController[display=0]")) {
				if (strstr(line, "state = 4") ||
				    strstr(line, "dozeScreenState=DOZE_SUSPEND")) {
					if (atomic_exchange(&g_disp_state, DISP_DOZE_SUSPEND) != DISP_DOZE_SUSPEND) {
						log_msg("DISPLAY -> DOZE_SUSPEND");
						write_sysfs_val(SYSFS_AOD_KEEP_ON, "1");
					}
					clamp_doze_brightness();
				} else if (strstr(line, "state = 3") ||
					   strstr(line, "dozeScreenState=DOZE,")) {
					if (atomic_exchange(&g_disp_state, DISP_DOZE) != DISP_DOZE) {
						log_msg("DISPLAY -> DOZE");
						write_sysfs_val(SYSFS_AOD_KEEP_ON, "1");
					}
				} else if (strstr(line, "policy=OFF") ||
					   strstr(line, "state = 1")) {
					if (atomic_exchange(&g_disp_state, DISP_OFF) != DISP_OFF) {
						log_msg("DISPLAY -> OFF");
						write_sysfs_val(SYSFS_AOD_KEEP_ON, "0");
					}
				} else if (strstr(line, "policy=BRIGHT") ||
					   strstr(line, "policy=DIM") ||
					   strstr(line, "state = 2")) {
					if (atomic_exchange(&g_disp_state, DISP_ON) != DISP_ON) {
						log_msg("DISPLAY -> ON");
						write_sysfs_val(SYSFS_AOD_KEEP_ON, "0");
						usleep(60000);
						restore_on_brightness_if_clamped();
					}
				}
			}
		}

		pclose(fp);
		if (g_running)
			usleep(500000);
	}

	return NULL;
}

static void handle_signal(int sig)
{
	(void)sig;
	g_running = 0;
}

int main(void)
{
	signal(SIGTERM, handle_signal);
	signal(SIGINT, handle_signal);
	signal(SIGPIPE, SIG_IGN);

	g_log = fopen(LOG_FILE, "w");
	log_msg("umi-fod-bridge starting (center=%d,%d r=%d)",
		FOD_CENTER_X, FOD_CENTER_Y, FOD_RADIUS);

	/* Ensure FIFOs, uinput KEY_WAKEUP, xiaomi-touch FOD mode (10,1), and clean initial state */
	mkfifo(LIGHT_FIFO_PATH, 0666);
	chmod(LIGHT_FIFO_PATH, 0666);
	mkfifo(ACK_FIFO_PATH, 0666);
	chmod(ACK_FIFO_PATH, 0666);
	g_ack_fd = open(ACK_FIFO_PATH, O_RDWR | O_NONBLOCK);
	init_uinput_wakeup();
	send_xiaomi_touch_extcmd(10, 1);
	write_str_file(TMP_DISPLAY_READY, "0\n");
	chmod(TMP_DISPLAY_READY, 0666);
	write_sysfs_val(SYSFS_FOD_UI_READY, "0");

	char ev_path[64] = {0};
	for (int retry = 0; retry < 30 && g_running; retry++) {
		if (find_fts_event_device(ev_path, sizeof(ev_path)) == 0)
			break;
		sleep(1);
	}
	if (ev_path[0] == '\0') {
		log_msg("ERROR: could not find fts input device");
		return 1;
	}
	log_msg("using touch device: %s", ev_path);

	int ev_fd = open(ev_path, O_RDONLY | O_NONBLOCK);
	if (ev_fd < 0) {
		log_msg("ERROR: open(%s): %s", ev_path, strerror(errno));
		return 1;
	}

	pthread_t mon_tid;
	if (pthread_create(&mon_tid, NULL, hal_monitor_thread, NULL) != 0) {
		log_msg("ERROR: pthread_create failed");
		close(ev_fd);
		return 1;
	}

	struct mt_slot slots[MAX_SLOTS];
	for (int i = 0; i < MAX_SLOTS; i++) {
		slots[i].tracking_id = -1;
		slots[i].x = 0;
		slots[i].y = 0;
	}

	int cur_slot = 0;
	bool btn_info = false;
	bool in_fod = false;
	bool pending_wake_hbm = false;

	/* AOD Doze double-tap-to-wake state (respects /dev/xiaomi-touch cmd 14) */
	int prev_active = 0;
	bool tap_valid = false;
	int64_t tap_down_ms = 0;
	int tap_down_x = 0, tap_down_y = 0;
	int tap_last_x = 0, tap_last_y = 0;
	int64_t last_tap_up_ms = 0;
	int last_tap_x = 0, last_tap_y = 0;

	struct pollfd pfd = {
		.fd = ev_fd,
		.events = POLLIN,
	};

	while (g_running) {
		int timeout_ms = (in_fod && !atomic_load(&g_hbm_on)) ? 25 : 250;
		int rc = poll(&pfd, 1, timeout_ms);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		if (rc > 0 && (pfd.revents & POLLIN)) {
			struct input_event evs[64];
			ssize_t n = read(ev_fd, evs, sizeof(evs));
			if (n > 0) {
				int cnt = (int)(n / sizeof(struct input_event));
				for (int i = 0; i < cnt; i++) {
					struct input_event *e = &evs[i];
					if (e->type == EV_ABS) {
						switch (e->code) {
						case ABS_MT_SLOT:
							if (e->value >= 0 && e->value < MAX_SLOTS)
								cur_slot = e->value;
							break;
						case ABS_MT_TRACKING_ID:
							slots[cur_slot].tracking_id = e->value;
							break;
						case ABS_MT_POSITION_X:
							slots[cur_slot].x = e->value;
							break;
						case ABS_MT_POSITION_Y:
							slots[cur_slot].y = e->value;
							break;
						}
					} else if (e->type == EV_KEY) {
						if (e->code == BTN_INFO) {
							btn_info = (e->value != 0);
						} else if (e->code == BTN_TOUCH && e->value == 0) {
							for (int s = 0; s < MAX_SLOTS; s++)
								slots[s].tracking_id = -1;
							btn_info = false;
						}
					} else if (e->type == EV_SYN && e->code == SYN_REPORT) {
						int active = 0;
						int first_x = 0, first_y = 0;
						for (int s = 0; s < MAX_SLOTS; s++) {
							if (slots[s].tracking_id >= 0) {
								if (active == 0) {
									first_x = slots[s].x;
									first_y = slots[s].y;
								}
								active++;
							}
						}

						bool now_in_fod = any_slot_in_fod(slots, btn_info);
						if (now_in_fod && !in_fod) {
							in_fod = true;
							atomic_store(&g_in_fod, true);
							int st = atomic_load(&g_disp_state);
							if (atomic_load(&g_fod_active) && st == DISP_ON && !is_screen_off()) {
								pending_wake_hbm = false;
								set_hbm_state(true, "evdev_fod_down");
							} else if (atomic_load(&g_fod_active) &&
								   (st == DISP_DOZE || st == DISP_DOZE_SUSPEND)) {
								/* Native ColorOS AOD FOD: send KEY_F4 (134) so OplusBlackScreenGesture
								 * reads IOplusTouch single-tap and wakes OnScreenFingerprintIcon +
								 * active AOD scanout without KEY_WAKEUP! */
								pending_wake_hbm = false;
								send_aod_tap_f4();
								usleep(35000);
								set_hbm_state(true, "aod_fod_down");
							} else {
								/* Panel completely OFF: wake first */
								wakeup_screen();
								pending_wake_hbm = true;
							}
						} else if (!now_in_fod && in_fod) {
							in_fod = false;
							pending_wake_hbm = false;
							atomic_store(&g_in_fod, false);
							if (atomic_load(&g_hbm_on)) {
								set_hbm_state(false, "evdev_fod_up");
								if (atomic_load(&g_disp_state) == DISP_DOZE_SUSPEND)
									clamp_doze_brightness();
							}
						}

						/* AOD Doze DT2W: active touch while panel is in low-brightness Doze */
						if (active == 1 && prev_active == 0) {
							if (is_screen_off()) {
								tap_valid = true;
								tap_down_ms = now_ms();
								tap_down_x = first_x;
								tap_down_y = first_y;
								tap_last_x = first_x;
								tap_last_y = first_y;
							} else {
								tap_valid = false;
								last_tap_up_ms = 0;
							}
						} else if (active == 1 && tap_valid) {
							tap_last_x = first_x;
							tap_last_y = first_y;
						} else if (active > 1) {
							tap_valid = false;
						} else if (active == 0 && prev_active == 1 && tap_valid) {
							int64_t now = now_ms();
							int dx_move = tap_last_x - tap_down_x;
							int dy_move = tap_last_y - tap_down_y;
							tap_valid = false;
							if ((now - tap_down_ms) <= 300 &&
							    (dx_move * dx_move + dy_move * dy_move) <= 100 * 100) {
								int dx_prev = tap_last_x - last_tap_x;
								int dy_prev = tap_last_y - last_tap_y;
								if (last_tap_up_ms > 0 &&
								    (now - last_tap_up_ms) <= 450 &&
								    (dx_prev * dx_prev + dy_prev * dy_prev) <= 180 * 180 &&
								    is_screen_off() && is_dt2w_enabled()) {
									log_msg("AOD Doze double-tap (%d,%d) -> wakeup_screen()",
										tap_last_x, tap_last_y);
									wakeup_screen();
									last_tap_up_ms = 0;
								} else {
									/* Single tap on AOD wakes native OnScreenFingerprintIcon via KEY_F4 */
									if (atomic_load(&g_disp_state) == DISP_DOZE_SUSPEND)
										send_aod_tap_f4();
									last_tap_up_ms = now;
									last_tap_x = tap_last_x;
									last_tap_y = tap_last_y;
								}
							} else {
								last_tap_up_ms = 0;
							}
						}
						prev_active = active;
					}
				}
			}
		}

		/* If finger is still held on FOD after screen-off wakeup, wait for wake fade to settle then light up once */
		if (pending_wake_hbm && in_fod && !atomic_load(&g_hbm_on) &&
		    atomic_load(&g_fod_active) && !is_screen_off()) {
			pending_wake_hbm = false;
			wait_bl_settled();
			if (atomic_load(&g_in_fod) && atomic_load(&g_fod_active))
				set_hbm_state(true, "screen_wake_fod_held");
		}

		/* Track normal ON backlight & keep Panoramic AOD doze backlight dim */
		if (atomic_load(&g_disp_state) == DISP_ON && !atomic_load(&g_hbm_on)) {
			int br = read_bl_brightness();
			if (br >= 200)
				atomic_store(&g_saved_on_bl, br);
			else if (br == 110)
				restore_on_brightness_if_clamped();
		} else if (atomic_load(&g_disp_state) == DISP_DOZE_SUSPEND && !atomic_load(&g_hbm_on)) {
			clamp_doze_brightness();
		}

		/* Safety watchdog: never leave OLED stuck in HBM */
		if (atomic_load(&g_hbm_on)) {
			int64_t ts = atomic_load(&g_hbm_on_ts_ms);
			if (ts > 0 && now_ms() - ts > HBM_WATCHDOG_MS) {
				in_fod = false;
				set_hbm_state(false, "watchdog_timeout");
			}
		}
	}

	set_hbm_state(false, "exit");
	set_sf_disable_hwc(false);
	close(ev_fd);
	if (g_log)
		fclose(g_log);
	return 0;
}
