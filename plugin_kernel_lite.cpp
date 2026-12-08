/**
 * @file plugin_kernel_lite.cpp
 * @brief TIER 4 OVERLAY: Upgrades `Edge` -> `Lite` (`ESP32-PluginKernelLite`).
 *
 * @details
 * Welcome to Tier 4 (`Lite`), the real-time tier of the `pico -> nano -> edge -> lite -> hub` ladder!
 * Dropping this file into your sketch folder automatically upgrades your kernel from `Edge` to `Lite`:
 * - Expands limits to **`16` plugins / `32` subscribers / `20` hooks / `24` GPIO pins / `32` settings / `24` telemetry items / `12` boot log lines / `24` async event slots**.
 * - Overwrites Edge's defaults with Lite's core name, device name, and version once `"lite"` activates
 *   (missing `plugin_kernel_edge.cpp` fails at compile time; a manual `kKernelTier < 4` clamp leaves Lite inactive).
 * - Chains `postEvent`, lifecycle, and `setSettingFromString` via `prevOut` to queue events and trigger optional NVS hooks.
 * - Adds **Async FreeRTOS Event Dispatch** (`pk_lite_evt` + `IRAM_ATTR` `postEventFromISR`) and **Opportunistic Persistence Hooks** (`storage.load` / `storage.save`).
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS FOR LITE** — Edit these variables to overwrite Edge's defaults!
 * - **SECTION 2: OVERRIDES OF EDGE FUNCTIONS** — Patches `postEvent`, `postEventFromISR`,
 *   `beginAllPlugins` / `endAllPlugins`, and `setSettingFromString` via `replaceOp(...)`.
 * - **SECTION 3: NEW CAPABILITIES ADDED IN LITE** — Brand-new features introduced at Tier 4
 *   (worker startup/shutdown, `getPendingEventCount`, and `getLiteEventTaskHandle`).
 */

#include "plugin_kernel.hpp"
#include <type_traits>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS FOR LITE (Overwrites Edge Defaults)
// ============================================================================

/** @brief Overwrites Edge's `kEdgeCoreName` once `"lite"` activates. */
constexpr const char* kLiteCoreName       = "ESP32-PluginKernelLite";
/** @brief Overwrites Edge's `kEdgeDefaultName` once `"lite"` activates. */
constexpr const char* kLiteDefaultName    = "ESP32-Lite";
/** @brief Semantic major version applied when `"lite"` activates. */
constexpr uint8_t     kLiteVerMain        = 3;
/** @brief Semantic minor version applied when `"lite"` activates. */
constexpr uint8_t     kLiteVerMinor       = 0;
/** @brief Semantic patch version applied when `"lite"` activates. */
constexpr uint8_t     kLiteVerStep        = 0;

/** @brief Stack size in bytes for the `pk_lite_evt` worker task (`G15`). */
constexpr uint32_t    kLiteEventTaskStack = 3072;
/** @brief FreeRTOS priority for `pk_lite_evt` (`G15`). */
constexpr UBaseType_t kLiteEventTaskPrio  = 6;
/** @brief Preferred CPU core (`resolveCore` clamps on single-core chips). */
constexpr BaseType_t  kLiteEventTaskCore  = 1;
/** @brief Calls `storage.save` after post-boot setting updates when true (`G16`). */
constexpr bool        kLiteAutoSaveNvs    = true;

} // namespace
namespace pk {
namespace {

/** @brief Static handles and flags owned by Lite (`G15` + `G16`). */
struct LiteState {
    QueueHandle_t eventQueue        = nullptr; ///< Holds queued `Event` items (`kEventQueueLen`)
    TaskHandle_t  eventTask         = nullptr; ///< Worker handle for `pk_lite_evt`
    bool          bootComplete      = false;   ///< Blocks `storage.save` during initial load
    bool          storageLoadedOnce = false;   ///< Prevents `reconcile()` wakes from reloading flash
};

/** @brief 1-byte placeholder when `kEnableLiteFeatures == false`. */
struct EmptyLite {};

/** @brief Active Lite storage, stripped when `kActiveTier` is clamped below `4`. */
std::conditional_t<kEnableLiteFeatures, LiteState, EmptyLite> s_lite;

/** @brief Previous `beginAllPlugins` (Edge's `G11` boot pass). */
esp_err_t (*s_prevBeginAllPlugins)() = nullptr;
/** @brief Previous `endAllPlugins` (Edge's dependant-safe teardown). */
esp_err_t (*s_prevEndAllPlugins)() = nullptr;
/** @brief Previous `postEvent` (Edge's synchronous event delivery). */
bool (*s_prevPostEvent)(EventId, uint32_t, uintptr_t, uint16_t) = nullptr;
/** @brief Previous `setSettingFromString` (Edge's `G12` setting writer). */
bool (*s_prevSetSettingFromString)(const char*, const String&) = nullptr;

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Drains `s_lite.eventQueue` in task context and forwards to `s_prevPostEvent` (`G15`).
 * @details Exits cleanly when `liteStopEventWorker()` sends `id == kInvalidEvent`.
 * @param arg Unused FreeRTOS task parameter (`nullptr`).
 */
void liteEventWorkerTask(void* arg) {
    (void)arg;
    if constexpr (kEnableLiteFeatures) {
        Event evt;
        while (true) {
            if (s_lite.eventQueue != nullptr &&
                xQueueReceive(s_lite.eventQueue, &evt, portMAX_DELAY) == pdTRUE) {
                if (evt.id == kInvalidEvent) break;
                if (s_prevPostEvent) {
                    s_prevPostEvent(evt.id, evt.durationMs, evt.param, evt.sourceTag);
                }
            }
        }
    }
    vTaskDelete(nullptr);
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF EDGE FUNCTIONS (Patched via replaceOp)
// ============================================================================

/**
 * @brief Overwrites synchronous `postEvent` with non-blocking FreeRTOS queueing (`G15`).
 * @details Falls back to `s_prevPostEvent` before the worker queue exists.
 */
bool litePostEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if constexpr (kEnableLiteFeatures) {
        if (id == kInvalidEvent) return false;
        if (s_lite.eventQueue == nullptr) {
            return s_prevPostEvent ? s_prevPostEvent(id, durationMs, param, sourceTag) : false;
        }
        const Event evt{id, durationMs, param, sourceTag};
        if (xQueueSend(s_lite.eventQueue, &evt, 0) != pdTRUE) {
            writeLog("WARN", "lite", "Event queue full (%u)", static_cast<unsigned>(kEventQueueLen));
            return false;
        }
        return true;
    }
    return false;
}

/**
 * @brief Overwrites Pico's `false` stub with interrupt-safe `xQueueSendFromISR` (`G15`).
 * @details Avoids logging inside interrupt context.
 */
bool IRAM_ATTR litePostEventFromISR(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if constexpr (kEnableLiteFeatures) {
        if (id == kInvalidEvent || s_lite.eventQueue == nullptr) return false;
        const Event evt{id, durationMs, param, sourceTag};
        BaseType_t higherWoken = pdFALSE;
        const bool ok = (xQueueSendFromISR(s_lite.eventQueue, &evt, &higherWoken) == pdTRUE);
        if (higherWoken == pdTRUE) portYIELD_FROM_ISR();
        return ok;
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

bool liteStartEventWorker();
void liteStopEventWorker();

/**
 * @brief Starts `pk_lite_evt` (`G15`), boots plugins, and runs `storage.load` once (`G16`).
 * @details Later `kernel.reconcile()` calls also invoke `beginAllPlugins()`; `storageLoadedOnce`
 *          stops a peer joining later from clobbering live settings with old flash values.
 */
esp_err_t liteBeginAllPlugins() {
    if constexpr (kEnableLiteFeatures) {
        liteStartEventWorker();
        const esp_err_t err = s_prevBeginAllPlugins ? s_prevBeginAllPlugins() : ESP_OK;
        if (!s_lite.storageLoadedOnce) {
            s_lite.storageLoadedOnce = true;
            if (hasFunction("storage.load")) {
                callFunction("storage.load");
            }
        }
        s_lite.bootComplete = true;
        return err;
    }
    return ESP_OK;
}

/**
 * @brief Stops plugins in dependant-safe order first, then shuts down `pk_lite_evt` (`G15`).
 */
esp_err_t liteEndAllPlugins() {
    if constexpr (kEnableLiteFeatures) {
        s_lite.bootComplete = false;
        const esp_err_t err = s_prevEndAllPlugins ? s_prevEndAllPlugins() : ESP_OK;
        liteStopEventWorker();
        return err;
    }
    return ESP_OK;
}

/**
 * @brief Triggers `storage.save` after a setting write succeeds post-boot (`G16`).
 * @details A `DENY` setting policy causes `s_prevSetSettingFromString` to return `false`,
 *          so blocked writes never trigger flash persistence.
 */
bool liteSetSettingFromString(const char* fullKey, const String& rawVal) {
    const bool ok = s_prevSetSettingFromString ? s_prevSetSettingFromString(fullKey, rawVal) : false;
    if constexpr (kEnableLiteFeatures) {
        if (ok && kLiteAutoSaveNvs && s_lite.bootComplete && hasFunction("storage.save")) {
            callFunction("storage.save");
        }
    }
    return ok;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED IN LITE
// ============================================================================

/**
 * @brief Allocates `s_lite.eventQueue` and pins `pk_lite_evt` to a valid core (`G15`).
 * @return True if queue and worker task are ready.
 */
bool liteStartEventWorker() {
    if constexpr (kEnableLiteFeatures) {
        if (s_lite.eventQueue == nullptr) {
            s_lite.eventQueue = xQueueCreate(kEventQueueLen, sizeof(Event));
        }
        if (s_lite.eventQueue != nullptr && s_lite.eventTask == nullptr) {
            const BaseType_t core = resolveCore(kLiteEventTaskCore);
            const BaseType_t rc = xTaskCreatePinnedToCore(
                liteEventWorkerTask,
                "pk_lite_evt",
                kLiteEventTaskStack,
                nullptr,
                kLiteEventTaskPrio,
                &s_lite.eventTask,
                core
            );
            if (rc != pdPASS) {
                s_lite.eventTask = nullptr;
                writeLog("WARN", "lite", "Failed to start pk_lite_evt");
                return false;
            }
        }
        return (s_lite.eventQueue != nullptr && s_lite.eventTask != nullptr);
    }
    return false;
}

/**
 * @brief Sends a sentinel `Event` so `pk_lite_evt` exits before deleting the queue (`G15`).
 */
void liteStopEventWorker() {
    if constexpr (kEnableLiteFeatures) {
        if (s_lite.eventQueue != nullptr) {
            const Event sentinel{kInvalidEvent, 0, 0, 0};
            xQueueSend(s_lite.eventQueue, &sentinel, pdMS_TO_TICKS(50));
            vTaskDelay(pdMS_TO_TICKS(10));
            vQueueDelete(s_lite.eventQueue);
            s_lite.eventQueue = nullptr;
            s_lite.eventTask  = nullptr;
        }
    }
}

} // namespace

/**
 * @brief Returns how many events are waiting in Lite's queue (`G15`).
 * @return Pending event count (`0` when inactive or below Lite).
 */
size_t getPendingEventCount() {
    if constexpr (kEnableLiteFeatures) {
        if (s_lite.eventQueue != nullptr) {
            return static_cast<size_t>(uxQueueMessagesWaiting(s_lite.eventQueue));
        }
    }
    return 0;
}

/**
 * @brief Exposes `pk_lite_evt`'s handle for task stack diagnostics (`G15`).
 * @return Task handle, or `nullptr` if not running.
 */
TaskHandle_t getLiteEventTaskHandle() {
    if constexpr (kEnableLiteFeatures) return s_lite.eventTask;
    return nullptr;
}

} // namespace pk
namespace pk {
namespace {

/**
 * @brief Installs Lite's overrides when `"lite"` activates (skipped if `kActiveTier < 4`).
 * @param ops Kernel dispatch table owned by Pico.
 * @param ctxOps `PluginContext` dispatch table owned by Pico.
 */
void applyLiteTier(KernelOps& ops, ContextOps& ctxOps) {
    (void)ctxOps;
    kernel.version = PluginVersion(kLiteVerMain, kLiteVerMinor, kLiteVerStep);

    replaceOp(ops.beginAllPlugins,      &liteBeginAllPlugins,      &s_prevBeginAllPlugins);
    replaceOp(ops.endAllPlugins,        &liteEndAllPlugins,        &s_prevEndAllPlugins);
    replaceOp(ops.postEvent,            &litePostEvent,            &s_prevPostEvent);
    replaceOp(ops.postEventFromISR,     &litePostEventFromISR);
    replaceOp(ops.setSettingFromString, &liteSetSettingFromString, &s_prevSetSettingFromString);
}

/** @brief Tier 4 descriptor (`requiresExt = "edge"`, `isTier = true`). */
const KernelExtension kLiteTierExt = {
    "lite",
    "edge",
    true,
    KernelTier::LITE,
    kLiteCoreName,
    kLiteDefaultName,
    &applyLiteTier,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr
};

/** @brief Registers `"lite"` before `kernel.start()` runs. */
struct LiteAutoRegister {
    LiteAutoRegister() { registerKernelExtension(kLiteTierExt); }
};
LiteAutoRegister s_liteAutoRegister;

} // namespace
} // namespace pk
