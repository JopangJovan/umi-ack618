// SPDX-License-Identifier: Apache-2.0
/*
 * umi-vibrator-hal — Standalone Android AIDL IVibrator V2 HAL for
 * Xiaomi Mi 10 (umi) Awinic AW8697 Linear Resonant Actuator (LRA).
 *
 * Uses only standard Android NDK libbinder_ndk.so (AIBinder / AParcel).
 * Directly controls AW8697 I2C sysfs (/sys/bus/i2c/devices/2-005a/).
 */

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr const char *kInterfaceDescriptor = "android.hardware.vibrator.IVibrator";
constexpr const char *kCallbackDescriptor = "android.hardware.vibrator.IVibratorCallback";
constexpr const char *kDefaultServiceName = "android.hardware.vibrator.IVibrator/default";
static AIBinder_Class *g_cbClass = nullptr;
constexpr int32_t kInterfaceVersion = 2;
constexpr const char *kInterfaceHash = "ea8742d6993e1a82917da38b9938e537aa7fcb54";

// IVibrator V2 transaction codes
constexpr transaction_code_t TX_GET_CAPABILITIES = FIRST_CALL_TRANSACTION + 0;
constexpr transaction_code_t TX_OFF = FIRST_CALL_TRANSACTION + 1;
constexpr transaction_code_t TX_ON = FIRST_CALL_TRANSACTION + 2;
constexpr transaction_code_t TX_PERFORM = FIRST_CALL_TRANSACTION + 3;
constexpr transaction_code_t TX_GET_SUPPORTED_EFFECTS = FIRST_CALL_TRANSACTION + 4;
constexpr transaction_code_t TX_SET_AMPLITUDE = FIRST_CALL_TRANSACTION + 5;
constexpr transaction_code_t TX_SET_EXTERNAL_CONTROL = FIRST_CALL_TRANSACTION + 6;
constexpr transaction_code_t TX_GET_COMPOSITION_DELAY_MAX = FIRST_CALL_TRANSACTION + 7;
constexpr transaction_code_t TX_GET_COMPOSITION_SIZE_MAX = FIRST_CALL_TRANSACTION + 8;
constexpr transaction_code_t TX_GET_SUPPORTED_PRIMITIVES = FIRST_CALL_TRANSACTION + 9;
constexpr transaction_code_t TX_GET_PRIMITIVE_DURATION = FIRST_CALL_TRANSACTION + 10;
constexpr transaction_code_t TX_COMPOSE = FIRST_CALL_TRANSACTION + 11;
constexpr transaction_code_t TX_GET_SUPPORTED_ALWAYS_ON_EFFECTS = FIRST_CALL_TRANSACTION + 12;
constexpr transaction_code_t TX_ALWAYS_ON_ENABLE = FIRST_CALL_TRANSACTION + 13;
constexpr transaction_code_t TX_ALWAYS_ON_DISABLE = FIRST_CALL_TRANSACTION + 14;
constexpr transaction_code_t TX_GET_RESONANT_FREQUENCY = FIRST_CALL_TRANSACTION + 15;
constexpr transaction_code_t TX_GET_Q_FACTOR = FIRST_CALL_TRANSACTION + 16;
constexpr transaction_code_t TX_GET_FREQUENCY_RESOLUTION = FIRST_CALL_TRANSACTION + 17;
constexpr transaction_code_t TX_GET_FREQUENCY_MINIMUM = FIRST_CALL_TRANSACTION + 18;
constexpr transaction_code_t TX_GET_BANDWIDTH_AMPLITUDE_MAP = FIRST_CALL_TRANSACTION + 19;
constexpr transaction_code_t TX_GET_PWLE_PRIMITIVE_DURATION_MAX = FIRST_CALL_TRANSACTION + 20;
constexpr transaction_code_t TX_GET_PWLE_COMPOSITION_SIZE_MAX = FIRST_CALL_TRANSACTION + 21;
constexpr transaction_code_t TX_GET_SUPPORTED_BRAKING = FIRST_CALL_TRANSACTION + 22;
constexpr transaction_code_t TX_COMPOSE_PWLE = FIRST_CALL_TRANSACTION + 23;
constexpr transaction_code_t TX_GET_INTERFACE_VERSION = FIRST_CALL_TRANSACTION + 16777214;
constexpr transaction_code_t TX_GET_INTERFACE_HASH = FIRST_CALL_TRANSACTION + 16777213;

// IVibrator capabilities bitmask
constexpr int32_t CAP_ON_CALLBACK = 1 << 0;
constexpr int32_t CAP_PERFORM_CALLBACK = 1 << 1;
constexpr int32_t CAP_AMPLITUDE_CONTROL = 1 << 2;
constexpr int32_t CAP_COMPOSE_EFFECTS = 1 << 5;
constexpr int32_t CAP_GET_RESONANT_FREQUENCY = 1 << 7;
constexpr int32_t CAP_GET_Q_FACTOR = 1 << 8;

constexpr int32_t kCapabilities = CAP_ON_CALLBACK | CAP_PERFORM_CALLBACK |
                                  CAP_AMPLITUDE_CONTROL | CAP_COMPOSE_EFFECTS |
                                  CAP_GET_RESONANT_FREQUENCY | CAP_GET_Q_FACTOR;

// Android Effect IDs
constexpr int32_t EFFECT_CLICK = 0;
constexpr int32_t EFFECT_DOUBLE_CLICK = 1;
constexpr int32_t EFFECT_TICK = 2;
constexpr int32_t EFFECT_THUD = 3;
constexpr int32_t EFFECT_POP = 4;
constexpr int32_t EFFECT_HEAVY_CLICK = 5;
constexpr int32_t EFFECT_TEXTURE_TICK = 21;

// Android CompositePrimitive IDs
constexpr int32_t PRIMITIVE_CLICK = 1;
constexpr int32_t PRIMITIVE_THUD = 2;
constexpr int32_t PRIMITIVE_SPIN = 3;
constexpr int32_t PRIMITIVE_QUICK_RISE = 4;
constexpr int32_t PRIMITIVE_SLOW_RISE = 5;
constexpr int32_t PRIMITIVE_QUICK_FALL = 6;
constexpr int32_t PRIMITIVE_LIGHT_TICK = 7;
constexpr int32_t PRIMITIVE_LOW_TICK = 8;

struct CompositeStep {
    int32_t delayMs;
    int32_t primitive;
    float scale;
};

static bool writeSysfs(const std::string &path, const std::string &val) {
    int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = write(fd, val.c_str(), val.size());
    close(fd);
    return n >= 0;
}

static bool readSysfsInt(const std::string &path, int32_t &out) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64] = {};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    out = static_cast<int32_t>(strtol(buf, nullptr, 0));
    return true;
}

static std::string findAw8697Sysfs() {
    if (access("/sys/bus/i2c/devices/2-005a/activate", W_OK) == 0) {
        return "/sys/bus/i2c/devices/2-005a";
    }
    DIR *dir = opendir("/sys/bus/i2c/devices");
    if (!dir) return "/sys/bus/i2c/devices/2-005a";
    struct dirent *de;
    while ((de = readdir(dir)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        std::string base = std::string("/sys/bus/i2c/devices/") + de->d_name;
        if (access((base + "/activate").c_str(), F_OK) == 0 &&
            access((base + "/ram_vbat_comp").c_str(), F_OK) == 0) {
            closedir(dir);
            return base;
        }
    }
    closedir(dir);
    return "/sys/bus/i2c/devices/2-005a";
}

static void fireCallback(AIBinder *cb) {
    if (!cb) return;
    if (g_cbClass) {
        AIBinder_associateClass(cb, g_cbClass);
    }
    AParcel *in = nullptr;
    if (AIBinder_prepareTransaction(cb, &in) == STATUS_OK && in) {
        AParcel *out = nullptr;
        AIBinder_transact(cb, FIRST_CALL_TRANSACTION + 0, &in, &out, FLAG_ONEWAY);
        if (out) AParcel_delete(out);
    }
    AIBinder_decStrong(cb);
}

class Aw8697Vibrator {
  public:
    Aw8697Vibrator() : sysfs_(findAw8697Sysfs()), currentGain_(0x80), seq_(0) {
        writeSysfs(sysfs_ + "/ram_vbat_comp", "0");
        writeSysfs(sysfs_ + "/auto_boost", "1");
        writeSysfs(sysfs_ + "/activate", "0");
        int32_t f0Raw = 1700;
        if (readSysfsInt(sysfs_ + "/f0", f0Raw) && f0Raw > 500 && f0Raw < 4000) {
            resonantFreqHz_ = static_cast<float>(f0Raw) / 10.0f;
        } else {
            resonantFreqHz_ = 170.0f;
        }
        fprintf(stderr, "umi-vibrator-hal: AW8697 LRA at %s (f0=%.1f Hz)\n",
                sysfs_.c_str(), resonantFreqHz_);
    }

    ~Aw8697Vibrator() {
        cancelAsync();
        writeSysfs(sysfs_ + "/activate", "0");
    }

    float getResonantFrequency() const { return resonantFreqHz_; }

    void setAmplitude(float amplitude) {
        std::lock_guard<std::mutex> lk(hwLock_);
        float clamped = std::max(0.01f, std::min(1.0f, amplitude));
        uint8_t gain = static_cast<uint8_t>(std::lround(clamped * 128.0f));
        if (gain < 0x08) gain = 0x08;
        if (gain > 0x80) gain = 0x80;
        currentGain_ = gain;
        char buf[16];
        snprintf(buf, sizeof(buf), "0x%02x", gain);
        writeSysfs(sysfs_ + "/gain", buf);
    }

    void off() {
        cancelAsync();
        std::lock_guard<std::mutex> lk(hwLock_);
        writeSysfs(sysfs_ + "/activate", "0");
    }

    void on(int32_t timeoutMs, AIBinder *callback) {
        cancelAsync();
        if (timeoutMs <= 0) {
            if (callback) fireCallback(callback);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(hwLock_);
            char gbuf[16];
            snprintf(gbuf, sizeof(gbuf), "0x%02x", currentGain_);
            writeSysfs(sysfs_ + "/gain", gbuf);
            writeSysfs(sysfs_ + "/duration", std::to_string(timeoutMs));
            writeSysfs(sysfs_ + "/activate", "1");
        }
        uint64_t mySeq = seq_.load();
        if (callback) {
            std::thread([this, timeoutMs, callback, mySeq]() {
                std::unique_lock<std::mutex> lk(cvLock_);
                cv_.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                             [this, mySeq]() { return seq_.load() != mySeq; });
                if (seq_.load() == mySeq) {
                    fireCallback(callback);
                } else {
                    AIBinder_decStrong(callback);
                }
            }).detach();
        }
    }

    int32_t perform(int32_t effect, int8_t strength, AIBinder *callback) {
        cancelAsync();
        int32_t index = 1;
        int32_t durationMs = 15;
        bool doublePulse = false;

        switch (effect) {
            case EFFECT_CLICK:
                index = 1;
                durationMs = 15;
                break;
            case EFFECT_DOUBLE_CLICK:
                index = 1;
                durationMs = 80;
                doublePulse = true;
                break;
            case EFFECT_TICK:
            case EFFECT_TEXTURE_TICK:
                index = 2;
                durationMs = 10;
                break;
            case EFFECT_THUD:
                index = 4;
                durationMs = 25;
                break;
            case EFFECT_POP:
                index = 3;
                durationMs = 18;
                break;
            case EFFECT_HEAVY_CLICK:
                index = 5;
                durationMs = 25;
                break;
            default:
                if (callback) AIBinder_decStrong(callback);
                return -1;
        }

        uint8_t gain = 0x5c; // MEDIUM
        if (strength == 0) gain = 0x38;      // LIGHT
        else if (strength >= 2) gain = 0x80; // STRONG

        uint64_t mySeq = seq_.load();
        if (doublePulse) {
            triggerRamEffect(index, gain, 15);
            std::thread([this, index, gain, callback, mySeq]() {
                std::unique_lock<std::mutex> lk(cvLock_);
                if (!cv_.wait_for(lk, std::chrono::milliseconds(55),
                                  [this, mySeq]() { return seq_.load() != mySeq; })) {
                    triggerRamEffect(index, gain, 15);
                    cv_.wait_for(lk, std::chrono::milliseconds(25),
                                 [this, mySeq]() { return seq_.load() != mySeq; });
                }
                if (callback) {
                    if (seq_.load() == mySeq) fireCallback(callback);
                    else AIBinder_decStrong(callback);
                }
            }).detach();
        } else {
            triggerRamEffect(index, gain, durationMs);
            if (callback) {
                std::thread([this, durationMs, callback, mySeq]() {
                    std::unique_lock<std::mutex> lk(cvLock_);
                    cv_.wait_for(lk, std::chrono::milliseconds(durationMs),
                                 [this, mySeq]() { return seq_.load() != mySeq; });
                    if (seq_.load() == mySeq) fireCallback(callback);
                    else AIBinder_decStrong(callback);
                }).detach();
            }
        }
        return durationMs;
    }

    int32_t getPrimitiveDuration(int32_t primitive) const {
        switch (primitive) {
            case PRIMITIVE_CLICK: return 15;
            case PRIMITIVE_THUD: return 25;
            case PRIMITIVE_SPIN: return 30;
            case PRIMITIVE_QUICK_RISE: return 40;
            case PRIMITIVE_SLOW_RISE: return 60;
            case PRIMITIVE_QUICK_FALL: return 35;
            case PRIMITIVE_LIGHT_TICK: return 10;
            case PRIMITIVE_LOW_TICK: return 12;
            default: return -1;
        }
    }

    void compose(std::vector<CompositeStep> steps, AIBinder *callback) {
        cancelAsync();
        uint64_t mySeq = seq_.load();
        std::thread([this, steps = std::move(steps), callback, mySeq]() {
            for (const auto &s : steps) {
                if (s.delayMs > 0) {
                    std::unique_lock<std::mutex> lk(cvLock_);
                    if (cv_.wait_for(lk, std::chrono::milliseconds(s.delayMs),
                                     [this, mySeq]() { return seq_.load() != mySeq; })) {
                        break;
                    }
                }
                if (seq_.load() != mySeq) break;
                int32_t dur = getPrimitiveDuration(s.primitive);
                if (dur <= 0) dur = 15;
                int32_t idx = (s.primitive == PRIMITIVE_LIGHT_TICK || s.primitive == PRIMITIVE_LOW_TICK) ? 2 : 1;
                float sc = std::max(0.05f, std::min(1.0f, s.scale));
                uint8_t gain = static_cast<uint8_t>(std::lround(sc * 128.0f));
                if (gain < 0x10) gain = 0x10;
                if (gain > 0x80) gain = 0x80;
                triggerRamEffect(idx, gain, dur);

                std::unique_lock<std::mutex> lk(cvLock_);
                if (cv_.wait_for(lk, std::chrono::milliseconds(dur),
                                 [this, mySeq]() { return seq_.load() != mySeq; })) {
                    break;
                }
            }
            if (callback) {
                if (seq_.load() == mySeq) fireCallback(callback);
                else AIBinder_decStrong(callback);
            }
        }).detach();
    }

  private:
    void cancelAsync() {
        seq_.fetch_add(1);
        cv_.notify_all();
    }

    void triggerRamEffect(int32_t index, uint8_t gain, int32_t fallbackMs) {
        std::lock_guard<std::mutex> lk(hwLock_);
        char gbuf[16];
        snprintf(gbuf, sizeof(gbuf), "0x%02x", gain);
        writeSysfs(sysfs_ + "/gain", gbuf);
        writeSysfs(sysfs_ + "/index", std::to_string(index));
        writeSysfs(sysfs_ + "/duration", std::to_string(fallbackMs));
        writeSysfs(sysfs_ + "/activate", "1");
    }

    std::string sysfs_;
    uint8_t currentGain_;
    float resonantFreqHz_;
    std::mutex hwLock_;
    std::mutex cvLock_;
    std::condition_variable cv_;
    std::atomic<uint64_t> seq_;
};

static binder_status_t writeOk(AParcel *out) {
    return AParcel_writeStatusHeader(out, AStatus_newOk());
}

static binder_status_t writeUnsupported(AParcel *out) {
    AStatus *st = AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    binder_status_t rc = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return rc;
}

static binder_status_t writeIllegalArg(AParcel *out) {
    AStatus *st = AStatus_fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    binder_status_t rc = AParcel_writeStatusHeader(out, st);
    AStatus_delete(st);
    return rc;
}

static void *onCreate(void *args) { return args; }
static void onDestroy(void *userData) { delete static_cast<Aw8697Vibrator *>(userData); }

static binder_status_t onTransact(AIBinder *binder, transaction_code_t code,
                                  const AParcel *in, AParcel *out) {
    auto *vib = static_cast<Aw8697Vibrator *>(AIBinder_getUserData(binder));
    if (!vib) return STATUS_BAD_VALUE;

    switch (code) {
        case TX_GET_CAPABILITIES: {
            writeOk(out);
            return AParcel_writeInt32(out, kCapabilities);
        }
        case TX_OFF: {
            vib->off();
            return writeOk(out);
        }
        case TX_ON: {
            int32_t timeoutMs = 0;
            AIBinder *cb = nullptr;
            AParcel_readInt32(in, &timeoutMs);
            AParcel_readStrongBinder(in, &cb);
            vib->on(timeoutMs, cb);
            return writeOk(out);
        }
        case TX_PERFORM: {
            int32_t effect = 0;
            int8_t strength = 1;
            AIBinder *cb = nullptr;
            AParcel_readInt32(in, &effect);
            AParcel_readByte(in, &strength);
            AParcel_readStrongBinder(in, &cb);
            int32_t ms = vib->perform(effect, strength, cb);
            if (ms < 0) return writeUnsupported(out);
            writeOk(out);
            return AParcel_writeInt32(out, ms);
        }
        case TX_GET_SUPPORTED_EFFECTS: {
            static const int32_t kEffects[] = {
                EFFECT_CLICK, EFFECT_DOUBLE_CLICK, EFFECT_TICK,
                EFFECT_THUD, EFFECT_POP, EFFECT_HEAVY_CLICK, EFFECT_TEXTURE_TICK
            };
            writeOk(out);
            return AParcel_writeInt32Array(out, kEffects, sizeof(kEffects) / sizeof(kEffects[0]));
        }
        case TX_SET_AMPLITUDE: {
            float amp = 1.0f;
            AParcel_readFloat(in, &amp);
            if (amp <= 0.0f || amp > 1.0f || std::isnan(amp)) {
                return writeIllegalArg(out);
            }
            vib->setAmplitude(amp);
            return writeOk(out);
        }
        case TX_SET_EXTERNAL_CONTROL: {
            return writeUnsupported(out);
        }
        case TX_GET_COMPOSITION_DELAY_MAX: {
            writeOk(out);
            return AParcel_writeInt32(out, 1000);
        }
        case TX_GET_COMPOSITION_SIZE_MAX: {
            writeOk(out);
            return AParcel_writeInt32(out, 16);
        }
        case TX_GET_SUPPORTED_PRIMITIVES: {
            static const int32_t kPrims[] = {
                PRIMITIVE_CLICK, PRIMITIVE_THUD, PRIMITIVE_SPIN,
                PRIMITIVE_QUICK_RISE, PRIMITIVE_SLOW_RISE, PRIMITIVE_QUICK_FALL,
                PRIMITIVE_LIGHT_TICK, PRIMITIVE_LOW_TICK
            };
            writeOk(out);
            return AParcel_writeInt32Array(out, kPrims, sizeof(kPrims) / sizeof(kPrims[0]));
        }
        case TX_GET_PRIMITIVE_DURATION: {
            int32_t prim = 0;
            AParcel_readInt32(in, &prim);
            int32_t dur = vib->getPrimitiveDuration(prim);
            if (dur < 0) return writeUnsupported(out);
            writeOk(out);
            return AParcel_writeInt32(out, dur);
        }
        case TX_COMPOSE: {
            int32_t count = 0;
            if (AParcel_readInt32(in, &count) != STATUS_OK || count < 0 || count > 64) {
                return writeIllegalArg(out);
            }
            std::vector<CompositeStep> steps;
            steps.reserve(count);
            for (int32_t i = 0; i < count; i++) {
                int32_t nonNull = 0;
                AParcel_readInt32(in, &nonNull);
                if (!nonNull) continue;
                int32_t startPos = AParcel_getDataPosition(in);
                int32_t parcelableSize = 0;
                AParcel_readInt32(in, &parcelableSize);
                CompositeStep s{0, PRIMITIVE_CLICK, 1.0f};
                if (parcelableSize >= 12) {
                    AParcel_readInt32(in, &s.delayMs);
                    AParcel_readInt32(in, &s.primitive);
                    AParcel_readFloat(in, &s.scale);
                }
                if (parcelableSize > 0) {
                    AParcel_setDataPosition(in, startPos + parcelableSize);
                }
                steps.push_back(s);
            }
            AIBinder *cb = nullptr;
            AParcel_readStrongBinder(in, &cb);
            vib->compose(std::move(steps), cb);
            return writeOk(out);
        }
        case TX_GET_SUPPORTED_ALWAYS_ON_EFFECTS: {
            writeOk(out);
            return AParcel_writeInt32Array(out, nullptr, 0);
        }
        case TX_ALWAYS_ON_ENABLE:
        case TX_ALWAYS_ON_DISABLE:
        case TX_GET_FREQUENCY_RESOLUTION:
        case TX_GET_FREQUENCY_MINIMUM:
        case TX_GET_BANDWIDTH_AMPLITUDE_MAP:
        case TX_GET_PWLE_PRIMITIVE_DURATION_MAX:
        case TX_GET_PWLE_COMPOSITION_SIZE_MAX:
        case TX_GET_SUPPORTED_BRAKING:
        case TX_COMPOSE_PWLE: {
            return writeUnsupported(out);
        }
        case TX_GET_RESONANT_FREQUENCY: {
            writeOk(out);
            return AParcel_writeFloat(out, vib->getResonantFrequency());
        }
        case TX_GET_Q_FACTOR: {
            writeOk(out);
            return AParcel_writeFloat(out, 15.0f);
        }
        case TX_GET_INTERFACE_VERSION: {
            writeOk(out);
            return AParcel_writeInt32(out, kInterfaceVersion);
        }
        case TX_GET_INTERFACE_HASH: {
            writeOk(out);
            return AParcel_writeString(out, kInterfaceHash, strlen(kInterfaceHash));
        }
        default:
            return STATUS_UNKNOWN_TRANSACTION;
    }
}

} // namespace

int main() {
    void *lib = dlopen("libbinder_ndk.so", RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "umi-vibrator-hal: dlopen(libbinder_ndk.so) failed: %s\n", dlerror());
        return 1;
    }
    using SetMaxThreadsFn = bool (*)(uint32_t);
    using StartPoolFn = void (*)();
    using JoinPoolFn = void (*)();
    using AddServiceFn = binder_status_t (*)(AIBinder *, const char *);

    auto setMaxThreads = reinterpret_cast<SetMaxThreadsFn>(
        dlsym(lib, "ABinderProcess_setThreadPoolMaxThreadCount"));
    auto startPool = reinterpret_cast<StartPoolFn>(
        dlsym(lib, "ABinderProcess_startThreadPool"));
    auto joinPool = reinterpret_cast<JoinPoolFn>(
        dlsym(lib, "ABinderProcess_joinThreadPool"));
    auto addService = reinterpret_cast<AddServiceFn>(
        dlsym(lib, "AServiceManager_addService"));

    if (!setMaxThreads || !startPool || !joinPool || !addService) {
        fprintf(stderr, "umi-vibrator-hal: missing libbinder_ndk symbols\n");
        return 1;
    }

    setMaxThreads(2);
    startPool();

    g_cbClass = AIBinder_Class_define(
        kCallbackDescriptor,
        [](void *a) -> void * { return a; },
        [](void *) {},
        [](AIBinder *, transaction_code_t, const AParcel *, AParcel *) -> binder_status_t {
            return STATUS_UNKNOWN_TRANSACTION;
        });

    AIBinder_Class *clazz = AIBinder_Class_define(
        kInterfaceDescriptor, onCreate, onDestroy, onTransact);
    if (!clazz) {
        fprintf(stderr, "umi-vibrator-hal: AIBinder_Class_define failed\n");
        return 1;
    }

    auto *vib = new Aw8697Vibrator();
    AIBinder *binder = AIBinder_new(clazz, vib);
    if (!binder) {
        fprintf(stderr, "umi-vibrator-hal: AIBinder_new failed\n");
        delete vib;
        return 1;
    }

    const char *svcName = getenv("VIBRATOR_SERVICE_NAME");
    if (!svcName || !svcName[0]) svcName = kDefaultServiceName;

    binder_status_t st = addService(binder, svcName);
    if (st != STATUS_OK) {
        fprintf(stderr, "umi-vibrator-hal: AServiceManager_addService(%s) failed: %d\n",
                svcName, st);
        AIBinder_decStrong(binder);
        return 1;
    }
    fprintf(stderr, "umi-vibrator-hal: registered %s\n", svcName);

    joinPool();
    AIBinder_decStrong(binder);
    return 0;
}
