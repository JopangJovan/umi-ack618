// SPDX-License-Identifier: GPL-2.0-only
/*
 * umi-raise-wake — Hardware ADSP Raise-to-Wake bridge for Xiaomi Mi 10 (umi)
 * on ColorOS 17.
 *
 * ColorOS ScreenOffGestureService listens to android.sensor.tilt_detector (22)
 * expecting OPlus-specific tilt values, whereas umi's Xiaomi ADSP exposes the
 * low-power hardware wakeup sensor xiaomi.sensor.pickup (type 33171036).
 *
 * This daemon blocks in ALooper_pollOnce(-1) (0% CPU) waiting for ADSP
 * pickup Wakeup events, verifies the screen is off/AOD and ColorOS's
 * oplus_customize_gesture_wake_up_arouse setting is enabled, and emits
 * KEY_WAKEUP via uinput.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define SENSOR_TYPE_XIAOMI_PICKUP      33171036
#define SENSOR_TYPE_XIAOMI_SCREEN_DOWN 33171037
#define SENSOR_TYPE_XIAOMI_NONUI       33171027
#define SENSOR_TYPE_XIAOMI_SAR_ALGO    33171028
#define SENSOR_TYPE_XIAOMI_AOD         33171029
#define SENSOR_TYPE_XIAOMI_BACK_LUX    33171055
#define SENSOR_TYPE_LIGHT              5
#define SENSOR_TYPE_GYROSCOPE     4
#define SENSOR_TYPE_LINEAR_ACCEL  10
#define IMU_SOCK_PATH       "/data/local/tmp/antidizzy_imu.sock"
#define PROX_SOCK_PATH      "/data/local/tmp/antidizzy_prox.sock"
#define SYSFS_BL_POWER      "/sys/class/backlight/panel0-backlight/bl_power"
#define SYSFS_BL_BRIGHTNESS "/sys/class/backlight/panel0-backlight/brightness"
#define LOG_FILE            "/data/local/tmp/umi-raise-wake.log"

/* Minimal Android NDK sensor/looper ABI (arm64) */
typedef struct ASensorManager ASensorManager;
typedef struct ASensor ASensor;
typedef struct ASensorEventQueue ASensorEventQueue;
typedef struct ALooper ALooper;
typedef const ASensor *ASensorRef;
typedef const ASensorRef *ASensorList;

typedef struct ASensorEvent {
	int32_t version;
	int32_t sensor;
	int32_t type;
	int32_t reserved0;
	int64_t timestamp;
	union {
		float data[16];
		int64_t u64[8];
	};
	uint32_t flags;
	int32_t reserved1[3];
} ASensorEvent;

typedef ASensorManager *(*fn_getInstanceForPackage)(const char *);
typedef ASensorManager *(*fn_getInstance)(void);
typedef int (*fn_getSensorList)(ASensorManager *, ASensorList *);
typedef int (*fn_getType)(const ASensor *);
typedef const char *(*fn_getName)(const ASensor *);
typedef bool (*fn_isWakeUpSensor)(const ASensor *);
typedef ASensorEventQueue *(*fn_createEventQueue)(ASensorManager *, ALooper *, int, void *, void *);
typedef int (*fn_enableSensor)(ASensorEventQueue *, const ASensor *);
typedef int (*fn_disableSensor)(ASensorEventQueue *, const ASensor *);
typedef int (*fn_setEventRate)(ASensorEventQueue *, const ASensor *, int32_t);
typedef const ASensor *(*fn_getDefaultSensor)(ASensorManager *, int);
typedef ssize_t (*fn_getEvents)(ASensorEventQueue *, ASensorEvent *, size_t);
typedef ALooper *(*fn_looperPrepare)(int);
typedef int (*fn_looperPollOnce)(int, int *, int *, void **);

struct imu_packet {
	float ax;
	float ay;
	float az;
	float gx;
	float gy;
	float gz;
};

struct imu_feeder_ctx {
	ASensorManager *mgr;
	fn_getSensorList getList;
	fn_getType getType;
	fn_isWakeUpSensor isWakeUp;
	fn_getDefaultSensor getDefault;
	fn_createEventQueue createQ;
	fn_enableSensor enableS;
	fn_disableSensor disableS;
	fn_setEventRate setRate;
	fn_getEvents getEvents;
	fn_looperPrepare looperPrep;
	fn_looperPollOnce looperPoll;
};

static volatile sig_atomic_t g_running = 1;
static void log_msg(const char *fmt, ...);

static void *antidizzy_imu_thread(void *arg)
{
	struct imu_feeder_ctx *ctx = (struct imu_feeder_ctx *)arg;
	const ASensor *linacc = ctx->getDefault ? ctx->getDefault(ctx->mgr, SENSOR_TYPE_LINEAR_ACCEL) : NULL;
	const ASensor *gyro = ctx->getDefault ? ctx->getDefault(ctx->mgr, SENSOR_TYPE_GYROSCOPE) : NULL;

	if (!linacc && !gyro) {
		log_msg("antidizzy: neither linear_accel nor gyro found");
		return NULL;
	}

	unlink(IMU_SOCK_PATH);
	int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (srv < 0)
		return NULL;

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, IMU_SOCK_PATH, sizeof(addr.sun_path) - 1);
	if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(srv, 2) < 0) {
		close(srv);
		return NULL;
	}
	chmod(IMU_SOCK_PATH, 0666);
	log_msg("antidizzy IMU socket ready (%s, linacc=%d gyro=%d)",
		IMU_SOCK_PATH, linacc ? 1 : 0, gyro ? 1 : 0);

	ALooper *looper = ctx->looperPrep(1);
	ASensorEventQueue *q = ctx->createQ(ctx->mgr, looper, 2, NULL, NULL);
	if (!q) {
		close(srv);
		return NULL;
	}

	while (g_running) {
		int cli = accept(srv, NULL, NULL);
		if (cli < 0) {
			usleep(100000);
			continue;
		}
		log_msg("antidizzy client connected -> enabling IMU @ 50Hz");
		if (linacc) {
			ctx->enableS(q, linacc);
			if (ctx->setRate)
				ctx->setRate(q, linacc, 20000);
		}
		if (gyro) {
			ctx->enableS(q, gyro);
			if (ctx->setRate)
				ctx->setRate(q, gyro, 20000);
		}

		struct imu_packet pkt;
		memset(&pkt, 0, sizeof(pkt));
		while (g_running) {
			int ident = ctx->looperPoll(100, NULL, NULL, NULL);
			if (ident == 2) {
				ASensorEvent ev[16];
				ssize_t n;
				bool dirty = false;
				while ((n = ctx->getEvents(q, ev, 16)) > 0) {
					for (ssize_t i = 0; i < n; i++) {
						if (ev[i].type == SENSOR_TYPE_LINEAR_ACCEL) {
							pkt.ax = ev[i].data[0];
							pkt.ay = ev[i].data[1];
							pkt.az = ev[i].data[2];
							dirty = true;
						} else if (ev[i].type == SENSOR_TYPE_GYROSCOPE) {
							pkt.gx = ev[i].data[0];
							pkt.gy = ev[i].data[1];
							pkt.gz = ev[i].data[2];
							dirty = true;
						}
					}
				}
				if (dirty) {
					ssize_t w = send(cli, &pkt, sizeof(pkt), MSG_NOSIGNAL);
					if (w != (ssize_t)sizeof(pkt))
						break;
				}
			} else {
				/* Check if client disconnected while idle */
				struct pollfd p = { .fd = cli, .events = POLLIN | POLLHUP | POLLERR };
				if (poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)))
					break;
			}
		}

		if (linacc && ctx->disableS)
			ctx->disableS(q, linacc);
		if (gyro && ctx->disableS)
			ctx->disableS(q, gyro);
		close(cli);
		log_msg("antidizzy client disconnected -> IMU disabled");
	}

	close(srv);
	unlink(IMU_SOCK_PATH);
	return NULL;
}

static const ASensor *find_sensor_by_type(struct imu_feeder_ctx *ctx, int type, bool prefer_wakeup)
{
	ASensorList list = NULL;
	int count = ctx->getList ? ctx->getList(ctx->mgr, &list) : 0;
	const ASensor *found = NULL;
	for (int i = 0; i < count; i++) {
		if (ctx->getType(list[i]) == type) {
			bool wk = ctx->isWakeUp ? ctx->isWakeUp(list[i]) : false;
			if (wk == prefer_wakeup)
				return list[i];
			if (!found)
				found = list[i];
		}
	}
	return found;
}

/*
 * On-demand proximity bridge for ColorOS 17 AOD cover, calling, and pocket mistouch.
 * Xiaomi Mi 10 (umi) has no IR proximity hardware (stock uses Elliptic ultrasonic).
 * Fuse:
 *   1. Xiaomi hardware NonUi (33171027) -> pocket/covered
 *   2. Xiaomi hardware screen_down (33171037) -> face-down (even in pitch dark)
 *   3. Front light (tcs3701, 5) vs Back light (tcs3408, 33171055):
 *      - Only trigger light_near when front_lux <= 0.5 AND (back_lux >= 2.0 OR
 *        front_lux was recently >= 3.0 before dropping), so a dark room where
 *        both front & back are 0 lux NEVER falsely triggers NEAR!
 */
static void *prox_feeder_thread(void *arg)
{
	struct imu_feeder_ctx *ctx = (struct imu_feeder_ctx *)arg;
	const ASensor *nonui = find_sensor_by_type(ctx, SENSOR_TYPE_XIAOMI_NONUI, true);
	const ASensor *scrdn = find_sensor_by_type(ctx, SENSOR_TYPE_XIAOMI_SCREEN_DOWN, true);
	const ASensor *sar   = find_sensor_by_type(ctx, SENSOR_TYPE_XIAOMI_SAR_ALGO, true);
	const ASensor *light = find_sensor_by_type(ctx, SENSOR_TYPE_LIGHT, true);
	const ASensor *blux  = find_sensor_by_type(ctx, SENSOR_TYPE_XIAOMI_BACK_LUX, false);

	if (!nonui && !scrdn && !sar && !light) {
		log_msg("prox: no nonui/screen_down/sar/light sensors found");
		return NULL;
	}

	unlink(PROX_SOCK_PATH);
	int srv = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (srv < 0)
		return NULL;

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, PROX_SOCK_PATH, sizeof(addr.sun_path) - 1);
	if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(srv, 2) < 0) {
		close(srv);
		return NULL;
	}
	chmod(PROX_SOCK_PATH, 0666);
	log_msg("prox socket ready (%s, nonui=%d scrdn=%d sar=%d light=%d blux=%d)",
		PROX_SOCK_PATH, nonui ? 1 : 0, scrdn ? 1 : 0, sar ? 1 : 0, light ? 1 : 0, blux ? 1 : 0);

	ALooper *looper = ctx->looperPrep(1);
	ASensorEventQueue *q = ctx->createQ(ctx->mgr, looper, 3, NULL, NULL);
	if (!q) {
		close(srv);
		return NULL;
	}

	while (g_running) {
		int cli = accept(srv, NULL, NULL);
		if (cli < 0) {
			usleep(100000);
			continue;
		}
		log_msg("prox client connected -> enabling NonUi/ScreenDown/SAR/Light/BackLux");
		if (nonui)
			ctx->enableS(q, nonui);
		if (scrdn)
			ctx->enableS(q, scrdn);
		if (sar)
			ctx->enableS(q, sar);
		if (light) {
			ctx->enableS(q, light);
			if (ctx->setRate)
				ctx->setRate(q, light, 500000);
		}
		if (blux) {
			ctx->enableS(q, blux);
			if (ctx->setRate)
				ctx->setRate(q, blux, 500000);
		}

		bool cur_near = false;
		bool nonui_near = false;
		bool scrdn_near = false;
		bool sar_near = false;
		bool light_near = false;
		float front_lux = -1.0f;
		float back_lux = 0.0f;
		bool saw_lit_front = false;
		float init_far = 5.0f;
		(void)send(cli, &init_far, sizeof(init_far), MSG_NOSIGNAL);

		while (g_running) {
			int ident = ctx->looperPoll(2000, NULL, NULL, NULL);
			if (ident == -4) { /* ALOOPER_POLL_ERROR */
				g_running = 0;
				break;
			}
			if (ident == 3) {
				ASensorEvent ev[16];
				ssize_t n;
				int got = 0;
				while ((n = ctx->getEvents(q, ev, 16)) > 0) {
					got += (int)n;
					for (ssize_t i = 0; i < n; i++) {
						float v0 = ev[i].data[0];
						if (ev[i].type == SENSOR_TYPE_XIAOMI_NONUI) {
							nonui_near = (v0 >= 1.0f);
						} else if (ev[i].type == SENSOR_TYPE_XIAOMI_SCREEN_DOWN) {
							/* Xiaomi screen_down reports data[0]=1 always, data[1]=2 face-down / 1 face-up */
							scrdn_near = (ev[i].data[1] >= 1.5f);
						} else if (ev[i].type == SENSOR_TYPE_XIAOMI_SAR_ALGO) {
							sar_near = (v0 >= 1.0f);
						} else if (ev[i].type == SENSOR_TYPE_XIAOMI_BACK_LUX) {
							back_lux = v0;
							if (front_lux >= 0.0f && front_lux <= 0.5f && back_lux >= 2.0f)
								light_near = true;
							else if (back_lux < 1.0f && !saw_lit_front)
								light_near = false;
						} else if (ev[i].type == SENSOR_TYPE_LIGHT) {
							front_lux = v0;
							if (v0 >= 3.0f) {
								saw_lit_front = true;
								light_near = false;
							} else if (v0 >= 2.0f) {
								light_near = false;
							} else if (v0 <= 0.5f && (back_lux >= 2.0f || saw_lit_front)) {
								light_near = true;
							}
						}
						bool dark_front = (front_lux >= 0.0f && front_lux <= 0.5f);
						bool next_near = (nonui_near || scrdn_near || light_near || (sar_near && dark_front));
						if (next_near != cur_near) {
							cur_near = next_near;
							float dist = cur_near ? 0.0f : 5.0f;
							log_msg("prox -> %s (nonui=%d scrdn=%d sar=%d light=%d fl=%.1f bl=%.1f)",
								cur_near ? "NEAR(0)" : "FAR(5)",
								nonui_near ? 1 : 0, scrdn_near ? 1 : 0,
								sar_near ? 1 : 0, light_near ? 1 : 0, front_lux, back_lux);
							if (send(cli, &dist, sizeof(dist), MSG_NOSIGNAL) != (ssize_t)sizeof(dist))
								goto disconnected;
						}
					}
				}
				if (n < 0 || got == 0) {
					usleep(50000);
					if (n < 0) {
						g_running = 0;
						break;
					}
				}
			} else {
				struct pollfd p = { .fd = cli, .events = POLLIN | POLLHUP | POLLERR };
				if (poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)))
					break;
			}
		}
disconnected:
		if (nonui && ctx->disableS)
			ctx->disableS(q, nonui);
		if (scrdn && ctx->disableS)
			ctx->disableS(q, scrdn);
		if (sar && ctx->disableS)
			ctx->disableS(q, sar);
		if (light && ctx->disableS)
			ctx->disableS(q, light);
		if (blux && ctx->disableS)
			ctx->disableS(q, blux);
		close(cli);
		log_msg("prox client disconnected -> sensors disabled");
	}

	close(srv);
	unlink(PROX_SOCK_PATH);
	return NULL;
}

static int g_uinput_fd = -1;
static FILE *g_log = NULL;

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void log_msg(const char *fmt, ...)
{
	if (!g_log)
		return;
	va_list ap;
	fprintf(g_log, "[%lld.%03lld] ", (long long)(now_ms() / 1000),
		(long long)(now_ms() % 1000));
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fprintf(g_log, "\n");
	fflush(g_log);
}

static int parse_int(const char *s)
{
	int v = 0;
	while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')
		s++;
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		s++;
	}
	return v;
}

static bool is_screen_off(void)
{
	char buf[32] = {0};
	int fd = open(SYSFS_BL_POWER, O_RDONLY);
	if (fd >= 0) {
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0 && parse_int(buf) != 0)
			return true;
	}
	fd = open(SYSFS_BL_BRIGHTNESS, O_RDONLY);
	if (fd >= 0) {
		memset(buf, 0, sizeof(buf));
		ssize_t n = read(fd, buf, sizeof(buf) - 1);
		close(fd);
		if (n > 0 && parse_int(buf) < 200)
			return true;
	}
	return false;
}

static bool is_raise_to_wake_enabled(void)
{
	FILE *fp = popen("settings get secure oplus_customize_gesture_wake_up_arouse 2>/dev/null", "r");
	if (!fp)
		return true;
	char buf[32] = {0};
	bool en = false;
	if (fgets(buf, sizeof(buf), fp))
		en = (parse_int(buf) != 0);
	pclose(fp);
	return en;
}

static void init_uinput_wakeup(void)
{
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) {
		log_msg("uinput open failed");
		return;
	}
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	ioctl(fd, UI_SET_KEYBIT, KEY_WAKEUP);

	struct uinput_setup usetup;
	memset(&usetup, 0, sizeof(usetup));
	usetup.id.bustype = BUS_VIRTUAL;
	usetup.id.vendor = 0x18d1;
	usetup.id.product = 0xf0d2;
	snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "umi-raise-wake");

	if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
		log_msg("uinput create failed");
		close(fd);
		return;
	}
	g_uinput_fd = fd;
	log_msg("uinput KEY_WAKEUP ready");
}

static void wakeup_screen(void)
{
	static int64_t last_wake_ms = 0;
	int64_t now = now_ms();
	if (now - last_wake_ms < 800)
		return;
	last_wake_ms = now;

	if (g_uinput_fd >= 0) {
		struct input_event ev[4];
		memset(ev, 0, sizeof(ev));
		ev[0].type = EV_KEY; ev[0].code = KEY_WAKEUP; ev[0].value = 1;
		ev[1].type = EV_SYN; ev[1].code = SYN_REPORT; ev[1].value = 0;
		ev[2].type = EV_KEY; ev[2].code = KEY_WAKEUP; ev[2].value = 0;
		ev[3].type = EV_SYN; ev[3].code = SYN_REPORT; ev[3].value = 0;
		ssize_t n = write(g_uinput_fd, ev, sizeof(ev));
		log_msg("pickup -> uinput KEY_WAKEUP (bytes=%zd)", n);
	}
}

static void handle_sig(int s)
{
	(void)s;
	g_running = 0;
}

static int run_daemon(void)
{
	signal(SIGTERM, handle_sig);
	signal(SIGINT, handle_sig);
	signal(SIGPIPE, SIG_IGN);

	g_log = fopen(LOG_FILE, "w");
	log_msg("umi-raise-wake starting");
	init_uinput_wakeup();

	void *lib = dlopen("/system/lib64/libandroid.so", RTLD_NOW);
	if (!lib) {
		log_msg("dlopen libandroid.so failed: %s", dlerror());
		return 1;
	}

	fn_getInstanceForPackage getMgrPkg = dlsym(lib, "ASensorManager_getInstanceForPackage");
	fn_getInstance getMgr = dlsym(lib, "ASensorManager_getInstance");
	fn_getSensorList getList = dlsym(lib, "ASensorManager_getSensorList");
	fn_getType getType = dlsym(lib, "ASensor_getType");
	fn_getName getName = dlsym(lib, "ASensor_getName");
	fn_isWakeUpSensor isWakeUp = dlsym(lib, "ASensor_isWakeUpSensor");
	fn_createEventQueue createQ = dlsym(lib, "ASensorManager_createEventQueue");
	fn_enableSensor enableS = dlsym(lib, "ASensorEventQueue_enableSensor");
	fn_disableSensor disableS = dlsym(lib, "ASensorEventQueue_disableSensor");
	fn_setEventRate setRate = dlsym(lib, "ASensorEventQueue_setEventRate");
	fn_getDefaultSensor getDefault = dlsym(lib, "ASensorManager_getDefaultSensor");
	fn_getEvents getEvents = dlsym(lib, "ASensorEventQueue_getEvents");
	fn_looperPrepare looperPrep = dlsym(lib, "ALooper_prepare");
	fn_looperPollOnce looperPoll = dlsym(lib, "ALooper_pollOnce");

	if (!getList || !getType || !createQ || !enableS || !getEvents || !looperPrep || !looperPoll) {
		log_msg("missing ASensorManager symbols");
		return 1;
	}

	ASensorManager *mgr = getMgrPkg ? getMgrPkg("com.oplus.gesture") : getMgr();
	if (!mgr) {
		log_msg("ASensorManager_getInstance returned NULL");
		return 1;
	}

	ASensorList list = NULL;
	int count = getList(mgr, &list);
	const ASensor *pickup = NULL;
	for (int i = 0; i < count; i++) {
		int t = getType(list[i]);
		if (t == SENSOR_TYPE_XIAOMI_PICKUP) {
			bool wk = isWakeUp ? isWakeUp(list[i]) : false;
			log_msg("found pickup sensor: %s (type=%d wakeup=%d)",
				getName ? getName(list[i]) : "?", t, wk ? 1 : 0);
			if (wk || !pickup)
				pickup = list[i];
		}
	}

	if (!pickup) {
		log_msg("ERROR: xiaomi.sensor.pickup (33171036) not found (total=%d)", count);
		return 1;
	}

	ALooper *looper = looperPrep(1 /* ALOOPER_PREPARE_ALLOW_NON_CALLBACKS */);
	ASensorEventQueue *q = createQ(mgr, looper, 1, NULL, NULL);
	if (!q) {
		log_msg("ERROR: createEventQueue failed");
		return 1;
	}

	int rc = enableS(q, pickup);
	log_msg("enabled pickup Wakeup sensor: rc=%d", rc);
	if (rc < 0)
		return 1;

	static struct imu_feeder_ctx imu_ctx;
	imu_ctx.mgr = mgr;
	imu_ctx.getList = getList;
	imu_ctx.getType = getType;
	imu_ctx.isWakeUp = isWakeUp;
	imu_ctx.getDefault = getDefault;
	imu_ctx.createQ = createQ;
	imu_ctx.enableS = enableS;
	imu_ctx.disableS = disableS;
	imu_ctx.setRate = setRate;
	imu_ctx.getEvents = getEvents;
	imu_ctx.looperPrep = looperPrep;
	imu_ctx.looperPoll = looperPoll;
	pthread_t imu_tid, prox_tid;
	if (pthread_create(&imu_tid, NULL, antidizzy_imu_thread, &imu_ctx) == 0)
		pthread_detach(imu_tid);
	if (pthread_create(&prox_tid, NULL, prox_feeder_thread, &imu_ctx) == 0)
		pthread_detach(prox_tid);

	while (g_running) {
		int ident = looperPoll(-1, NULL, NULL, NULL);
		if (ident == -4) { /* ALOOPER_POLL_ERROR */
			log_msg("main looper error -> exiting for clean restart");
			break;
		}
		if (ident == 1) {
			ASensorEvent ev[8];
			ssize_t n;
			int got = 0;
			while ((n = getEvents(q, ev, 8)) > 0) {
				got += (int)n;
				for (ssize_t i = 0; i < n; i++) {
					log_msg("pickup event: type=%d val0=%.2f val1=%.2f screen_off=%d",
						ev[i].type, ev[i].data[0], ev[i].data[1],
						is_screen_off() ? 1 : 0);
					if (ev[i].data[0] == 1.0f && is_screen_off() && is_raise_to_wake_enabled())
						wakeup_screen();
				}
			}
			if (n < 0 || got == 0) {
				log_msg("sensorservice disconnected (n=%zd) -> exiting for restart", n);
				break;
			}
		}
	}

	if (disableS)
		disableS(q, pickup);
	if (g_uinput_fd >= 0)
		close(g_uinput_fd);
	if (g_log)
		fclose(g_log);
	return 0;
}

void _start(void)
{
	exit(run_daemon());
}
