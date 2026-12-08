// SPDX-License-Identifier: GPL-2.0-only
/*
 * sensors.antidizzy.so — Android Sensors MultiHAL 1.3 sub-module for Xiaomi Mi 10 (umi)
 * on ColorOS 17.
 *
 * Exposes OPlus proprietary virtual sensors expected by OplusFeatureAntiDizzy:
 *   - 0x1fa2693 (33171091): "car scene"  (oplus.sensor.car_scene)
 *   - 0x1fa2694 (33171092): "car motion" (oplus.sensor.car_motion)
 *
 * When activated, connects to /data/local/tmp/antidizzy_imu.sock (served on-demand
 * by umi-raise-wake using real lsm6dso linear_acceleration + gyroscope) and streams
 * live motion events into OplusFeatureAntiDizzy. Zero overhead when disabled.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HARDWARE_MODULE_TAG  0x48574d54 /* 'HWMT' */
#define HARDWARE_DEVICE_TAG  0x48574454 /* 'HWDT' */
#define SENSORS_MODULE_API_VERSION_0_1 0x0001
#define SENSORS_DEVICE_API_VERSION_1_3 0x01030001 /* HARDWARE_DEVICE_API_VERSION_2(1, 3, 1) */

#define HANDLE_CAR_SCENE   1
#define HANDLE_CAR_MOTION  2
#define HANDLE_PROXIMITY   3

#define SENSOR_TYPE_CAR_SCENE   0x1fa2693 /* 33171091 */
#define SENSOR_TYPE_CAR_MOTION  0x1fa2694 /* 33171092 */
#define SENSOR_TYPE_PROXIMITY   8
#define SENSOR_TYPE_META_DATA   0
#define META_DATA_FLUSH_COMPLETE 1

#define SENSOR_FLAG_WAKE_UP         1
#define SENSOR_FLAG_CONTINUOUS_MODE 0
#define SENSOR_FLAG_ON_CHANGE_MODE  2

#define IMU_SOCK_PATH  "/data/local/tmp/antidizzy_imu.sock"
#define PROX_SOCK_PATH "/data/local/tmp/antidizzy_prox.sock"

/* Exact Android AOSP arm64 hardware/hardware.h & hardware/sensors.h ABI */
struct hw_module_t;
struct hw_device_t;

struct hw_module_methods_t {
	int (*open)(const struct hw_module_t *module, const char *id,
		    struct hw_device_t **device);
};

struct hw_module_t {
	uint32_t tag;
	uint16_t module_api_version;
	uint16_t hal_api_version;
	const char *id;
	const char *name;
	const char *author;
	struct hw_module_methods_t *methods;
	void *dso;
	uint64_t reserved[32 - 7];
};
_Static_assert(sizeof(struct hw_module_t) == 248, "hw_module_t size mismatch");

struct sensor_t {
	const char *name;
	const char *vendor;
	int version;
	int handle;
	int type;
	float maxRange;
	float resolution;
	float power;
	int32_t minDelay;
	uint32_t fifoReservedEventCount;
	uint32_t fifoMaxEventCount;
	const char *stringType;
	const char *requiredPermission;
	intptr_t maxDelay;
	uint64_t flags;
	void *reserved[2];
};
_Static_assert(sizeof(struct sensor_t) == 104, "sensor_t size mismatch");

struct sensors_module_t {
	struct hw_module_t common;
	int (*get_sensors_list)(struct sensors_module_t *module,
				struct sensor_t const **list);
	int (*set_operation_mode)(unsigned int mode);
};
_Static_assert(sizeof(struct sensors_module_t) == 264, "sensors_module_t size mismatch");

struct hw_device_t {
	uint32_t tag;
	uint32_t version;
	struct hw_module_t *module;
	uint64_t reserved[12];
	int (*close)(struct hw_device_t *device);
};
_Static_assert(sizeof(struct hw_device_t) == 120, "hw_device_t size mismatch");

struct sensors_event_t {
	int32_t version;
	int32_t sensor;
	int32_t type;
	int32_t reserved0;
	int64_t timestamp;
	union {
		float data[16];
		struct {
			int32_t what;
			int32_t sensor;
		} meta_data;
	};
	uint32_t flags;
	uint32_t reserved1[3];
};
_Static_assert(sizeof(struct sensors_event_t) == 104, "sensors_event_t size mismatch");

struct sensors_poll_device_1_t {
	struct hw_device_t common;
	int (*activate)(struct sensors_poll_device_1_t *dev, int handle, int enabled);
	int (*setDelay)(struct sensors_poll_device_1_t *dev, int handle, int64_t ns);
	int (*poll)(struct sensors_poll_device_1_t *dev, struct sensors_event_t *data, int count);
	int (*batch)(struct sensors_poll_device_1_t *dev, int handle, int flags,
		     int64_t sampling_period_ns, int64_t max_report_latency_ns);
	int (*flush)(struct sensors_poll_device_1_t *dev, int handle);
	int (*inject_sensor_data)(struct sensors_poll_device_1_t *dev,
				  const struct sensors_event_t *data);
	int (*register_direct_channel)(struct sensors_poll_device_1_t *dev,
				       const void *mem, int channel_handle);
	int (*config_direct_report)(struct sensors_poll_device_1_t *dev,
				    int sensor_handle, int channel_handle,
				    const void *config);
	void *reserved_procs[5];
};

struct imu_packet {
	float ax;
	float ay;
	float az;
	float gx;
	float gy;
	float gz;
};

struct antidizzy_dev {
	struct sensors_poll_device_1_t device;
	pthread_mutex_t lock;
	int wake_pipe[2];
	int sock_fd;
	int prox_sock_fd;
	bool scene_enabled;
	bool motion_enabled;
	bool prox_enabled;
	bool scene_pending;
	bool prox_pending;
	float prox_dist;
	int flush_pending_mask;
};

static const struct sensor_t g_sensors[] = {
	{
		.name = "car scene",
		.vendor = "OPlus",
		.version = 1,
		.handle = HANDLE_CAR_SCENE,
		.type = SENSOR_TYPE_CAR_SCENE,
		.maxRange = 10.0f,
		.resolution = 1.0f,
		.power = 0.1f,
		.minDelay = 0,
		.fifoReservedEventCount = 0,
		.fifoMaxEventCount = 0,
		.stringType = "oplus.sensor.car_scene",
		.requiredPermission = "",
		.maxDelay = 0,
		.flags = SENSOR_FLAG_ON_CHANGE_MODE,
	},
	{
		.name = "car motion",
		.vendor = "OPlus",
		.version = 1,
		.handle = HANDLE_CAR_MOTION,
		.type = SENSOR_TYPE_CAR_MOTION,
		.maxRange = 40.0f,
		.resolution = 0.01f,
		.power = 0.5f,
		.minDelay = 10000,
		.fifoReservedEventCount = 0,
		.fifoMaxEventCount = 0,
		.stringType = "oplus.sensor.car_motion",
		.requiredPermission = "",
		.maxDelay = 200000,
		.flags = SENSOR_FLAG_CONTINUOUS_MODE,
	},
	{
		.name = "Proximity Sensor",
		.vendor = "XiaoMi",
		.version = 1,
		.handle = HANDLE_PROXIMITY,
		.type = SENSOR_TYPE_PROXIMITY,
		.maxRange = 5.0f,
		.resolution = 5.0f,
		.power = 0.5f,
		.minDelay = 0,
		.fifoReservedEventCount = 0,
		.fifoMaxEventCount = 0,
		.stringType = "android.sensor.proximity",
		.requiredPermission = "",
		.maxDelay = 0,
		.flags = SENSOR_FLAG_ON_CHANGE_MODE | SENSOR_FLAG_WAKE_UP,
	},
};

static int64_t elapsed_realtime_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_BOOTTIME, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void wake_poll(struct antidizzy_dev *d)
{
	char b = 1;
	(void)write(d->wake_pipe[1], &b, 1);
}

static int connect_unix_sock(const char *path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		struct pollfd p = { .fd = fd, .events = POLLOUT };
		int err = 0;
		socklen_t elen = sizeof(err);
		if (poll(&p, 1, 20) <= 0 ||
		    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0 || err != 0) {
			close(fd);
			return -1;
		}
	}
	return fd;
}

static int ad_activate(struct sensors_poll_device_1_t *dev, int handle, int enabled)
{
	struct antidizzy_dev *d = (struct antidizzy_dev *)dev;
	bool en = (enabled != 0);

	pthread_mutex_lock(&d->lock);
	if (handle == HANDLE_CAR_SCENE) {
		d->scene_enabled = en;
		if (en)
			d->scene_pending = true;
	} else if (handle == HANDLE_CAR_MOTION) {
		d->motion_enabled = en;
		if (en && d->sock_fd < 0) {
			d->sock_fd = connect_unix_sock(IMU_SOCK_PATH);
		} else if (!en && d->sock_fd >= 0) {
			close(d->sock_fd);
			d->sock_fd = -1;
		}
	} else if (handle == HANDLE_PROXIMITY) {
		d->prox_enabled = en;
		if (en) {
			d->prox_dist = 5.0f;
			d->prox_pending = true;
			if (d->prox_sock_fd < 0)
				d->prox_sock_fd = connect_unix_sock(PROX_SOCK_PATH);
		} else if (d->prox_sock_fd >= 0) {
			close(d->prox_sock_fd);
			d->prox_sock_fd = -1;
		}
	}
	wake_poll(d);
	pthread_mutex_unlock(&d->lock);
	return 0;
}

static int ad_set_delay(struct sensors_poll_device_1_t *dev, int handle, int64_t ns)
{
	(void)dev;
	(void)handle;
	(void)ns;
	return 0;
}

static int ad_batch(struct sensors_poll_device_1_t *dev, int handle, int flags,
		    int64_t sampling_period_ns, int64_t max_report_latency_ns)
{
	(void)dev;
	(void)handle;
	(void)flags;
	(void)sampling_period_ns;
	(void)max_report_latency_ns;
	return 0;
}

static int ad_flush(struct sensors_poll_device_1_t *dev, int handle)
{
	struct antidizzy_dev *d = (struct antidizzy_dev *)dev;

	pthread_mutex_lock(&d->lock);
	if (handle == HANDLE_CAR_SCENE || handle == HANDLE_CAR_MOTION || handle == HANDLE_PROXIMITY)
		d->flush_pending_mask |= (1 << handle);
	wake_poll(d);
	pthread_mutex_unlock(&d->lock);
	return 0;
}

static int ad_poll(struct sensors_poll_device_1_t *dev, struct sensors_event_t *data, int count)
{
	struct antidizzy_dev *d = (struct antidizzy_dev *)dev;
	if (count <= 0)
		return 0;

	while (1) {
		int out = 0;
		int sfd = -1;
		int pfd = -1;
		bool motion_en = false;
		bool prox_en = false;

		pthread_mutex_lock(&d->lock);

		/* Drain wake pipe */
		char tmp[32];
		while (read(d->wake_pipe[0], tmp, sizeof(tmp)) > 0) {}

		/* Emit flush complete meta events */
		for (int h = 1; h <= 3 && out < count; h++) {
			if (d->flush_pending_mask & (1 << h)) {
				d->flush_pending_mask &= ~(1 << h);
				memset(&data[out], 0, sizeof(data[out]));
				data[out].version = sizeof(struct sensors_event_t);
				data[out].sensor = 0;
				data[out].type = SENSOR_TYPE_META_DATA;
				data[out].timestamp = elapsed_realtime_ns();
				data[out].meta_data.what = META_DATA_FLUSH_COMPLETE;
				data[out].meta_data.sensor = h;
				out++;
			}
		}

		/* Emit initial car_scene = 1 (active) when enabled */
		if (d->scene_pending && d->scene_enabled && out < count) {
			d->scene_pending = false;
			memset(&data[out], 0, sizeof(data[out]));
			data[out].version = sizeof(struct sensors_event_t);
			data[out].sensor = HANDLE_CAR_SCENE;
			data[out].type = SENSOR_TYPE_CAR_SCENE;
			data[out].timestamp = elapsed_realtime_ns();
			data[out].data[0] = 1.0f;
			data[out].data[1] = 1.0f;
			out++;
		}

		/* Emit initial proximity state (FAR=5.0) when enabled */
		if (d->prox_pending && d->prox_enabled && out < count) {
			d->prox_pending = false;
			memset(&data[out], 0, sizeof(data[out]));
			data[out].version = sizeof(struct sensors_event_t);
			data[out].sensor = HANDLE_PROXIMITY;
			data[out].type = SENSOR_TYPE_PROXIMITY;
			data[out].timestamp = elapsed_realtime_ns();
			data[out].data[0] = d->prox_dist;
			out++;
		}

		motion_en = d->motion_enabled;
		if (motion_en && d->sock_fd < 0)
			d->sock_fd = connect_unix_sock(IMU_SOCK_PATH);
		sfd = d->sock_fd;

		prox_en = d->prox_enabled;
		if (prox_en && d->prox_sock_fd < 0)
			d->prox_sock_fd = connect_unix_sock(PROX_SOCK_PATH);
		pfd = d->prox_sock_fd;
		pthread_mutex_unlock(&d->lock);

		if (out > 0)
			return out;

		struct pollfd pfds[3];
		int nfds = 1;
		int imu_idx = -1, prox_idx = -1;
		pfds[0].fd = d->wake_pipe[0];
		pfds[0].events = POLLIN;
		if (motion_en && sfd >= 0) {
			imu_idx = nfds;
			pfds[nfds].fd = sfd;
			pfds[nfds].events = POLLIN;
			nfds++;
		}
		if (prox_en && pfd >= 0) {
			prox_idx = nfds;
			pfds[nfds].fd = pfd;
			pfds[nfds].events = POLLIN;
			nfds++;
		}

		int timeout_ms = ((motion_en && sfd < 0) || (prox_en && pfd < 0)) ? 500 : -1;
		int rc = poll(pfds, nfds, timeout_ms);
		if (rc <= 0)
			continue;

		if (prox_idx >= 0 && (pfds[prox_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			float dist = 5.0f;
			ssize_t n = recv(pfd, &dist, sizeof(dist), 0);
			if (n == (ssize_t)sizeof(dist)) {
				memset(&data[out], 0, sizeof(data[out]));
				data[out].version = sizeof(struct sensors_event_t);
				data[out].sensor = HANDLE_PROXIMITY;
				data[out].type = SENSOR_TYPE_PROXIMITY;
				data[out].timestamp = elapsed_realtime_ns();
				data[out].data[0] = dist;
				out++;
				if (out >= count)
					return out;
			} else if (n == 0 || (pfds[prox_idx].revents & (POLLHUP | POLLERR))) {
				pthread_mutex_lock(&d->lock);
				if (d->prox_sock_fd == pfd) {
					close(d->prox_sock_fd);
					d->prox_sock_fd = -1;
				}
				pthread_mutex_unlock(&d->lock);
			}
		}

		if (imu_idx >= 0 && (pfds[imu_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
			struct imu_packet pkt;
			ssize_t n = recv(sfd, &pkt, sizeof(pkt), 0);
			if (n == (ssize_t)sizeof(pkt)) {
				float ax = pkt.ax + pkt.gy * 1.2f;
				float ay = pkt.ay - pkt.gx * 1.2f;

				memset(&data[out], 0, sizeof(data[out]));
				data[out].version = sizeof(struct sensors_event_t);
				data[out].sensor = HANDLE_CAR_MOTION;
				data[out].type = SENSOR_TYPE_CAR_MOTION;
				data[out].timestamp = elapsed_realtime_ns();
				data[out].data[0] = 0.0f;
				data[out].data[1] = ax;
				data[out].data[2] = ay;
				data[out].data[3] = 0.0f;
				data[out].data[4] = ax;
				data[out].data[5] = ay;
				data[out].data[6] = 0.0f;
				data[out].data[7] = 0.0f;
				data[out].data[8] = ax;
				data[out].data[9] = ay;
				data[out].data[10] = pkt.az;
				out++;
			} else if (n == 0 || (pfds[imu_idx].revents & (POLLHUP | POLLERR))) {
				pthread_mutex_lock(&d->lock);
				if (d->sock_fd == sfd) {
					close(d->sock_fd);
					d->sock_fd = -1;
				}
				pthread_mutex_unlock(&d->lock);
			}
		}

		if (out > 0)
			return out;
	}
}

static int ad_close(struct hw_device_t *dev)
{
	struct antidizzy_dev *d = (struct antidizzy_dev *)dev;
	if (d) {
		if (d->sock_fd >= 0)
			close(d->sock_fd);
		if (d->prox_sock_fd >= 0)
			close(d->prox_sock_fd);
		close(d->wake_pipe[0]);
		close(d->wake_pipe[1]);
		pthread_mutex_destroy(&d->lock);
		free(d);
	}
	return 0;
}

static int ad_open(const struct hw_module_t *module, const char *id,
		   struct hw_device_t **device)
{
	(void)id;
	struct antidizzy_dev *d = calloc(1, sizeof(*d));
	if (!d)
		return -ENOMEM;

	pthread_mutex_init(&d->lock, NULL);
	if (pipe2(d->wake_pipe, O_NONBLOCK | O_CLOEXEC) < 0) {
		free(d);
		return -EIO;
	}
	d->sock_fd = -1;
	d->prox_sock_fd = -1;
	d->prox_dist = 5.0f;

	d->device.common.tag = HARDWARE_DEVICE_TAG;
	d->device.common.version = SENSORS_DEVICE_API_VERSION_1_3;
	d->device.common.module = (struct hw_module_t *)module;
	d->device.common.close = ad_close;
	d->device.activate = ad_activate;
	d->device.setDelay = ad_set_delay;
	d->device.poll = ad_poll;
	d->device.batch = ad_batch;
	d->device.flush = ad_flush;

	*device = &d->device.common;
	return 0;
}

static int ad_get_sensors_list(struct sensors_module_t *module,
			       struct sensor_t const **list)
{
	(void)module;
	*list = g_sensors;
	return (int)(sizeof(g_sensors) / sizeof(g_sensors[0]));
}

static int ad_set_operation_mode(unsigned int mode)
{
	return (mode == 0) ? 0 : -EINVAL;
}

static struct hw_module_methods_t g_methods = {
	.open = ad_open,
};

struct sensors_module_t HMI = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.module_api_version = SENSORS_MODULE_API_VERSION_0_1,
		.hal_api_version = 0,
		.id = "sensors",
		.name = "OPlus AntiDizzy Motion Cues Bridge",
		.author = "umi-ack618",
		.methods = &g_methods,
	},
	.get_sensors_list = ad_get_sensors_list,
	.set_operation_mode = ad_set_operation_mode,
};
