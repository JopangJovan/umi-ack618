typedef unsigned int u32;
typedef unsigned long u64;
typedef int s32;

struct synx_external_desc {
    u32 type;
    u32 reserved;
    s32 id[2];
};

struct cam_sync_signal {
    s32 sync_obj;
    u32 sync_state;
};

struct cam_private_ioctl_arg {
    u32 id;
    u32 size;
    u32 result;
    u32 reserved;
    u64 ioctl_ptr;
};

#define AT_FDCWD (-100)
#define CAM_PRIVATE_IOCTL_CMD 0xc01856c0UL
#define CAM_SYNC_SIGNAL 2
#define CAM_SYNC_STATE_SIGNALED_SUCCESS 2

static long sys3(long n, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static long sys4(long n, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static int str_eq_video1(const char *s, long len) {
    const char *t = "/dev/video1";
    if (len != 11) return 0;
    for (int i = 0; i < 11; i++) {
        if (s[i] != t[i]) return 0;
    }
    return 1;
}

static int next_id = 1;
static int synx_to_camsync[4096];
static int cam_sync_fd = -1;

static int find_cam_sync_fd(void) {
    char path[32];
    char target[64];
    const char *pfx = "/proc/self/fd/";
    for (int i = 0; i < 14; i++) path[i] = pfx[i];
    for (int fd = 3; fd < 512; fd++) {
        int n = fd, pos = 14;
        char tmp[8];
        int tlen = 0;
        while (n > 0) { tmp[tlen++] = (char)("0"[0] + (n % 10)); n /= 10; }
        while (tlen > 0) path[pos++] = tmp[--tlen];
        path[pos] = 0;
        long r = sys4(78 /* readlinkat */, AT_FDCWD, (long)path, (long)target, sizeof(target));
        if (r > 0 && str_eq_video1(target, r)) {
            cam_sync_fd = fd;
            return fd;
        }
    }
    return -1;
}

static int get_cam_sync_fd(void) {
    if (cam_sync_fd >= 0) return cam_sync_fd;
    return find_cam_sync_fd();
}

int synx_initialize(void *params) { (void)params; return 0; }
int synx_uninitialize(void) { cam_sync_fd = -1; return 0; }

int synx_create(const void *params, int *synx_obj) {
    (void)params;
    int id = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
    synx_to_camsync[id & 4095] = 0;
    if (synx_obj) *synx_obj = id;
    return 0;
}

int synx_get_status(int synx_obj) { (void)synx_obj; return 2; }

int synx_release(int synx_obj) {
    synx_to_camsync[synx_obj & 4095] = 0;
    return 0;
}

int synx_signal(int synx_obj, int status) {
    (void)status;
    int ext_id = synx_to_camsync[synx_obj & 4095];
    if (ext_id <= 0) return 0;
    int fd = get_cam_sync_fd();
    if (fd < 0) return 0;
    struct cam_sync_signal sig;
    sig.sync_obj = ext_id;
    sig.sync_state = CAM_SYNC_STATE_SIGNALED_SUCCESS;
    struct cam_private_ioctl_arg arg;
    arg.id = CAM_SYNC_SIGNAL;
    arg.size = sizeof(sig);
    arg.result = 0;
    arg.reserved = 0;
    arg.ioctl_ptr = (u64)&sig;
    long rc = sys3(29 /* ioctl */, fd, (long)CAM_PRIVATE_IOCTL_CMD, (long)&arg);
    if (rc == -9 /* EBADF */) {
        cam_sync_fd = -1;
        fd = find_cam_sync_fd();
        if (fd >= 0) sys3(29, fd, (long)CAM_PRIVATE_IOCTL_CMD, (long)&arg);
    }
    return 0;
}

int synx_wait(int synx_obj, u64 timeout_ms) { (void)synx_obj; (void)timeout_ms; return 0; }
int synx_wait_async(int synx_obj, void (*cb)(int, void *, int), void *userdata) {
    if (cb) cb(synx_obj, userdata, 2);
    return 0;
}
int synx_cancel_async_wait(int synx_obj, void (*cb)(int, void *, int), void *userdata) {
    (void)synx_obj; (void)cb; (void)userdata; return 0;
}
int synx_merge(int *objs, u32 num, int *merged) {
    (void)objs; (void)num;
    if (merged) *merged = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
    return 0;
}

int synx_bind(int synx_obj, const struct synx_external_desc *ext) {
    if (ext && (ext->type == 3 || ext->type == 4)) {
        synx_to_camsync[synx_obj & 4095] = ext->id[0];
    }
    return 0;
}

int synx_add_refcount(int synx_obj, int count) { (void)synx_obj; (void)count; return 0; }
int synx_export(const void *params, u32 *secure_key) {
    (void)params;
    if (secure_key) *secure_key = 0x1234;
    return 0;
}
int synx_import(const void *params, int *synx_obj) {
    (void)params;
    if (synx_obj) *synx_obj = __atomic_fetch_add(&next_id, 1, __ATOMIC_RELAXED);
    return 0;
}
