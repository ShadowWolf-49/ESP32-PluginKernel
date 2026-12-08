/**
 * @file plugin_kernel_nano.cpp
 * @brief TIER 2 OVERLAY: Upgrades `Pico` -> `Nano` (`ESP32-PluginKernelNano`).
 *
 * @details
 * Welcome to Tier 2 (`Nano`), the hardware-safe field tier of the `pico -> nano -> edge -> lite -> hub` ladder!
 * Dropping this file into your sketch folder automatically upgrades your kernel from `Pico` to `Nano`:
 * - Expands limits to **`8` plugins / `8` subscribers / `8` hooks / `2` log sinks / `8` boot log lines**,
 *   plus **`8` `remoteOnly` IDs / `4` shared-bus mutexes / `4` tracked ISRs** (`kMaxPins` stays `0`).
 * - Overwrites Pico's defaults with Nano's core name, device name, and version once `"nano"` activates
 *   (and stays inactive when `kKernelTier` clamps `kActiveTier` to `1`).
 * - Patches `KernelOps` / `ContextOps` via `replaceOp(...)` so `remoteOnly` flags, lazy bus locks,
 *   and ISR teardown run without removing Pico's base behavior.
 * - Adds **`remoteOnly` Echo Suppression**, **Lazy Shared-Bus GPIO Mutexes**, and **Tracked Pin ISR Cleanup**.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS FOR NANO** — Edit these variables to overwrite Pico's defaults!
 * - **SECTION 2: OVERRIDES OF PICO FUNCTIONS** — Patches `registerEventEmitter`, `isEventRemoteOnly`,
 *   `lockBusPin` / `unlockBusPin`, and ISR lifecycle hooks via `replaceOp(...)`.
 * - **SECTION 3: NEW CAPABILITIES ADDED IN NANO** — Brand-new features introduced at Tier 2
 *   (`shouldSuppressUpstreamEvent`, `ScopedBusLock`, and `getTrackedIsrCount`).
 */

#include "plugin_kernel.hpp"
#include <type_traits>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS FOR NANO (Overwrites Pico Defaults)
// ============================================================================

/** @brief Overwrites Pico's `kPicoCoreName` once `"nano"` activates. */
constexpr const char* kNanoCoreName    = "ESP32-PluginKernelNano";
/** @brief Overwrites Pico's `kPicoDefaultName` once `"nano"` activates. */
constexpr const char* kNanoDefaultName = "ESP32-Nano";
/** @brief Semantic major version applied when `"nano"` activates. */
constexpr uint8_t     kNanoVerMain     = 3;
/** @brief Semantic minor version applied when `"nano"` activates. */
constexpr uint8_t     kNanoVerMinor    = 0;
/** @brief Semantic patch version applied when `"nano"` activates. */
constexpr uint8_t     kNanoVerStep     = 0;

} // namespace
namespace pk {
namespace {

/** @brief One shared-bus GPIO mutex entry (`G7`). */
struct BusMutexSlot {
    int16_t           gpio  = -1;      ///< Physical GPIO (`-1` = unused slot)
    SemaphoreHandle_t mutex = nullptr; ///< Allocated lazily on first lock
};

/** @brief One tracked hardware interrupt entry (`G8`). */
struct TrackedIsrSlot {
    int16_t         gpio  = -1;      ///< Physical GPIO (`-1` = unused slot)
    PluginManifest* owner = nullptr; ///< Owning plugin manifest (`nullptr` = non-plugin)
};

/** @brief Complete static RAM owned by Nano (`kMaxPins` stays `0` until Edge). */
struct NanoState {
    EventId        remoteOnly[kMaxRemoteOnlyEvents > 0 ? kMaxRemoteOnlyEvents : 1] = {}; ///< `G6` IDs
    uint8_t        remoteOnlyCount                                                 = 0;
    BusMutexSlot   busMutexes[kMaxBusMutexes > 0 ? kMaxBusMutexes : 1]             = {}; ///< `G7` locks
    TrackedIsrSlot trackedIsrs[kMaxTrackedIsrs > 0 ? kMaxTrackedIsrs : 1]          = {}; ///< `G8` ISRs
};

/** @brief 1-byte placeholder when `kEnableNanoFeatures == false`. */
struct EmptyNano {};

/** @brief Active Nano storage, stripped when `kActiveTier` is clamped to Pico. */
std::conditional_t<kEnableNanoFeatures, NanoState, EmptyNano> s_nano;

/** @brief Previous `registerEventEmitter` replaced by Nano (`G6`). */
EventId (*s_prevRegisterEventEmitter)(const char*, bool) = nullptr;
/** @brief Previous `releaseAllPins` replaced by Nano (`G8`). */
void (*s_prevReleaseAllPins)(PluginManifest*) = nullptr;
/** @brief Previous `attachPinISR` replaced by Nano (`G8`). */
bool (*s_prevAttachPinISR)(PluginManifest*, int16_t, int, PinIsrFn, void*, const char*) = nullptr;
/** @brief Previous `detachPinISR` replaced by Nano (`G8`). */
void (*s_prevDetachPinISR)(PluginManifest*, int16_t) = nullptr;

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Records `id` in `s_nano.remoteOnly` if not already present (`G6`).
 * @param id Numeric `EventId` to keep local instead of echoing upstream.
 */
void markEventRemoteOnly(EventId id) {
    if constexpr (kEnableNanoFeatures) {
        if (id == kInvalidEvent) return;
        for (uint8_t i = 0; i < s_nano.remoteOnlyCount; ++i) {
            if (s_nano.remoteOnly[i] == id) return;
        }
        if (s_nano.remoteOnlyCount >= kMaxRemoteOnlyEvents) {
            writeLog("WARN", "nano", "remoteOnly table full (%u)",
                     static_cast<unsigned>(kMaxRemoteOnlyEvents));
            return;
        }
        s_nano.remoteOnly[s_nano.remoteOnlyCount++] = id;
    } else {
        (void)id;
    }
}

/**
 * @brief Finds an existing bus mutex slot for `gpio`, or creates one lazily (`G7`).
 * @param gpio Shared-bus GPIO number.
 * @return Valid `SemaphoreHandle_t`, or `nullptr` if invalid, full, or OOM.
 */
SemaphoreHandle_t getOrCreateBusMutex(int16_t gpio) {
    if constexpr (kEnableNanoFeatures) {
        if (!isValidGpio(gpio, false)) return nullptr;
        int freeIdx = -1;
        for (size_t i = 0; i < kMaxBusMutexes; ++i) {
            if (s_nano.busMutexes[i].gpio == gpio) {
                if (!s_nano.busMutexes[i].mutex) {
                    s_nano.busMutexes[i].mutex = xSemaphoreCreateMutex();
                }
                return s_nano.busMutexes[i].mutex;
            }
            if (s_nano.busMutexes[i].gpio < 0 && freeIdx < 0) freeIdx = static_cast<int>(i);
        }
        if (freeIdx < 0) {
            writeLog("WARN", "nano", "Bus mutex table full (%u)",
                     static_cast<unsigned>(kMaxBusMutexes));
            return nullptr;
        }
        s_nano.busMutexes[freeIdx].gpio  = gpio;
        s_nano.busMutexes[freeIdx].mutex = xSemaphoreCreateMutex();
        return s_nano.busMutexes[freeIdx].mutex;
    }
    return nullptr;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF PICO FUNCTIONS (Patched via replaceOp)
// ============================================================================

/**
 * @brief Overwrites Pico's `registerEventEmitter` so `remoteOnly` is remembered (`G6`).
 * @param eventName Event name passed to the previous emitter.
 * @param remoteOnly True to flag the resolved `EventId` as local-only.
 * @return Resolved `EventId`, or `kInvalidEvent`.
 */
EventId nanoRegisterEventEmitter(const char* eventName, bool remoteOnly) {
    const EventId id = s_prevRegisterEventEmitter
                           ? s_prevRegisterEventEmitter(eventName, remoteOnly)
                           : findEventId(eventName);
    if (remoteOnly && id != kInvalidEvent) markEventRemoteOnly(id);
    return id;
}

/**
 * @brief Overwrites Pico's `false` stub with `G6` lookup.
 * @param id Numeric `EventId`.
 * @return True if `id` was marked `remoteOnly`.
 */
bool nanoIsEventRemoteOnly(EventId id) {
    if constexpr (kEnableNanoFeatures) {
        if (id == kInvalidEvent) return false;
        for (uint8_t i = 0; i < s_nano.remoteOnlyCount; ++i) {
            if (s_nano.remoteOnly[i] == id) return true;
        }
    }
    return false;
}

/**
 * @brief Overwrites Pico's no-op `lockBusPin` with a real FreeRTOS mutex (`G7`).
 * @param gpio Shared-bus GPIO number.
 * @param timeout Maximum wait in FreeRTOS ticks.
 * @return True if acquired; false if invalid, full, or timed out.
 */
bool nanoLockBusPin(int16_t gpio, TickType_t timeout) {
    SemaphoreHandle_t mtx = getOrCreateBusMutex(gpio);
    if (!mtx) return false;
    return xSemaphoreTake(mtx, timeout) == pdTRUE;
}

/**
 * @brief Overwrites Pico's no-op `unlockBusPin` (`G7`).
 * @param gpio Shared-bus GPIO number.
 */
void nanoUnlockBusPin(int16_t gpio) {
    if constexpr (kEnableNanoFeatures) {
        for (size_t i = 0; i < kMaxBusMutexes; ++i) {
            if (s_nano.busMutexes[i].gpio == gpio && s_nano.busMutexes[i].mutex) {
                xSemaphoreGive(s_nano.busMutexes[i].mutex);
                return;
            }
        }
    } else {
        (void)gpio;
    }
}

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Overwrites `attachPinISR` to record active interrupts for cleanup (`G8`).
 * @details Edge later wraps this slot with `prevOut`, claiming the pin before calling Nano.
 */
bool nanoAttachPinISR(PluginManifest* owner, int16_t gpio, int mode,
                      PinIsrFn isrFn, void* arg, const char* purpose) {
    if constexpr (kEnableNanoFeatures) {
        if (!isValidGpio(gpio, false) || !isrFn) return false;

        int slotIdx = -1;
        for (size_t i = 0; i < kMaxTrackedIsrs; ++i) {
            if (s_nano.trackedIsrs[i].gpio == gpio) { slotIdx = static_cast<int>(i); break; }
            if (s_nano.trackedIsrs[i].gpio < 0 && slotIdx < 0) slotIdx = static_cast<int>(i);
        }
        if (slotIdx < 0) {
            writeLog("WARN", "nano", "Tracked ISR table full (%u)",
                     static_cast<unsigned>(kMaxTrackedIsrs));
            return false;
        }

        const bool ok = s_prevAttachPinISR
                            ? s_prevAttachPinISR(owner, gpio, mode, isrFn, arg, purpose)
                            : false;
        if (!ok) return false;

        s_nano.trackedIsrs[slotIdx].gpio  = gpio;
        s_nano.trackedIsrs[slotIdx].owner = owner;
        return true;
    }
    return false;
}

/**
 * @brief Overwrites `detachPinISR` to clear the tracked slot and detach the pin (`G8`).
 */
void nanoDetachPinISR(PluginManifest* owner, int16_t gpio) {
    if constexpr (kEnableNanoFeatures) {
        for (size_t i = 0; i < kMaxTrackedIsrs; ++i) {
            if (s_nano.trackedIsrs[i].gpio == gpio) {
                s_nano.trackedIsrs[i].gpio  = -1;
                s_nano.trackedIsrs[i].owner = nullptr;
                break;
            }
        }
    }
    if (s_prevDetachPinISR) s_prevDetachPinISR(owner, gpio);
}

/**
 * @brief Overwrites `releaseAllPins` so plugin stop detaches all ISRs it owned (`G8`).
 */
void nanoReleaseAllPins(PluginManifest* owner) {
    if constexpr (kEnableNanoFeatures) {
        for (size_t i = 0; i < kMaxTrackedIsrs; ++i) {
            if (s_nano.trackedIsrs[i].gpio >= 0 && s_nano.trackedIsrs[i].owner == owner) {
                const int16_t pin = s_nano.trackedIsrs[i].gpio;
                s_nano.trackedIsrs[i].gpio  = -1;
                s_nano.trackedIsrs[i].owner = nullptr;
                if (s_prevDetachPinISR) s_prevDetachPinISR(owner, pin);
            }
        }
    }
    if (s_prevReleaseAllPins) s_prevReleaseAllPins(owner);
}

} // namespace
} // namespace pk
namespace pk {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED IN NANO
// ============================================================================

/**
 * @brief Tells a transport plugin whether `id` should stay local instead of crossing a link (`G6`).
 * @param id Numeric `EventId`.
 * @return True if upstream bridges should suppress forwarding `id`.
 */
inline bool shouldSuppressUpstreamEvent(EventId id) {
    return isEventRemoteOnly(id);
}

/**
 * @brief RAII helper that locks a shared-bus GPIO on entry and unlocks on scope exit (`G7`).
 * @details Prevents forgotten `unlockBusPin(...)` calls on early `return` paths.
 */
class ScopedBusLock {
public:
    /**
     * @brief Acquires the shared-bus mutex for `gpio`.
     * @param gpio Shared-bus GPIO number.
     * @param timeout Maximum wait in FreeRTOS ticks.
     */
    explicit ScopedBusLock(int16_t gpio, TickType_t timeout = portMAX_DELAY)
        : m_gpio(gpio), m_locked(lockBusPin(gpio, timeout)) {}

    /** @brief Releases the mutex if acquired. */
    ~ScopedBusLock() {
        if (m_locked) unlockBusPin(m_gpio);
    }

    ScopedBusLock(const ScopedBusLock&)            = delete;
    ScopedBusLock& operator=(const ScopedBusLock&) = delete;

    /** @brief Returns true when the lock was acquired. */
    bool locked() const { return m_locked; }

private:
    int16_t m_gpio;
    bool    m_locked;
};

/**
 * @brief Counts how many GPIO interrupts are currently tracked by Nano (`G8`).
 * @return Active tracked ISR count (`0..kMaxTrackedIsrs`).
 */
size_t getTrackedIsrCount() {
    if constexpr (kEnableNanoFeatures) {
        size_t count = 0;
        for (size_t i = 0; i < kMaxTrackedIsrs; ++i) {
            if (s_nano.trackedIsrs[i].gpio >= 0) ++count;
        }
        return count;
    }
    return 0;
}

} // namespace pk
namespace pk {
namespace {

/**
 * @brief Installs Nano's overrides when `"nano"` activates (skipped if `kActiveTier < 2`).
 * @param ops Kernel dispatch table owned by Pico.
 * @param ctxOps `PluginContext` dispatch table owned by Pico.
 */
void applyNanoTier(KernelOps& ops, ContextOps& ctxOps) {
    kernel.version = PluginVersion(kNanoVerMain, kNanoVerMinor, kNanoVerStep);

    replaceOp(ops.registerEventEmitter, &nanoRegisterEventEmitter, &s_prevRegisterEventEmitter);
    replaceOp(ops.isEventRemoteOnly,    &nanoIsEventRemoteOnly);
    replaceOp(ops.lockBusPin,           &nanoLockBusPin);
    replaceOp(ops.unlockBusPin,         &nanoUnlockBusPin);

    replaceOp(ctxOps.attachPinISR,      &nanoAttachPinISR,   &s_prevAttachPinISR);
    replaceOp(ctxOps.detachPinISR,      &nanoDetachPinISR,   &s_prevDetachPinISR);
    replaceOp(ctxOps.releaseAllPins,    &nanoReleaseAllPins, &s_prevReleaseAllPins);
}

/** @brief Tier 2 descriptor (`requiresExt = "pico"`, `isTier = true`). */
const KernelExtension kNanoTierExt = {
    "nano",
    "pico",
    true,
    KernelTier::NANO,
    kNanoCoreName,
    kNanoDefaultName,
    &applyNanoTier,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr
};

/** @brief Registers `"nano"` before `kernel.start()` runs. */
struct NanoAutoRegister {
    NanoAutoRegister() { registerKernelExtension(kNanoTierExt); }
};
NanoAutoRegister s_nanoAutoRegister;

} // namespace
} // namespace pk
