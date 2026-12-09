/**
 * @file plugin_kernel.hpp
 * @brief Save 3 API for the 5-tier ESP32-PluginKernel (`pico -> nano -> edge -> lite -> hub`).
 *
 * @details
 * Learner layout:
 * 1. Edit user settings at the top (Part 1).
 * 2. Part 2 enforces the contiguous file chain (`nano -> edge -> lite -> hub`) and computes
 *    the 24 tier-scaled limits (manual `kKernelTier` clamps down cleanly).
 * 3. Part 3 defines `replaceOp(...)` so higher-tier `.cpp` files overwrite function slots
 *    without ever deleting a function without a replacement.
 * 4. Parts 4–10 add types, dispatch tables, tier overlays vs. core extensions, policies,
 *    `PluginContext`, and `kernel`.
 */

#pragma once

#include <Arduino.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <esp_err.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace pk {

/**
 * @brief Optional manual tier ceiling (`0` = auto-detect, `1..5` = clamp to `Pico..Hub`).
 * @details Clamped to the contiguous files present so SRAM and active tiers stay aligned.
 */
constexpr uint8_t kKernelTier = 0;

/** @brief Default hop budget passed to `relayToUpstream(...)` when `hopsLeft` is omitted. */
constexpr uint8_t kDefaultRelayHops = 6;
#if __has_include("plugin_kernel_nano.cpp")
constexpr bool kFileNano = true;  ///< True if Nano file exists
#else
constexpr bool kFileNano = false; ///< True if Nano file exists
#endif

#if __has_include("plugin_kernel_edge.cpp")
constexpr bool kFileEdge = true;  ///< True if Edge file exists
#else
constexpr bool kFileEdge = false; ///< True if Edge file exists
#endif

#if __has_include("plugin_kernel_lite.cpp")
constexpr bool kFileLite = true;  ///< True if Lite file exists
#else
constexpr bool kFileLite = false; ///< True if Lite file exists
#endif

#if __has_include("plugin_kernel_hub.cpp")
constexpr bool kFileHub = true;   ///< True if Hub file exists
#else
constexpr bool kFileHub = false;  ///< True if Hub file exists
#endif

static_assert(!(kFileEdge || kFileLite || kFileHub) || kFileNano,
              "Missing plugin_kernel_nano.cpp (required by Edge/Lite/Hub)");
static_assert(!(kFileLite || kFileHub) || kFileEdge,
              "Missing plugin_kernel_edge.cpp (required by Lite/Hub)");
static_assert(!kFileHub || kFileLite,
              "Missing plugin_kernel_lite.cpp (required by Hub)");

constexpr bool kHasNano = kFileNano;             ///< Contiguous Nano present
constexpr bool kHasEdge = kHasNano && kFileEdge; ///< Contiguous Edge present
constexpr bool kHasLite = kHasEdge && kFileLite; ///< Contiguous Lite present
constexpr bool kHasHub  = kHasLite && kFileHub;  ///< Contiguous Hub present

namespace detail {
/**
 * @brief Returns the highest contiguous tier file present (`1=Pico` .. `5=Hub`).
 */
constexpr uint8_t detectContiguousTier() {
    if constexpr (kHasHub)  return 5;
    if constexpr (kHasLite) return 4;
    if constexpr (kHasEdge) return 3;
    if constexpr (kHasNano) return 2;
    return 1;
}

/**
 * @brief Resolves `kActiveTier`, clamping manual `kKernelTier` to `detectContiguousTier()`.
 */
constexpr uint8_t resolveActiveTier() {
    constexpr uint8_t detected = detectContiguousTier();
    if constexpr (kKernelTier >= 1 && kKernelTier <= 5) {
        return (kKernelTier < detected) ? kKernelTier : detected;
    }
    return detected;
}
} // namespace detail

constexpr uint8_t kActiveTier         = detail::resolveActiveTier(); ///< Active compile-time tier (`1..5`)
constexpr bool    kEnableNanoFeatures = (kActiveTier >= 2);          ///< Allocates Nano state (`G6..G8`)
constexpr bool    kEnableEdgeFeatures = (kActiveTier >= 3);          ///< Allocates Edge state (`G9..G14`)
constexpr bool    kEnableLiteFeatures = (kActiveTier >= 4);          ///< Allocates Lite state (`G15..G16`)
constexpr bool    kEnableHubFeatures  = (kActiveTier >= 5);          ///< Allocates Hub state (`G17..G18`)

constexpr size_t kMaxPlugins          = (kActiveTier == 5) ? 20 : (kActiveTier == 4) ? 16 : (kActiveTier == 3) ? 12 : (kActiveTier == 2) ? 8 : 4;
constexpr size_t kMaxEventSubs        = (kActiveTier == 5) ? 48 : (kActiveTier == 4) ? 32 : (kActiveTier == 3) ? 16 : (kActiveTier == 2) ? 8 : 4;
constexpr size_t kMaxHooks            = (kActiveTier == 5) ? 24 : (kActiveTier == 4) ? 20 : (kActiveTier == 3) ? 16 : (kActiveTier == 2) ? 8 : 4;
constexpr size_t kMaxLogSinks         = (kActiveTier == 5) ? 4  : (kActiveTier >= 2) ? 2  : 1;
constexpr size_t kBootLogSlots        = (kActiveTier == 5) ? 14 : (kActiveTier == 4) ? 12 : (kActiveTier == 3) ? 10 : (kActiveTier == 2) ? 8 : 6;
constexpr size_t kMaxPins             = (kActiveTier == 5) ? 28 : (kActiveTier == 4) ? 24 : (kActiveTier == 3) ? 20 : 0;
constexpr size_t kMaxEvents           = (kActiveTier == 5) ? 32 : (kActiveTier >= 3) ? 24 : 0;
constexpr size_t kMaxSettings         = (kActiveTier == 5) ? 48 : (kActiveTier == 4) ? 32 : (kActiveTier == 3) ? 24 : 0;
constexpr size_t kMaxTelemetry        = (kActiveTier == 5) ? 32 : (kActiveTier == 4) ? 24 : (kActiveTier == 3) ? 16 : 0;
constexpr size_t kMaxDeviceNameLen    = (kActiveTier >= 3) ? 32 : (kActiveTier == 2) ? 24 : 20;
constexpr size_t kLogLineLen          = (kActiveTier >= 3) ? 128 : 64;
constexpr size_t kEventQueueLen       = (kActiveTier == 5) ? 32 : (kActiveTier == 4) ? 24 : 0;
constexpr size_t kMaxTaskStacks       = (kActiveTier == 5) ? 12 : 0;
constexpr bool   kHasEventTable       = (kActiveTier >= 3);
constexpr size_t kMaxPluginDeps       = (kActiveTier >= 3) ? 4 : 2;
constexpr size_t kMaxKernelExts       = (kActiveTier == 5) ? 12 : (kActiveTier == 4) ? 10 : (kActiveTier == 3) ? 8  : (kActiveTier == 2) ? 6 : 4;
constexpr size_t kMaxEventPolicies    = (kActiveTier >= 3) ? 4 : 2;
constexpr size_t kMaxSettingPolicies  = (kActiveTier >= 3) ? 4 : 0;
constexpr size_t kMaxRemoteOnlyEvents = (kActiveTier == 5) ? 12 : (kActiveTier >= 2) ? 8  : 0;
constexpr size_t kMaxBusMutexes       = (kActiveTier >= 4) ? 8  : (kActiveTier == 3) ? 6  : (kActiveTier == 2) ? 4 : 0;
constexpr size_t kMaxTrackedIsrs      = (kActiveTier == 5) ? 12 : (kActiveTier == 4) ? 10 : (kActiveTier == 3) ? 8 : (kActiveTier == 2) ? 4 : 0;
constexpr size_t kMaxRemoteChildren   = (kActiveTier == 5) ? 16 : 0;
constexpr size_t kMaxRemoteSettings   = (kActiveTier == 5) ? 48 : 0;
constexpr size_t kMaxRemoteTelemetry  = (kActiveTier == 5) ? 48 : 0;

/**
 * @brief Replaces a kernel or context function pointer only when given a non-null replacement.
 * @details Refuses `nullptr` so higher tiers never leave empty holes in dispatch tables.
 * @tparam Fn Function-pointer type of `slot`.
 * @param slot Target dispatch-table field.
 * @param replacement New function pointer (ignored when `nullptr`).
 * @param prevOut Optional pointer receiving the previous function for chaining.
 * @return True if `slot` changed; false when `replacement == nullptr`.
 */
template <typename Fn>
inline bool replaceOp(Fn& slot, Fn replacement, Fn* prevOut = nullptr) {
    if (replacement == nullptr) return false;
    if (prevOut != nullptr) *prevOut = slot;
    slot = replacement;
    return true;
}

/**
 * @brief Clamps a FreeRTOS core ID so single-core chips (ESP32-C3/C6/S2) never fault.
 * @param requestedCore Desired core (`0`, `1`, or `tskNO_AFFINITY`).
 * @return Valid FreeRTOS core ID on this chip.
 */
constexpr BaseType_t resolveCore(BaseType_t requestedCore) {
    if (requestedCore == tskNO_AFFINITY) return tskNO_AFFINITY;
    return (requestedCore >= portNUM_PROCESSORS) ? (portNUM_PROCESSORS - 1) : requestedCore;
}

/**
 * @brief Checks whether a physical GPIO pin exists and supports output if needed.
 * @param gpio Physical GPIO number.
 * @param needsOutput True when driven as an output.
 * @return True if valid on this chip.
 */
inline bool isValidGpio(int16_t gpio, bool needsOutput = false) {
    if (gpio < 0) return false;
    const gpio_num_t pin = static_cast<gpio_num_t>(gpio);
    return needsOutput ? GPIO_IS_VALID_OUTPUT_GPIO(pin) : GPIO_IS_VALID_GPIO(pin);
}

/** @brief Ordered kernel tiers in the contiguous ladder. */
enum class KernelTier : uint8_t {
    PICO = 1, ///< Minimal leaf base
    NANO = 2, ///< Hardware-safe field node (`G6..G8`)
    EDGE = 3, ///< Configurable node (`G9..G14`)
    LITE = 4, ///< Async queue + storage hooks (`G15..G16`)
    HUB  = 5  ///< Fleet coordinator (`G17..G18`)
};

/**
 * @brief Clamps any raw tier value into `[KernelTier::PICO, KernelTier::HUB]`.
 */
constexpr KernelTier normalizeTier(KernelTier tier) {
    const uint8_t raw = static_cast<uint8_t>(tier);
    if (raw < static_cast<uint8_t>(KernelTier::PICO)) return KernelTier::PICO;
    if (raw > static_cast<uint8_t>(KernelTier::HUB))  return KernelTier::HUB;
    return tier;
}

/** @brief Semantic version formatted once as `"vMajor.Minor.Step"`. */
struct PluginVersion {
    uint8_t main    = 1;  ///< Major version
    uint8_t minor   = 0;  ///< Minor version
    uint8_t step    = 0;  ///< Patch version
    char    str[16] = {}; ///< Formatted string

    constexpr PluginVersion(uint8_t ma = 1, uint8_t mi = 0, uint8_t st = 0)
        : main(ma), minor(mi), step(st), str{} {
        char* p = str;
        *p++ = 'v';
        auto writeNum = [&](uint8_t v) {
            if (v >= 100) { *p++ = '0' + (v / 100); v %= 100; *p++ = '0' + (v / 10); }
            else if (v >= 10) { *p++ = '0' + (v / 10); }
            *p++ = '0' + (v % 10);
        };
        writeNum(main);  *p++ = '.';
        writeNum(minor); *p++ = '.';
        writeNum(step);  *p = '\0';
    }

    /** @brief Converts implicitly to `"vMajor.Minor.Step"`. */
    operator const char*() const { return str; }
};

/** @brief Boot-order hint used by Edge+ (`G11`); declare `dependsOn(...)` for portable order. */
enum class PluginTier : uint8_t {
    STORAGE   = 10, ///< Persistence plugins
    LOGGING   = 20, ///< Log output plugins
    DRIVER    = 30, ///< Sensor and actuator drivers
    FEATURE   = 40, ///< Automation logic
    INTERFACE = 50  ///< Transports and UI bridges
};
using EventId     = uint16_t;           ///< Compact event ID (FNV-1a on Pico/Nano, index on Edge+)
using KernelMutex = SemaphoreHandle_t;  ///< FreeRTOS mutex handle
using KernelTimer = esp_timer_handle_t; ///< High-resolution ESP software timer handle

constexpr EventId kInvalidEvent = 0xFFFF; ///< Invalid or wildcard event sentinel
constexpr uint8_t kCoreOwnerIdx = 0xFF;   ///< `ownerIdx` for non-plugin/core callers

/** @brief Event payload delivered to active subscribers. */
struct Event {
    EventId   id         = kInvalidEvent; ///< Event identifier
    uint32_t  durationMs = 0;             ///< Optional duration in milliseconds
    uintptr_t param      = 0;             ///< Optional integer or pointer payload
    uint16_t  sourceTag  = 0;             ///< Anti-echo origin tag (`0` = local origin)
};

/** @brief Value types supported by `exposeSetting(...)` on Edge+. */
enum class SettingType : uint8_t {
    BOOL = 0, ///< `"0"` or `"1"`
    U8,       ///< Unsigned 8-bit integer
    U16,      ///< Unsigned 16-bit integer
    U32,      ///< Unsigned 32-bit integer
    FLOAT,    ///< Floating-point number
    SECONDS,  ///< Duration in seconds
    STRING    ///< Arduino `String`
};

/** @brief Runtime setting metadata (UI hints live in a separate UI-schema extension). */
struct SettingDescriptor {
    char        fullKey[44]   = {};                 ///< Namespaced key (`"<owner>.<key>"`)
    const char* group         = nullptr;            ///< Group title
    const char* label         = nullptr;            ///< Human-readable label
    SettingType type          = SettingType::FLOAT; ///< Parsing type
    void*       varPtr        = nullptr;            ///< Bound variable (`nullptr` for shadow-only)
    bool        isRemote      = false;              ///< True when hosted for a remote `ChildId`
    bool        dirty         = false;              ///< Hub: remote write awaiting delivery ack
    char        defVal[24]    = {};                 ///< Default value text
    char        shadowVal[24] = {};                 ///< Cached text when `varPtr == nullptr`
    float       minVal        = 0.0f;               ///< Minimum numeric bound
    float       maxVal        = 0.0f;               ///< Maximum numeric bound
    bool        allowZero     = false;              ///< True if `0` is allowed below `minVal`
};

/** @brief Live telemetry metric metadata (UI filter tags live in a UI-schema extension). */
struct TelemetryDescriptor {
    char        key[44]       = {};      ///< Namespaced metric key (`"<owner>.<key>"`)
    const char* section       = nullptr; ///< Section title
    const char* label         = nullptr; ///< Human-readable label
    String      (*getter)()   = nullptr; ///< Optional pull formatter
    bool        (*warnFn)()   = nullptr; ///< Optional warning predicate
    bool        isRemote      = false;   ///< True when hosted for a remote `ChildId`
    char        pushedVal[24] = {};      ///< Latest pushed text
    bool        pushedWarn    = false;   ///< Latest pushed warning state
};

/** @brief Runtime status snapshot returned by `getPluginInfo(...)`. */
struct PluginInfo {
    char          name[24]         = {};                 ///< Unique registered plugin name
    PluginVersion version          = {};                 ///< Semantic version
    PluginTier    tier             = PluginTier::DRIVER; ///< Boot-order hint
    KernelTier    minLocalTier     = KernelTier::PICO;   ///< Required on-chip tier
    KernelTier    minReachableTier = KernelTier::PICO;   ///< Required `effectiveTier()`
    bool          registered       = false;              ///< True after `onRegister` succeeded
    bool          started          = false;              ///< True while active (gates subs & hooks)
    bool          hasConflict      = false;              ///< True if parked on a pin collision
    int16_t       conflictPin      = -1;                 ///< Colliding GPIO (`-1` if none)
    bool          missingDep       = false;              ///< True if parked on `dependsOn(...)`
    const char*   missingDepName   = nullptr;            ///< First unsatisfied dependency
};

/** @brief Task stack high-water-mark record (`Hub`, `G18`). */
struct TaskStackInfo {
    char       name[24]       = {};             ///< Task name
    BaseType_t core           = tskNO_AFFINITY; ///< Assigned CPU core
    uint32_t   freeStackBytes = 0;              ///< Minimum remaining stack in bytes
};

class PluginContext;
struct PluginManifest;

using RegisterFn       = esp_err_t (*)(PluginContext& ctx);
using LifecycleFn      = esp_err_t (*)(PluginContext& ctx);
using EventHandlerFn   = void (*)(const Event& evt);
using LogSinkFn        = void (*)(const char* level, const char* tag, const char* msg);
using HookFn           = uintptr_t (*)(uintptr_t arg1, uintptr_t arg2);
using TelemetryFn      = String (*)();
using TelemetryWarnFn  = bool (*)();
using CapabilitySinkFn = void (*)(const char* line);
using TimerFn          = void (*)(void* arg);
using PinIsrFn         = void (*)(void* arg);

/** @brief Static plugin manifest declared by `DEFINE_PLUGIN(...)`. */
struct PluginManifest {
    const char*   name       = nullptr; ///< Base name (may gain `_2`, `_3` suffix)
    PluginVersion version    = {};      ///< Semantic version
    RegisterFn    onRegister = nullptr; ///< Runs once at boot
    LifecycleFn   begin      = nullptr; ///< Re-entrant start callback
    LifecycleFn   end        = nullptr; ///< Re-entrant stop callback (clears handles)
};
/** @brief Outcome of handing an unhandled frame to the upstream transport link. */
enum class RelayStatus : uint8_t {
    HANDLED_UPSTREAM = 0, ///< Next hop accepted the frame
    NO_UPSTREAM,          ///< No upstream relay registered or link down
    HOP_LIMIT,            ///< `hopsLeft` reached `0`
    REJECTED              ///< Upstream declined the frame
};

/** @brief Raw one-hop relay frame (`@hop` encoding belongs in transport plugins). */
struct RelayFrame {
    uint8_t     fromLink = 0;       ///< Transport-local downstream slot
    uint8_t     hopsLeft = 0;       ///< Remaining hop budget
    const char* line     = nullptr; ///< Null-terminated line payload
};

using RelayOutFn = RelayStatus (*)(const RelayFrame& frame); ///< Upstream relay callback

/** @brief Verdict returned by event and setting policy hooks. */
enum class PolicyVerdict : uint8_t {
    ALLOW = 0, ///< Permit operation
    DENY       ///< Block operation without replacing tier code
};

using EventPolicyFn   = PolicyVerdict (*)(const Event& evt);
using SettingPolicyFn = PolicyVerdict (*)(const char* fullKey, const String& rawVal);

/**
 * @brief Transport-agnostic child node prefix (never a raw `fromLink` integer).
 * @details Built via `makeChildId(...)` so two transports never collide on Hub.
 */
struct ChildId {
    char prefix[20] = {}; ///< Dot-free prefix such as `"espnow_a1b2"`

    /** @brief Returns true when `prefix` is non-empty. */
    bool valid() const { return prefix[0] != '\0'; }
};

/** @brief Active Hub identifier used for deterministic `ChildId` sharding. */
struct HubPeer {
    char id[20] = {}; ///< Dot-free Hub ID such as `"hub_a"`
};

/** @brief Read-only coordinator health counts (`Hub`, `G17` + `G18`). */
struct FleetSummary {
    uint16_t onlineChildren      = 0; ///< Tracked children within lease timeout
    uint16_t dirtyRemoteSettings = 0; ///< Remote writes awaiting ack
    uint16_t lowStackTasks       = 0; ///< Tracked tasks below stack threshold
};
/**
 * @brief Typed kernel function table owned by `Pico` and patched only by active tiers.
 */
struct KernelOps {
    bool         (*registerPlugin)(PluginManifest&)                                   = nullptr;
    esp_err_t    (*initAllPlugins)()                                                  = nullptr;
    esp_err_t    (*beginAllPlugins)()                                                 = nullptr;
    esp_err_t    (*endAllPlugins)()                                                   = nullptr;
    void         (*writeLog)(const char*, const char*, const char*)                   = nullptr;
    size_t       (*getPluginCount)()                                                  = nullptr;
    bool         (*getPluginInfo)(size_t, PluginInfo&)                                = nullptr;
    bool         (*setPluginEnabled)(const char*, bool)                               = nullptr;
    EventId      (*registerEventEmitter)(const char*, bool)                           = nullptr;
    bool         (*subscribeEvent)(const char*, EventHandlerFn, uint16_t, uint8_t)    = nullptr;
    bool         (*subscribeAllEvents)(EventHandlerFn, uint16_t, uint8_t)             = nullptr;
    EventId      (*findEventId)(const char*)                                          = nullptr;
    const char*  (*getEventName)(EventId)                                             = nullptr;
    size_t       (*getEventCount)()                                                   = nullptr;
    const char*  (*getEventNameByIndex)(size_t)                                       = nullptr;
    bool         (*isEventRemoteOnly)(EventId)                                        = nullptr;
    bool         (*postEvent)(EventId, uint32_t, uintptr_t, uint16_t)                 = nullptr;
    bool         (*postEventByName)(const char*, uint32_t, uintptr_t, uint16_t)       = nullptr;
    bool         (*postEventFromISR)(EventId, uint32_t, uintptr_t, uint16_t)          = nullptr;
    bool         (*hasFunction)(const char*)                                          = nullptr;
    uintptr_t    (*callFunction)(const char*, uintptr_t, uintptr_t, uintptr_t)        = nullptr;
    size_t       (*getSettingCount)()                                                 = nullptr;
    bool         (*getSetting)(size_t, SettingDescriptor&)                            = nullptr;
    bool         (*setSettingFromString)(const char*, const String&)                  = nullptr;
    void         (*resetAllSettings)()                                                = nullptr;
    size_t       (*getTelemetryCount)()                                               = nullptr;
    bool         (*getTelemetry)(size_t, TelemetryDescriptor&)                        = nullptr;
    bool         (*updateTelemetry)(const char*, const String&, bool)                 = nullptr;
    bool         (*lockBusPin)(int16_t, TickType_t)                                   = nullptr;
    void         (*unlockBusPin)(int16_t)                                             = nullptr;
    size_t       (*getTaskStackCount)()                                               = nullptr;
    bool         (*getTaskStackInfo)(size_t, TaskStackInfo&)                          = nullptr;
    void         (*syncCapabilities)(CapabilitySinkFn)                                = nullptr;
    bool         (*handleRemoteLine)(const char*, CapabilitySinkFn)                   = nullptr;
    bool         (*registerRemoteSetting)(const ChildId&, const char*, const char*,
                                          const char*, SettingType, const String&,
                                          float, float, bool)                         = nullptr;
    bool         (*ackRemoteSetting)(const char*)                                     = nullptr;
    bool         (*registerRemoteTelemetry)(const ChildId&, const char*,
                                            const char*, const char*)                 = nullptr;
    bool         (*touchRemoteChild)(const ChildId&)                                  = nullptr;
    bool         (*isChildOnline)(const ChildId&, uint32_t)                           = nullptr;
    bool         (*markChildStale)(const ChildId&)                                    = nullptr;
    bool         (*pruneRemoteChild)(const ChildId&)                                  = nullptr;
    bool         (*forgetRemoteChild)(const ChildId&)                                 = nullptr;
    FleetSummary (*getFleetSummary)(uint32_t)                                         = nullptr;
};

/**
 * @brief Typed `PluginContext` backend patched only by active tiers via `replaceOp(...)`.
 */
struct ContextOps {
    bool (*requireLocalTier)(PluginManifest*, KernelTier)                            = nullptr;
    bool (*requireReachableTier)(PluginManifest*, KernelTier)                        = nullptr;
    bool (*dependsOn)(PluginManifest*, const char*)                                  = nullptr;
    bool (*exposeFunction)(PluginManifest*, const char*, HookFn)                     = nullptr;
    bool (*exposeSetting)(PluginManifest*, const char*, const char*, const char*,
                          SettingType, void*, const String&, float, float, bool)     = nullptr;
    bool (*exposeTelemetry)(PluginManifest*, const char*, const char*, const char*,
                            TelemetryFn, TelemetryWarnFn)                            = nullptr;
    bool (*claimPin)(PluginManifest*, int16_t, const char*, bool)                    = nullptr;
    void (*releasePin)(PluginManifest*, int16_t)                                     = nullptr;
    void (*releaseAllPins)(PluginManifest*)                                          = nullptr;
    bool (*attachPinISR)(PluginManifest*, int16_t, int, PinIsrFn, void*, const char*)= nullptr;
    void (*detachPinISR)(PluginManifest*, int16_t)                                   = nullptr;
    bool (*registerTaskStack)(const char*, BaseType_t, TaskHandle_t)                 = nullptr;
};
/**
 * @brief Built-in contiguous tier overlay (`nano`..`hub`); never uses `kMaxKernelExts`.
 */
struct KernelTierOverlay {
    const char* name        = nullptr;          ///< `"nano"`, `"edge"`, `"lite"`, `"hub"`
    const char* requiresExt = nullptr;          ///< `"pico"`, `"nano"`, `"edge"`, `"lite"`
    KernelTier  tierLevel   = KernelTier::PICO; ///< Target tier rank
    const char* coreName    = nullptr;          ///< Adopted on activation
    const char* defaultName = nullptr;          ///< Adopted on activation
    void (*apply)(KernelOps& ops, ContextOps& ctxOps) = nullptr; ///< Tier-only overrides
};

/**
 * @brief Additive core extension (`exts[kMaxKernelExts]`, `0` `kMaxPlugins` slots).
 */
struct KernelExtension {
    const char* name        = nullptr; ///< Unique name (`"pk_wire"`, `"ui_schema"`, ...)
    const char* requiresExt = nullptr; ///< Tier or extension prerequisite
    void (*onActivate)()                      = nullptr; ///< Additive setup
    void (*onInit)()                          = nullptr; ///< Additive Phase 1 hook
    void (*onBegin)()                         = nullptr; ///< Additive Phase 2 hook
    void (*onEnd)()                           = nullptr; ///< Additive Phase 3 hook
    void (*onEvent)(const Event& evt)         = nullptr; ///< Additive event observer
    void (*onSyncCaps)(CapabilitySinkFn sink) = nullptr; ///< Additive capability emitter
};

/** @brief Registers a contiguous tier upgrade (`nano`..`hub`) outside `exts[]`. */
bool registerKernelTier(const KernelTierOverlay& tier);
/** @brief Registers an additive core extension in `exts[kMaxKernelExts]`. */
bool registerKernelExtension(const KernelExtension& ext);
/** @brief Returns true when `extName` is an active tier or active core extension. */
bool isExtensionActive(const char* extName);
/** @brief Registers an `ALLOW`/`DENY` event policy hook. */
bool addEventPolicy(EventPolicyFn fn);
/** @brief Registers an `ALLOW`/`DENY` setting policy hook (`Edge`+). */
bool addSettingPolicy(SettingPolicyFn fn);
/** @brief Returns true when every registered `EventPolicyFn` allows `evt`. */
bool checkEventPolicies(const Event& evt);
/** @brief Returns true when every registered `SettingPolicyFn` allows `fullKey = rawVal`. */
bool checkSettingPolicies(const char* fullKey, const String& rawVal);
/** @brief Notifies active additive `KernelExtension::onEvent` observers. */
void notifyEventExtensions(const Event& evt);
/** @brief Runs active extension `onInit()` hooks once at boot. */
void initExtensions();
/** @brief Runs active extension `onBegin()` hooks once before plugins start. */
void beginExtensions();
/** @brief Clears `extsBegun` and runs active extension `onEnd()` hooks in reverse order. */
void endExtensions();
/** @brief Runs active extension `onBegin()` hooks once before plugins start. */
void beginExtensions();
/** @brief Clears `extsBegun` and runs active extension `onEnd()` hooks in reverse order. */
void endExtensions();
/** @brief Flags capabilities dirty so `kernel.reconcile()` emits one `syncCapabilities`. */
void markCapsDirty();

/** @brief Static helper used by `DEFINE_CORE_EXTENSION(...)`. */
struct AutoCoreExtension {
    explicit AutoCoreExtension(const KernelExtension& ext) { registerKernelExtension(ext); }
};
/**
 * @brief Capability handle passed into a plugin's `onRegister`, `begin`, and `end`.
 * @details Call `requireLocalTier(...)` first in `onRegister` before registering listeners or hooks.
 */
class PluginContext {
public:
    explicit PluginContext(PluginManifest* manifest) : m_manifest(manifest) {}

    /** @brief Returns the owning manifest pointer for re-entrant callbacks. */
    PluginManifest* manifest() const { return m_manifest; }

    /** @brief Sets minimum on-chip tier (defaults to `PICO`, tightens monotonically). */
    bool requireLocalTier(KernelTier tier);
    /** @brief Sets minimum `effectiveTier()` (defaults to `PICO`, tightens monotonically). */
    bool requireReachableTier(KernelTier tier);
    /** @brief Declares a core extension or base plugin name required before `begin()`. */
    bool dependsOn(const char* pluginName);

    /** @brief Registers an emitted event name (`remoteOnly` honored on `Nano`+). */
    EventId registerEventEmitter(const char* eventName, bool remoteOnly = false);
    /** @brief Subscribes to one event (FNV-1a filtered on Pico/Nano, table-backed on Edge+). */
    bool subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag = 0);
    /** @brief Subscribes to every event; gated by this plugin's `started` flag. */
    bool subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag = 0);
    /** @brief Registers a log sink and replays static early-boot logs once. */
    bool registerLogSink(LogSinkFn sink);
    /** @brief Exposes a callable hook gated by this plugin's `started` flag. */
    bool exposeFunction(const char* funcName, HookFn fn);

    /** @brief Registers a setting (`Edge`+ local SRAM; returns `false` when unsupported). */
    bool exposeSetting(const char* group, const char* label, const char* key,
                       SettingType type, void* varPtr, const String& defaultVal,
                       float minVal = 0.0f, float maxVal = 0.0f, bool allowZero = false);
    /** @brief Registers a telemetry metric (`Edge`+ local SRAM; returns `false` when unsupported). */
    bool exposeTelemetry(const char* section, const char* key, const char* label,
                         TelemetryFn getter = nullptr, TelemetryWarnFn warnFn = nullptr);

    /** @brief Validates GPIO; tracks collisions and `purpose` on `Edge`+. */
    bool claimPin(int16_t gpio, const char* purpose = nullptr, bool sharedBus = false);
    /** @brief Releases one claimed GPIO pin. */
    void releasePin(int16_t gpio);
    /** @brief Releases all pins and tracked ISRs owned by this plugin. */
    void releaseAllPins();
    /** @brief Acquires a shared-bus mutex (`Nano`+). */
    bool lockPin(int16_t gpio, TickType_t timeout = portMAX_DELAY);
    /** @brief Releases a shared-bus mutex (`Nano`+). */
    void unlockPin(int16_t gpio);

    /** @brief Spawns a FreeRTOS task clamped to a valid core on this chip. */
    bool spawnTask(TaskFunction_t entryFn, uint32_t stackBytes = 3072, UBaseType_t priority = 5,
                   TaskHandle_t* outHandle = nullptr, void* arg = nullptr, BaseType_t preferredCore = tskNO_AFFINITY);
    /** @brief Clears a caller-owned task handle after exit. */
    void stopTask(TaskHandle_t& handle) { handle = nullptr; }

    /** @brief Starts a periodic ESP software timer. */
    KernelTimer everyMs(uint32_t intervalMs, TimerFn callback, void* arg = nullptr);
    /** @brief Starts a one-shot ESP software timer. */
    KernelTimer onceMs(uint32_t delayMs, TimerFn callback, void* arg = nullptr);
    /** @brief Stops, deletes, and nulls a `KernelTimer`. */
    void cancelTimer(KernelTimer& timer);

    /** @brief Creates a FreeRTOS mutex. */
    KernelMutex createMutex() { return xSemaphoreCreateMutex(); }
    /** @brief Locks a FreeRTOS mutex. */
    bool lock(KernelMutex mutex, TickType_t timeout = portMAX_DELAY) { return (mutex != nullptr) && (xSemaphoreTake(mutex, timeout) == pdTRUE); }
    /** @brief Unlocks a FreeRTOS mutex. */
    void unlock(KernelMutex mutex) { if (mutex != nullptr) xSemaphoreGive(mutex); }
    /** @brief Deletes and nulls a FreeRTOS mutex. */
    void destroyMutex(KernelMutex& mutex) { if (mutex != nullptr) { vSemaphoreDelete(mutex); mutex = nullptr; } }

    /** @brief Attaches a pin ISR (`Nano`+ tracks detach; `Edge`+ chains `claimPin`). */
    bool attachPinISR(int16_t gpio, int mode, PinIsrFn isrFn, void* arg = nullptr, const char* purpose = nullptr);
    /** @brief Detaches a pin ISR. */
    void detachPinISR(int16_t gpio);
    /** @brief Tracks task stack high-water mark (`Hub` only; `false` below `Hub`). */
    bool registerTaskStack(const char* name, BaseType_t core, TaskHandle_t handle);

private:
    PluginManifest* m_manifest; ///< Owning plugin manifest
};
bool registerPlugin(PluginManifest& manifest);
esp_err_t initAllPlugins();
esp_err_t beginAllPlugins();
esp_err_t endAllPlugins();
void writeLog(const char* level, const char* tag, const char* fmt, ...);

const char* getCoreName();
const char* getDeviceName();
bool setDeviceName(const char* newName);

KernelTier localTier();
KernelTier networkTier();
KernelTier effectiveTier();
void reportNetworkTier(KernelTier tier);
bool hasLocalSettings();
bool hasLocalTelemetry();
bool hasAsyncEvents();
bool canRelayUpstream();

void setUpstreamRelay(RelayOutFn fn);
RelayStatus relayToUpstream(uint8_t fromLink, const char* line, uint8_t hopsLeft = kDefaultRelayHops);

size_t getPluginCount();
bool getPluginInfo(size_t idx, PluginInfo& outInfo);
bool setPluginEnabled(const char* pluginName, bool enabled);

EventId findEventId(const char* eventName);
const char* getEventName(EventId id);
size_t getEventCount();
const char* getEventNameByIndex(size_t idx);
bool isEventRemoteOnly(EventId id);
bool postEvent(EventId id, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);
bool postEventByName(const char* eventName, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);
bool postEventFromISR(EventId id, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);

bool hasFunction(const char* fullFuncName);
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1 = 0, uintptr_t arg2 = 0, uintptr_t fallback = 0);
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...);

size_t getSettingCount();
bool getSetting(size_t idx, SettingDescriptor& outDesc);
String getSettingValueString(const SettingDescriptor& desc);
bool setSettingFromString(const char* fullKey, const String& rawVal);
bool getSettingBool(const char* fullKey, bool fallback = false);
float getSettingFloat(const char* fullKey, float fallback = 0.0f);
uint8_t getSettingU8(const char* fullKey, uint8_t fallback = 0);
String getSettingString(const char* fullKey, const String& fallback = "");
void resetAllSettings();

size_t getTelemetryCount();
bool getTelemetry(size_t idx, TelemetryDescriptor& outDesc);
bool updateTelemetry(const char* fullKey, const String& value, bool warn = false);

bool lockBusPin(int16_t gpio, TickType_t timeout = portMAX_DELAY);
void unlockBusPin(int16_t gpio);
size_t getTaskStackCount();
bool getTaskStackInfo(size_t idx, TaskStackInfo& outInfo);
void syncCapabilities(CapabilitySinkFn sink);
bool handleRemoteLine(const char* line, CapabilitySinkFn sink);

bool makeChildId(const char* transportTag, const char* localAddr, ChildId& out);
bool formatChildKey(const ChildId& child, const char* localKey, char* out, size_t outLen);
bool matchChildKey(const ChildId& child, const char* fullKey);
bool isLocalHubOwner(const ChildId& child, const HubPeer* sortedHubs, size_t hubCount, const char* localHubId);
bool registerRemoteSetting(const ChildId& child, const char* group, const char* label, const char* localKey,
                           SettingType type, const String& currentVal,
                           float minVal = 0.0f, float maxVal = 0.0f, bool allowZero = false);
bool ackRemoteSetting(const char* fullKey);
bool registerRemoteTelemetry(const ChildId& child, const char* section, const char* localKey, const char* label);
bool touchRemoteChild(const ChildId& child);
bool isChildOnline(const ChildId& child, uint32_t timeoutMs);
bool markChildStale(const ChildId& child);
bool pruneRemoteChild(const ChildId& child);
bool forgetRemoteChild(const ChildId& child);
FleetSummary getFleetSummary(uint32_t lowStackBytes = 512);

constexpr size_t kRelayLineLen = 192;
void emitEventFrame(CapabilitySinkFn sink, uint16_t evtId, int32_t val = 0);
void emitFaultFrame(CapabilitySinkFn sink, uint16_t faultCode, int32_t arg = 0);
bool pushHop(uint8_t fromLink, const char* line, char* out, size_t outLen);
bool popHop(const char* line, uint8_t& outLink, char* outRest, size_t outRestLen);

/** @brief Read-only proxy for `kernel.coreName`. */
struct CoreNameProxy {
    operator const char*() const { return getCoreName(); }
};

/** @brief Read/write proxy for `kernel.name`. */
struct DeviceNameProxy {
    operator const char*() const { return getDeviceName(); }
    DeviceNameProxy& operator=(const char* newName)   { setDeviceName(newName); return *this; }
    DeviceNameProxy& operator=(const String& newName) { setDeviceName(newName.c_str()); return *this; }
};

/** @brief Static constructor helper invoked by `DEFINE_PLUGIN(...)`. */
struct AutoPlugin {
    explicit AutoPlugin(PluginManifest& manifest) { registerPlugin(manifest); }
};

/** @brief Global kernel facade used by sketches such as `ESP32-PluginKernel.ino`. */
struct PluginKernel {
    CoreNameProxy   coreName = {};          ///< Active tier identifier
    DeviceNameProxy name     = {};          ///< Node friendly name
    PluginVersion   version  = { 3, 0, 0 }; ///< Save 3 API version

    /** @brief Resolves extensions, runs `onRegister`, then starts eligible plugins. */
    esp_err_t start() const;
    /** @brief Stops plugins in dependant-safe order. */
    esp_err_t stop() const;
    /** @brief Drains deferred `tierDirty` and `capsDirty` flags outside ISRs/RX callbacks. */
    void reconcile() const;
    /** @brief Emits a printf-style log message (`LogStream` lives in an optional extra). */
    void log(const char* level, const char* tag, const char* fmt, ...) const {
        if (!fmt) return;
        char msg[kLogLineLen];
        va_list args; va_start(args, fmt); std::vsnprintf(msg, sizeof(msg), fmt, args); va_end(args);
        writeLog(level, tag, "%s", msg);
    }
    BaseType_t resolveCore(BaseType_t c) const { return pk::resolveCore(c); }
    bool isValidGpio(int16_t g, bool out = false) const { return pk::isValidGpio(g, out); }
    void syncCapabilities(CapabilitySinkFn sink) const { pk::syncCapabilities(sink); }
    size_t getPluginCount() const { return pk::getPluginCount(); }
    bool getPluginInfo(size_t idx, PluginInfo& out) const { return pk::getPluginInfo(idx, out); }
};

} // namespace pk

extern pk::PluginKernel kernel;

#define _PK_CONCAT_IMPL(a, b) a##b
#define _PK_CONCAT(a, b)      _PK_CONCAT_IMPL(a, b)

#define DEFINE_PLUGIN(pName, vMain, vMinor, vStep, fnReg, fnBegin, fnEnd) \
    static pk::PluginManifest plugin = {                                  \
        (pName),                                                          \
        { static_cast<uint8_t>(vMain),                                    \
          static_cast<uint8_t>(vMinor),                                   \
          static_cast<uint8_t>(vStep) },                                  \
        (fnReg),                                                          \
        (fnBegin),                                                        \
        (fnEnd)                                                           \
    };                                                                    \
    static pk::AutoPlugin _PK_CONCAT(_sAutoPlugin_, __COUNTER__)(plugin)

#define DEFINE_CORE_EXTENSION(extSym, extName, reqExt, actFn, evtFn, capFn) \
    static const pk::KernelExtension extSym = {                              \
        (extName), (reqExt),                                                 \
        (actFn), nullptr, nullptr, nullptr, (evtFn), (capFn)                 \
    };                                                                       \
    static pk::AutoCoreExtension _PK_CONCAT(_sAutoExt_, __COUNTER__)(extSym)
