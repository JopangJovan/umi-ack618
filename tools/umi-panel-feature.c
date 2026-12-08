// SPDX-License-Identifier: GPL-2.0-only
/*
 * umi-panel-feature — Lightweight AIDL bridge for:
 *   1. vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature/default
 *      - 0xd9 (217): Panoramic AOD + All-Day Panoramic AOD (0x0c)
 *      - 0xd3 (211): UDFPS type 0x410 (Local HBM / no OnScreenFingerprintDimLayer)
 *      - 0xb3 (179): Color calibration support (1)
 *      - 0x16 (22), 7, 20, 28, 192, 195, 213: AOD/HBM feature acks
 *   2. vendor.oplus.hardware.touch.IOplusTouch/default
 *      - Node 2 (TOUCH_NODE_COORDINATE): reports single-tap gesture coords
 *        so KEYCODE_F4 (134) wakes ColorOS's native OnScreenFingerprintIcon on AOD.
 *   3. vendor.oplus.hardware.urcc.IUrcc/default
 *      - Handles ColorOS 17 UAH / HyperBoost / App-Launch / Touch / GameBoost
 *        resource requests and applies bounded SM8250 CPU/GPU/uclamp boosts
 *        (auto-releasing after 600ms or on release, skipped when screen is off).
 *
 * Reference: MiOplusFingerprint-rs (hoshikv).
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/lirc.h>
#include <time.h>
#include <unistd.h>

#define PANEL_SERVICE_NAME "vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature/default"
#define PANEL_DESCRIPTOR   "vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature"
#define PANEL_IFACE_HASH   "86d5512f98a34fe15c70d7bb459d3f7e853bcde3"
#define PANEL_IFACE_VER    1

#define TOUCH_SERVICE_NAME "vendor.oplus.hardware.touch.IOplusTouch/default"
#define TOUCH_DESCRIPTOR   "vendor.oplus.hardware.touch.IOplusTouch"
#define TOUCH_IFACE_HASH   "ef41c5fab372bb5ad6a417f606845c87cf0e9b17"
#define TOUCH_IFACE_VER    2

#define URCC_SERVICE_NAME  "vendor.oplus.hardware.urcc.IUrcc/default"
#define URCC_DESCRIPTOR    "vendor.oplus.hardware.urcc.IUrcc"
#define URCC_IFACE_HASH    "cae43655eaf0af39cbb6d273c5e2206eebe33a10"
#define URCC_IFACE_VER     1

#define IR_SERVICE_NAME    "android.hardware.ir.IConsumerIr/default"
#define IR_DESCRIPTOR      "android.hardware.ir.IConsumerIr"
#define IR_IFACE_HASH      "3e04aed366e96850c6164287eaf78a8e4ab071b0"
#define IR_IFACE_VER       1
#define IR_TX_GET_CARRIER_FREQS 1
#define IR_TX_TRANSMIT          2
#define IR_LIRC_DEV        "/dev/lirc0"

#define URCC_TX_INIT                      1
#define URCC_TX_RES_CTL_REQUEST           2
#define URCC_TX_RES_CTL_RELEASE           3
#define URCC_TX_RES_STATE_REQUEST         4
#define URCC_TX_RES_LISTENING_REG         5
#define URCC_TX_RES_LISTENING_UNREG       6
#define URCC_TX_PROPERTY_GET              7
#define URCC_TX_PROPERTY_SET              8
#define URCC_TX_THERMAL_LISTENING_REG     9
#define URCC_TX_THERMAL_LISTENING_UNREG  10
#define URCC_TX_UAH_NOTIFY_EXT           11
#define URCC_TX_SET_RELATED_SYS_INFO     12
#define URCC_TX_RULE_CTL                 13
#define URCC_TX_UAH_RES_CTL_BYPASS       14

#define URCC_BOOST_DURATION_MS           600

#define TX_GET_FEATURE_VALUE 1
#define TX_SET_FEATURE_VALUE 2
#define TX_GET_PANEL_INFO    3

#define TOUCH_TX_INITIALIZE            1
#define TOUCH_TX_IS_NODE_SUPPORT       2
#define TOUCH_TX_READ_NODE_FILE        3
#define TOUCH_TX_WRITE_NODE_FILE       4
#define TOUCH_TX_WRITE_BT_INFO         5
#define TOUCH_TX_WRITE_NODE_FILE_ONEWAY 6
#define TOUCH_TX_NOTIFY_CLIENT         7
#define TOUCH_TX_REGISTER_CALLBACK     8
#define TOUCH_TX_UNREGISTER_CALLBACK   9

#define TOUCH_NODE_COORDINATE 2
#define TOUCH_SINGLE_TAP_COORDS "16,500:500,500:500,500:500,500:500,500:500,500:500,0"

#define TX_GET_IFACE_HASH    0x00fffffe
#define TX_GET_IFACE_VERSION 0x00ffffff

#define FEATURE_AOD_LIGHT         7
#define FEATURE_AOD_STATE_QUERY   20
#define FEATURE_HBM_CONTROL       22   /* 0x16 */
#define FEATURE_AOD_COMPAT        28
#define FEATURE_COLOR_CALIBRATION 179  /* 0xb3 */
#define FEATURE_AOD_AREA          192
#define FEATURE_DOZE_STATE        195
#define FEATURE_UDFPS_TYPE        211  /* 0xd3 */
#define FEATURE_FAKE_AOD          213
#define FEATURE_PANORAMIC_AOD     217  /* 0xd9 */

#define UDFPS_TYPE_VALUE          0x410
/*
 * Bit 0 (0x1): !gotoDozeWithOff -> keep 0 so panel properly enters sleep/doze
 * Bit 1 (0x2): smoothTransition -> keep 0 (requires OPlus LTPO smooth-doze ramp)
 * Bit 2 (0x4): panoramic AOD
 * Bit 3 (0x8): panoramic AOD all-day
 */
#define PANORAMIC_AOD_MASK        0x0c

#define LOG_FILE "/data/local/tmp/umi-panel-feature.log"

typedef int32_t binder_status_t;
typedef uint32_t transaction_code_t;
typedef struct AIBinder AIBinder;
typedef struct AIBinder_Class AIBinder_Class;
typedef struct AParcel AParcel;

typedef void *(*AIBinder_Class_onCreate)(void *args);
typedef void (*AIBinder_Class_onDestroy)(void *userData);
typedef binder_status_t (*AIBinder_Class_onTransact)(
	AIBinder *binder, transaction_code_t code,
	const AParcel *in, AParcel *out);

typedef AIBinder_Class *(*fn_Class_define)(const char *descriptor,
	AIBinder_Class_onCreate onCreate,
	AIBinder_Class_onDestroy onDestroy,
	AIBinder_Class_onTransact onTransact);
typedef AIBinder *(*fn_new)(const AIBinder_Class *clazz, void *args);
typedef void (*fn_markVintfStability)(AIBinder *binder);
typedef binder_status_t (*fn_addService)(AIBinder *binder, const char *instance);
typedef void (*fn_startThreadPool)(void);
typedef void (*fn_joinThreadPool)(void);
typedef binder_status_t (*fn_readInt32)(const AParcel *p, int32_t *v);
typedef binder_status_t (*fn_writeInt32)(AParcel *p, int32_t v);
typedef binder_status_t (*fn_writeInt32Array)(AParcel *p, const int32_t *arr, int32_t len);
typedef binder_status_t (*fn_writeString)(AParcel *p, const char *str, int32_t len);

static fn_readInt32       p_readInt32;
static fn_writeInt32      p_writeInt32;
static fn_writeInt32Array p_writeInt32Array;
static fn_writeString     p_writeString;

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
	int64_t ms = now_ms();
	fprintf(g_log, "[%lld.%03lld] ", (long long)(ms / 1000), (long long)(ms % 1000));
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fprintf(g_log, "\n");
	fflush(g_log);
}

static void *on_create(void *args)
{
	return args;
}

static void on_destroy(void *userData)
{
	(void)userData;
}

static binder_status_t panel_on_transact(AIBinder *binder, transaction_code_t code,
					 const AParcel *in, AParcel *out)
{
	(void)binder;

	switch (code) {
	case TX_GET_FEATURE_VALUE: {
		int32_t feature_id = 0;
		int32_t out_len = 0;
		p_readInt32(in, &feature_id);
		p_readInt32(in, &out_len);
		if (out_len < 0)
			out_len = 0;
		if (out_len > 32)
			out_len = 32;

		int32_t buf[32];
		memset(buf, 0, sizeof(buf));
		int32_t rc = 0;

		switch (feature_id) {
		case FEATURE_UDFPS_TYPE:
			if (out_len < 1)
				out_len = 1;
			buf[0] = UDFPS_TYPE_VALUE;
			break;
		case FEATURE_COLOR_CALIBRATION:
			if (out_len >= 1)
				buf[0] = 1;
			else
				rc = -1;
			break;
		case FEATURE_PANORAMIC_AOD:
			if (out_len < 1)
				out_len = 1;
			buf[0] = PANORAMIC_AOD_MASK;
			break;
		case FEATURE_AOD_STATE_QUERY:
			if (out_len < 1)
				out_len = 1;
			break;
		default:
			rc = -1;
			break;
		}

		log_msg("panel get(id=0x%x/%d, len=%d) -> rc=%d val0=0x%x",
			feature_id, feature_id, out_len, rc, out_len > 0 ? buf[0] : 0);

		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, rc);
		p_writeInt32Array(out, buf, out_len);
		return 0;
	}
	case TX_SET_FEATURE_VALUE: {
		int32_t feature_id = 0;
		int32_t arr_len = 0;
		int32_t val0 = -1;
		p_readInt32(in, &feature_id);
		p_readInt32(in, &arr_len);
		if (arr_len >= 1)
			p_readInt32(in, &val0);

		int32_t rc = -1;
		switch (feature_id) {
		case FEATURE_HBM_CONTROL:
		case FEATURE_AOD_COMPAT:
		case FEATURE_PANORAMIC_AOD:
		case FEATURE_AOD_LIGHT:
		case FEATURE_DOZE_STATE:
		case FEATURE_AOD_AREA:
		case FEATURE_FAKE_AOD:
			rc = 0;
			break;
		default:
			rc = -1;
			break;
		}

		log_msg("panel set(id=0x%x/%d, val=%d) -> rc=%d", feature_id, feature_id, val0, rc);
		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, rc);
		return 0;
	}
	case TX_GET_PANEL_INFO: {
		int32_t feature_id = 0;
		int32_t out_len = 0;
		p_readInt32(in, &feature_id);
		p_readInt32(in, &out_len);
		if (out_len < 0)
			out_len = 0;
		if (out_len > 16)
			out_len = 16;
		log_msg("panel getInfo(id=0x%x/%d, len=%d) -> rc=-1", feature_id, feature_id, out_len);
		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, -1); /* unsupported, no exception */
		p_writeInt32(out, out_len);
		for (int32_t i = 0; i < out_len; i++)
			p_writeString(out, "", 0);
		return 0;
	}
	case TX_GET_IFACE_VERSION:
		p_writeInt32(out, 0);
		p_writeInt32(out, PANEL_IFACE_VER);
		return 0;
	case TX_GET_IFACE_HASH:
		p_writeInt32(out, 0);
		p_writeString(out, PANEL_IFACE_HASH, (int32_t)strlen(PANEL_IFACE_HASH));
		return 0;
	default:
		return -74; /* STATUS_UNKNOWN_TRANSACTION (-EBADMSG) */
	}
}

static binder_status_t touch_on_transact(AIBinder *binder, transaction_code_t code,
					 const AParcel *in, AParcel *out)
{
	(void)binder;

	switch (code) {
	case TOUCH_TX_INITIALIZE:
	case TOUCH_TX_WRITE_NODE_FILE:
	case TOUCH_TX_WRITE_BT_INFO:
	case TOUCH_TX_NOTIFY_CLIENT:
	case TOUCH_TX_REGISTER_CALLBACK:
	case TOUCH_TX_UNREGISTER_CALLBACK:
		p_writeInt32(out, 0);
		p_writeInt32(out, 0);
		return 0;
	case TOUCH_TX_WRITE_NODE_FILE_ONEWAY:
		return 0;
	case TOUCH_TX_IS_NODE_SUPPORT: {
		int32_t dev_id = 0, node_flag = 0;
		p_readInt32(in, &dev_id);
		p_readInt32(in, &node_flag);
		int32_t supported = (node_flag == TOUCH_NODE_COORDINATE) ? 1 : 0;
		log_msg("touch isNodeSupport(dev=%d, node=%d) -> %d", dev_id, node_flag, supported);
		p_writeInt32(out, 0);
		p_writeInt32(out, supported);
		return 0;
	}
	case TOUCH_TX_READ_NODE_FILE: {
		int32_t dev_id = 0, node_flag = 0;
		p_readInt32(in, &dev_id);
		p_readInt32(in, &node_flag);
		const char *val = (node_flag == TOUCH_NODE_COORDINATE) ? TOUCH_SINGLE_TAP_COORDS : "";
		log_msg("touch readNodeFile(dev=%d, node=%d) -> %s", dev_id, node_flag, val);
		p_writeInt32(out, 0);
		p_writeString(out, val, (int32_t)strlen(val));
		return 0;
	}
	case TX_GET_IFACE_VERSION:
		p_writeInt32(out, 0);
		p_writeInt32(out, TOUCH_IFACE_VER);
		return 0;
	case TX_GET_IFACE_HASH:
		p_writeInt32(out, 0);
		p_writeString(out, TOUCH_IFACE_HASH, (int32_t)strlen(TOUCH_IFACE_HASH));
		return 0;
	default:
		return -74; /* STATUS_UNKNOWN_TRANSACTION (-EBADMSG) */
	}
}

/* --- UAH / URCC real SM8250 CPU/GPU/uclamp boost engine --- */
static pthread_mutex_t g_boost_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_boost_cond;
static int64_t         g_boost_until_ms = 0;
static bool            g_boost_active = false;
static int32_t         g_urcc_handle_seq = 1;
static int32_t         g_urcc_req_count = 0;

static void write_sysfs(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	(void)write(fd, val, strlen(val));
	close(fd);
}

static bool is_display_awake(void)
{
	int fd = open("/sys/class/backlight/panel0-backlight/brightness", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return true;
	char buf[32];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return false;
	buf[n] = '\0';
	int val = 0;
	for (ssize_t i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; i++)
		val = val * 10 + (buf[i] - '0');
	return val > 200;
}

static void apply_boost_state(bool boost)
{
	if (boost) {
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "1344000");
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "1574400");
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "1862400");
		write_sysfs("/sys/class/devfreq/3d00000.gpu/min_freq", "490000000");
		write_sysfs("/dev/cpuctl/top-app/cpu.uclamp.min", "45");
	} else {
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", "691200");
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy4/scaling_min_freq", "710400");
		write_sysfs("/sys/devices/system/cpu/cpufreq/policy7/scaling_min_freq", "844800");
		write_sysfs("/sys/class/devfreq/3d00000.gpu/min_freq", "305000000");
		write_sysfs("/dev/cpuctl/top-app/cpu.uclamp.min", "25");
	}
}

static void *urcc_boost_thread(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&g_boost_lock);
	for (;;) {
		int64_t now = now_ms();
		if (g_boost_until_ms > now) {
			if (!g_boost_active) {
				g_boost_active = true;
				pthread_mutex_unlock(&g_boost_lock);
				apply_boost_state(true);
				pthread_mutex_lock(&g_boost_lock);
			}
			int64_t target = g_boost_until_ms;
			struct timespec ts;
			ts.tv_sec = target / 1000;
			ts.tv_nsec = (target % 1000) * 1000000;
			pthread_cond_timedwait(&g_boost_cond, &g_boost_lock, &ts);
		} else {
			if (g_boost_active) {
				g_boost_active = false;
				pthread_mutex_unlock(&g_boost_lock);
				apply_boost_state(false);
				pthread_mutex_lock(&g_boost_lock);
			}
			pthread_cond_wait(&g_boost_cond, &g_boost_lock);
		}
	}
	return NULL;
}

static void urcc_trigger_boost(void)
{
	if (!is_display_awake())
		return;
	pthread_mutex_lock(&g_boost_lock);
	int64_t until = now_ms() + URCC_BOOST_DURATION_MS;
	if (until > g_boost_until_ms)
		g_boost_until_ms = until;
	g_urcc_req_count++;
	pthread_cond_signal(&g_boost_cond);
	pthread_mutex_unlock(&g_boost_lock);
}

static int32_t urcc_next_handle(void)
{
	pthread_mutex_lock(&g_boost_lock);
	int32_t h = g_urcc_handle_seq++;
	if (g_urcc_handle_seq <= 0)
		g_urcc_handle_seq = 1;
	pthread_mutex_unlock(&g_boost_lock);
	return h;
}

static binder_status_t urcc_on_transact(AIBinder *binder, transaction_code_t code,
					const AParcel *in, AParcel *out)
{
	(void)binder;
	(void)in;

	switch (code) {
	case URCC_TX_INIT:
		p_writeInt32(out, 0); /* writeNoException */
		return 0;
	case URCC_TX_RES_CTL_REQUEST: {
		int32_t handle = urcc_next_handle();
		urcc_trigger_boost();
		p_writeInt32(out, 0);
		p_writeInt32(out, handle);
		return 0;
	}
	case URCC_TX_UAH_RES_CTL_BYPASS:
		urcc_trigger_boost();
		return 0;
	case URCC_TX_RES_CTL_RELEASE:
	case URCC_TX_RES_LISTENING_UNREG:
	case URCC_TX_PROPERTY_SET:
	case URCC_TX_THERMAL_LISTENING_UNREG:
	case URCC_TX_UAH_NOTIFY_EXT:
	case URCC_TX_SET_RELATED_SYS_INFO:
	case URCC_TX_RULE_CTL:
		p_writeInt32(out, 0);
		p_writeInt32(out, 0);
		return 0;
	case URCC_TX_RES_LISTENING_REG:
	case URCC_TX_THERMAL_LISTENING_REG: {
		int32_t handle = urcc_next_handle();
		p_writeInt32(out, 0);
		p_writeInt32(out, handle);
		return 0;
	}
	case URCC_TX_RES_STATE_REQUEST:
		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, 0); /* empty UrccRequestData[] */
		return 0;
	case URCC_TX_PROPERTY_GET:
		p_writeInt32(out, 0);
		p_writeString(out, "1", 1);
		return 0;
	case TX_GET_IFACE_VERSION:
		p_writeInt32(out, 0);
		p_writeInt32(out, URCC_IFACE_VER);
		return 0;
	case TX_GET_IFACE_HASH:
		p_writeInt32(out, 0);
		p_writeString(out, URCC_IFACE_HASH, (int32_t)strlen(URCC_IFACE_HASH));
		return 0;
	default:
		return -74; /* STATUS_UNKNOWN_TRANSACTION (-EBADMSG) */
	}
}

static pthread_mutex_t g_ir_lock = PTHREAD_MUTEX_INITIALIZER;

static binder_status_t ir_on_transact(
	AIBinder *binder, transaction_code_t code,
	const AParcel *in, AParcel *out)
{
	(void)binder;
	switch (code) {
	case IR_TX_GET_CARRIER_FREQS:
		/* Status EX_NONE (0), CarrierFreqRange[1] = { minHz=30000, maxHz=60000 } */
		p_writeInt32(out, 0);
		p_writeInt32(out, 1);  /* array len = 1 */
		p_writeInt32(out, 1);  /* non-null parcelable */
		p_writeInt32(out, 12); /* parcelable size = 4 + 4 + 4 */
		p_writeInt32(out, 30000);
		p_writeInt32(out, 60000);
		return 0;

	case IR_TX_TRANSMIT: {
		int32_t freq_i = 0, len = 0;
		if (p_readInt32(in, &freq_i) != 0 || p_readInt32(in, &len) != 0) {
			p_writeInt32(out, -3); /* EX_ILLEGAL_ARGUMENT */
			p_writeString(out, "bad args", 8);
			return 0;
		}
		if (freq_i < 20000 || freq_i > 100000 || len <= 0 || len > 4096) {
			log_msg("ir transmit invalid: freq=%d len=%d", freq_i, len);
			p_writeInt32(out, -3);
			p_writeString(out, "invalid freq/pattern", 20);
			return 0;
		}
		uint32_t pat[4096];
		for (int32_t i = 0; i < len; i++) {
			int32_t v = 0;
			if (p_readInt32(in, &v) != 0 || v <= 0) {
				p_writeInt32(out, -3);
				p_writeString(out, "bad pattern", 11);
				return 0;
			}
			pat[i] = (uint32_t)v;
		}
		/* LIRC requires an odd number of samples (starts & ends with pulse) */
		int32_t send_len = (len & 1) ? len : (len - 1);
		if (send_len <= 0)
			send_len = 1;

		pthread_mutex_lock(&g_ir_lock);
		int fd = open(IR_LIRC_DEV, O_RDWR | O_CLOEXEC);
		int err = 0;
		if (fd < 0) {
			err = 1;
			log_msg("ir open(%s) failed", IR_LIRC_DEV);
		} else {
			uint32_t freq = (uint32_t)freq_i;
			uint32_t duty = 33;
			(void)ioctl(fd, LIRC_SET_SEND_CARRIER, &freq);
			(void)ioctl(fd, LIRC_SET_SEND_DUTY_CYCLE, &duty);
			ssize_t w = write(fd, pat, (size_t)send_len * sizeof(uint32_t));
			if (w < 0) {
				err = 2;
				log_msg("ir write(%d) failed", send_len);
			}
			close(fd);
		}
		pthread_mutex_unlock(&g_ir_lock);

		if (err != 0) {
			p_writeInt32(out, -8); /* EX_SERVICE_SPECIFIC */
			p_writeString(out, "lirc write failed", 17);
			p_writeInt32(out, err);
		} else {
			p_writeInt32(out, 0); /* EX_NONE */
		}
		return 0;
	}

	case TX_GET_IFACE_VERSION:
		p_writeInt32(out, 0);
		p_writeInt32(out, IR_IFACE_VER);
		return 0;
	case TX_GET_IFACE_HASH:
		p_writeInt32(out, 0);
		p_writeString(out, IR_IFACE_HASH, (int32_t)strlen(IR_IFACE_HASH));
		return 0;
	default:
		return -74;
	}
}

static int run_service(void)
{
	signal(SIGPIPE, SIG_IGN);
	g_log = fopen(LOG_FILE, "w");
	log_msg("umi-panel-feature starting");

	void *lib = dlopen("/system/lib64/libbinder_ndk.so", RTLD_NOW);
	if (!lib) {
		log_msg("dlopen libbinder_ndk.so failed: %s", dlerror());
		return 1;
	}

	fn_Class_define p_define = dlsym(lib, "AIBinder_Class_define");
	fn_new p_new = dlsym(lib, "AIBinder_new");
	fn_markVintfStability p_markVintf = dlsym(lib, "AIBinder_markVintfStability");
	fn_addService p_addService = dlsym(lib, "AServiceManager_addService");
	fn_startThreadPool p_startPool = dlsym(lib, "ABinderProcess_startThreadPool");
	fn_joinThreadPool p_joinPool = dlsym(lib, "ABinderProcess_joinThreadPool");
	p_readInt32 = dlsym(lib, "AParcel_readInt32");
	p_writeInt32 = dlsym(lib, "AParcel_writeInt32");
	p_writeInt32Array = dlsym(lib, "AParcel_writeInt32Array");
	p_writeString = dlsym(lib, "AParcel_writeString");

	if (!p_define || !p_new || !p_addService || !p_joinPool ||
	    !p_readInt32 || !p_writeInt32 || !p_writeInt32Array || !p_writeString) {
		log_msg("missing libbinder_ndk symbols");
		return 1;
	}

	AIBinder_Class *panel_cls = p_define(PANEL_DESCRIPTOR, on_create, on_destroy, panel_on_transact);
	AIBinder_Class *touch_cls = p_define(TOUCH_DESCRIPTOR, on_create, on_destroy, touch_on_transact);
	AIBinder_Class *urcc_cls  = p_define(URCC_DESCRIPTOR,  on_create, on_destroy, urcc_on_transact);
	AIBinder_Class *ir_cls    = p_define(IR_DESCRIPTOR,    on_create, on_destroy, ir_on_transact);
	if (!panel_cls || !touch_cls || !urcc_cls || !ir_cls) {
		log_msg("AIBinder_Class_define failed");
		return 1;
	}

	AIBinder *panel_b = p_new(panel_cls, NULL);
	AIBinder *touch_b = p_new(touch_cls, NULL);
	AIBinder *urcc_b  = p_new(urcc_cls, NULL);
	AIBinder *ir_b    = p_new(ir_cls, NULL);
	if (!panel_b || !touch_b || !urcc_b || !ir_b) {
		log_msg("AIBinder_new failed");
		return 1;
	}
	if (p_markVintf)
		p_markVintf(ir_b);

	pthread_condattr_t cattr;
	pthread_condattr_init(&cattr);
	pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
	pthread_cond_init(&g_boost_cond, &cattr);
	pthread_condattr_destroy(&cattr);
	pthread_t boost_tid;
	pthread_create(&boost_tid, NULL, urcc_boost_thread, NULL);
	pthread_detach(boost_tid);

	binder_status_t st = -1;
	for (int attempt = 0; attempt < 30; attempt++) {
		st = p_addService(panel_b, PANEL_SERVICE_NAME);
		if (st == 0)
			break;
		log_msg("addService(%s) failed (st=%d), retry %d", PANEL_SERVICE_NAME, st, attempt);
		usleep(500000);
	}
	if (st != 0) {
		log_msg("giving up addService(%s) (st=%d)", PANEL_SERVICE_NAME, st);
		return 1;
	}
	log_msg("registered %s (udfps=0x%x panoramic=0x%x)", PANEL_SERVICE_NAME, UDFPS_TYPE_VALUE, PANORAMIC_AOD_MASK);

	binder_status_t tst = p_addService(touch_b, TOUCH_SERVICE_NAME);
	log_msg("registered %s (st=%d)", TOUCH_SERVICE_NAME, tst);

	binder_status_t ust = p_addService(urcc_b, URCC_SERVICE_NAME);
	log_msg("registered %s (st=%d)", URCC_SERVICE_NAME, ust);

	binder_status_t irst = p_addService(ir_b, IR_SERVICE_NAME);
	log_msg("registered %s (st=%d, vintf=%d)", IR_SERVICE_NAME, irst, p_markVintf ? 1 : 0);

	if (p_startPool)
		p_startPool();
	p_joinPool();
	return 0;
}

void _start(void)
{
	exit(run_service());
}
