// SPDX-License-Identifier: GPL-2.0-only
/*
 * umi-panel-feature — Lightweight AIDL bridge for
 * vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature/default
 * on Xiaomi Mi 10 (umi) running ColorOS 17.
 *
 * ColorOS SystemUI SmoothTransitionController queries feature ID 0xd9 (217)
 * from IDisplayPanelFeature/default to determine whether the panel supports:
 *   bit 0 (0x1): smooth doze without panel-off (!gotoDozeWithOff)
 *   bit 1 (0x2): smooth AOD transition (isSupportSmoothTransition)
 *   bit 2 (0x4): Panoramic AOD (isSupportPanoramicByPanelFeature)
 *   bit 3 (0x8): All-Day Panoramic AOD (isSupportPanoramicAllDayByPanelFeature)
 *
 * Without this service, SmoothTransitionController disables Panoramic AOD and
 * forces oplus_keyguard_panoramic_aod_support=0.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SERVICE_NAME "vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature/default"
#define DESCRIPTOR   "vendor.oplus.hardware.displaypanelfeature.IDisplayPanelFeature"
#define IFACE_HASH   "86d5512f98a34fe15c70d7bb459d3f7e853bcde3"
#define IFACE_VER    1

#define TX_GET_FEATURE_VALUE 1
#define TX_SET_FEATURE_VALUE 2
#define TX_GET_PANEL_INFO    3
#define TX_GET_IFACE_HASH    0x00fffffe
#define TX_GET_IFACE_VERSION 0x00ffffff

#define FEATURE_PANORAMIC_AOD 0xd9 /* 217 */
/*
 * Bit 0 (0x1): !gotoDozeWithOff   -> keep 0 so panel properly enters sleep/doze (preserves DT2W & low doze brightness)
 * Bit 1 (0x2): smoothTransition   -> keep 0 (requires OPlus LTPO hardware smooth-doze ramp)
 * Bit 2 (0x4): panoramic AOD
 * Bit 3 (0x8): panoramic AOD all-day
 */
#define PANORAMIC_AOD_MASK    0x0c

#define LOG_FILE "/data/local/tmp/umi-panel-feature.log"

typedef int32_t binder_status_t;
typedef uint32_t transaction_code_t;
typedef uint32_t binder_flags_t;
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

static binder_status_t on_transact(AIBinder *binder, transaction_code_t code,
				   const AParcel *in, AParcel *out)
{
	(void)binder;

	switch (code) {
	case TX_GET_FEATURE_VALUE: {
		int32_t feature_id = 0;
		int32_t out_len = 0;
		p_readInt32(in, &feature_id);
		p_readInt32(in, &out_len);
		if (feature_id != FEATURE_PANORAMIC_AOD) {
			/* Reject non-AOD queries so FOD/dimlayer keeps its default path */
			return -22; /* STATUS_UNKNOWN_TRANSACTION */
		}
		if (out_len < 0)
			out_len = 0;
		if (out_len > 32)
			out_len = 32;

		int32_t buf[32];
		memset(buf, 0, sizeof(buf));
		if (out_len >= 1)
			buf[0] = PANORAMIC_AOD_MASK;

		log_msg("getDisplayPanelFeatureValue(id=0x%x/%d, len=%d) -> val0=0x%x",
			feature_id, feature_id, out_len, out_len > 0 ? buf[0] : 0);

		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, 0); /* return 0 (OK) */
		p_writeInt32Array(out, buf, out_len);
		return 0;
	}
	case TX_SET_FEATURE_VALUE: {
		int32_t feature_id = 0;
		p_readInt32(in, &feature_id);
		if (feature_id != FEATURE_PANORAMIC_AOD)
			return -22; /* STATUS_UNKNOWN_TRANSACTION */
		log_msg("setDisplayPanelFeatureValue(id=0x%x/%d) -> OK", feature_id, feature_id);
		p_writeInt32(out, 0); /* writeNoException */
		p_writeInt32(out, 0); /* return 0 (OK) */
		return 0;
	}
	case TX_GET_PANEL_INFO:
		return -22; /* STATUS_UNKNOWN_TRANSACTION */
	case TX_GET_IFACE_VERSION:
		p_writeInt32(out, 0);
		p_writeInt32(out, IFACE_VER);
		return 0;
	case TX_GET_IFACE_HASH:
		p_writeInt32(out, 0);
		p_writeString(out, IFACE_HASH, (int32_t)strlen(IFACE_HASH));
		return 0;
	default:
		log_msg("unknown transaction code=0x%x", code);
		return -22; /* STATUS_UNKNOWN_TRANSACTION */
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

	AIBinder_Class *clazz = p_define(DESCRIPTOR, on_create, on_destroy, on_transact);
	if (!clazz) {
		log_msg("AIBinder_Class_define failed");
		return 1;
	}

	AIBinder *binder = p_new(clazz, NULL);
	if (!binder) {
		log_msg("AIBinder_new failed");
		return 1;
	}

	/* Retry addService in case servicemanager is still coming up at boot */
	binder_status_t st = -1;
	for (int attempt = 0; attempt < 30; attempt++) {
		st = p_addService(binder, SERVICE_NAME);
		if (st == 0)
			break;
		log_msg("AServiceManager_addService failed (st=%d), retry %d", st, attempt);
		usleep(500000);
	}
	if (st != 0) {
		log_msg("giving up addService (st=%d)", st);
		return 1;
	}

	log_msg("registered %s (panoramic mask=0x%x)", SERVICE_NAME, PANORAMIC_AOD_MASK);
	if (p_startPool)
		p_startPool();
	p_joinPool();
	return 0;
}

void _start(void)
{
	exit(run_service());
}
