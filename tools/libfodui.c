// SPDX-License-Identifier: GPL-2.0-only
/*
 * libfodui.so — Clean waitSensorUIReady() shim for Goodix Optical FOD on Xiaomi Mi 10 (umi)
 *
 * Fixes screen-off FOD wakeup race: instead of reading /sys/class/drm/card0-DSI-1/fod_ui_ready
 * only once (which fails when the OLED panel is still waking up for ~150-250ms), this polls
 * fod_ui_ready every 10ms (up to 800ms) until umi-fod-bridge lights the white FOD circle + HBM,
 * waits 15ms for OLED frame settle, then forwards setSensorUIReady() to Goodix.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#define FOD_UI_READY_PATH "/sys/class/drm/card0-DSI-1/fod_ui_ready"
#define MAX_WAIT_MS       800
#define POLL_STEP_US      10000
#define SETTLE_ON_US      15000
#define SETTLE_WAKE_US    90000

typedef int (*wait_fn_t)(void *);
typedef void (*ready_fn_t)(void *);

static int read_fod_ready(void)
{
	char buf[8] = {0};
	int fd = open(FOD_UI_READY_PATH, O_RDONLY);
	if (fd < 0)
		return 0;
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n > 0 && buf[0] >= '1' && buf[0] <= '3')
		return 1;
	return 0;
}

int _ZN6goodix16CustomizedSensor17waitSensorUIReadyEv(void *self)
{
	static wait_fn_t real_wait = NULL;
	static ready_fn_t set_ready = NULL;

	if (!real_wait || !set_ready) {
		void *h = dlopen("/vendor/lib64/libgf_hal.so", 2 /* RTLD_NOW */);
		if (h) {
			if (!real_wait)
				real_wait = (wait_fn_t)dlsym(h, "_ZN6goodix16CustomizedSensor17waitSensorUIReadyEv");
			if (!set_ready)
				set_ready = (ready_fn_t)dlsym(h, "_ZN6goodix6Sensor16setSensorUIReadyEv");
		}
	}

	int ready = 0;
	int waited = 0;
	for (; waited < MAX_WAIT_MS; waited += 10) {
		if (read_fod_ready()) {
			ready = 1;
			break;
		}
		usleep(POLL_STEP_US);
	}

	if (ready) {
		/* After screen-off wakeup, give OLED panel 90ms to reach stable HBM brightness */
		usleep(waited > 20 ? SETTLE_WAKE_US : SETTLE_ON_US);
		if (set_ready)
			set_ready(self);
	}

	if (real_wait)
		return real_wait(self);
	return 0;
}
