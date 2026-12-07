/**
 * @file plugin_kernel.hpp
 * @brief Ultra-Minimal Hardware Proxy & Multi-Subscriber Edge Kernel (< 350 Bytes Static SRAM, `ESP32-PluginKernalNano`).
 *
 * Strict superset of `ESP32-PluginKernelPico` (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`):
 * - Everything Pico supports (FNV-1a 16-bit zero-SRAM event hashing, `sourceTag` anti-echo,
 *   `postEventFromISR`, duplicate-name auto-numbering, and compact opcodes `H|P|W|A|R|D|C|`).
 * - Plus 4 synchronous event subscriber slots (allowing local subscribers + `uart_lite` forwarding
 *   simultaneously), 8 function hooks, 2 log sinks, and numeric `E|` / `F|` emitters.
 * - Offloads GPIO pin arbitration, runtime settings, NVS storage, and Web UI to higher tiers.
 */

#pragma once

#include <Arduino.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace pk {

// ============================================================================
// USER-CONFIGURABLE NANO KERNEL CONSTANTS
// ============================================================================

constexpr const char* kCoreName          = "ESP32-PluginKernalNano"; ///< Core kernel identifier
constexpr uint8_t     kVersionMain       = 2;                        ///< Semantic major version
constexpr uint8_t     kVersionMinor      = 0;                        ///< Semantic minor version
constexpr uint8_t     kVersionStep       = 0;                        ///< Semantic patch/step version
constexpr const char* kDefaultDeviceName = "ESP32-Nano";             ///< Default node friendly name

constexpr size_t      kMaxNanoPlugins    = 6;                        ///< Max linked plugins on Nano
constexpr size_t      kMaxNanoSubs       = 4;                        ///< Max sync event subscribers (4x Pico)
constexpr size_t      kMaxNanoHooks      = 8;                        ///< Max exposed function hooks (2x Pico)
constexpr size_t      kMaxNanoLogSinks   = 2;                        ///< Max attached log sinks (2x Pico)
constexpr size_t      kMaxDeviceNameLen  = 24;                       ///< Max friendly name length
constexpr size_t      kLogLineLen        = 64;                       ///< Stack log line buffer length

// ============================================================================
// 1. Core Types, Core Resolver & Pre-Formatted Semantic Version
// ============================================================================

/**
 * @brief Safely clamps a requested FreeRTOS core ID to `portNUM_PROCESSORS - 1`.
 * @param requestedCore Desired CPU core (`0`, `1`, or `tskNO_AFFINITY`).
 * @return Valid core ID on both single-core and dual-core ESP32 variants.
 */
constexpr BaseType_t resolveCore(BaseType_t requestedCore) {
    if (requestedCore == tskNO_AFFINITY) return tskNO_AFFINITY;
    return (requestedCore >= portNUM_PROCESSORS) ? (portNUM_PROCESSORS - 1) : requestedCore;
}

/**
 * @brief Pre-formatted semantic version string (`"vMain.Minor.Step"`).
 */
struct PluginVersion {
    uint8_t main    = 1;  ///< Major version number
    uint8_t minor   = 0;  ///< Minor version number
    uint8_t step    = 0;  ///< Patch/step version number
    char    str[16] = {}; ///< Null-terminated formatted string (`"vX.Y.Z"`)

    /**
     * @brief Constructs and formats the semantic version string at compile time.
     * @param ma Major version.
     * @param mi Minor version.
     * @param st Patch/step version.
     */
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

    /** @brief Implicit conversion to C-string for logging and formatting. */
    operator const char*() const { return str; }
};

/**
 * @brief Automatic boot-order classification tiers shared across the kernel family.
 */
enum class PluginTier : uint8_t {
    STORAGE   = 10, ///< NVS/Flash persistence plugins
    LOGGING   = 20, ///< Log sink plugins
    DRIVER    = 30, ///< Hardware I/O & sensor drivers
    FEATURE   = 40, ///< State machines & automation features
    INTERFACE = 50  ///< Transport & UI bridges
};

using EventId = uint16_t;                ///< Numeric FNV-1a hashed event handle
constexpr EventId kInvalidEvent = 0xFFFF; ///< Sentinel invalid event ID

/**
 * @brief Event payload structure dispatched synchronously to Nano subscribers.
 */
struct Event {
    EventId   id         = kInvalidEvent; ///< FNV-1a hashed event ID
    uint32_t  durationMs = 0;             ///< Optional duration parameter in milliseconds
    uintptr_t param      = 0;             ///< Optional generic integer or pointer payload
    uint16_t  sourceTag  = 0;             ///< 0 = local; non-zero = skip subscriber with matching sourceTag
};

/**
 * @brief Supported configuration data types across the kernel family.
 */
enum class SettingType : uint8_t {
    BOOL = 0, ///< Boolean (`bool`)
    U8,       ///< Unsigned 8-bit integer (`uint8_t`)
    U16,      ///< Unsigned 16-bit integer (`uint16_t`)
    U32,      ///< Unsigned 32-bit integer (`uint32_t`)
    FLOAT,    ///< Floating-point value (`float`)
    SECONDS,  ///< Time duration in seconds (`float`)
    STRING    ///< Arduino `String`
};

/**
 * @brief Source-compatibility setting descriptor stub for Nano.
 */
struct SettingDescriptor {
    char        fullKey[24]   = {};                 ///< Prefixed setting key
    const char* group         = nullptr;            ///< UI group title
    const char* label         = nullptr;            ///< UI display label
    SettingType type          = SettingType::FLOAT; ///< Value data type
    void*       varPtr        = nullptr;            ///< Bound SRAM variable pointer
    char        defVal[16]    = {};                 ///< Default value string
    char        shadowVal[16] = {};                 ///< Shadow value string
    float       minVal        = 0.0f;               ///< Minimum numeric bound
    float       maxVal        = 0.0f;               ///< Maximum numeric bound
    bool        allowZero     = false;              ///< Allow exact zero outside `[minVal, maxVal]`
};

/**
 * @brief Source-compatibility telemetry descriptor stub for Nano.
 */
struct TelemetryDescriptor {
    char            key[24]       = {};      ///< Prefixed telemetry key
    const char*     section       = nullptr; ///< UI section header
    const char*     label         = nullptr; ///< UI card label
    String          (*getter)()   = nullptr; ///< Pull callback
    bool            (*warnFn)()   = nullptr; ///< Warning predicate callback
    char            pushedVal[16] = {};      ///< Last pushed value string
    bool            pushedWarn    = false;   ///< Last pushed warning state
};

/**
 * @brief Runtime plugin status record returned by `getPluginInfo(...)`.
 */
struct PluginInfo {
    char          name[24]    = {};                 ///< Plugin name (auto-suffixed if duplicated)
    PluginVersion version     = {};                 ///< Plugin semantic version
    PluginTier    tier        = PluginTier::DRIVER; ///< Default Nano driver tier
    bool          registered  = true;               ///< Always true for registered Nano plugins
    bool          started     = true;               ///< True after `onBegin`
    bool          hasConflict = false;              ///< Always false on Nano
    int16_t       conflictPin = -1;                 ///< Always `-1` on Nano
};
class PluginContext;
using RegisterFn       = esp_err_t (*)(PluginContext& ctx);
using LifecycleFn      = esp_err_t (*)(PluginContext& ctx);
using EventHandlerFn   = void (*)(const Event& evt);
using LogSinkFn        = void (*)(const char* level, const char* tag, const char* msg);
using HookFn           = uintptr_t (*)(uintptr_t arg1, uintptr_t arg2);
using TelemetryFn      = String (*)();
using TelemetryWarnFn  = bool (*)();
using CapabilitySinkFn = void (*)(const char* line);

/**
 * @brief Static plugin manifest constructed by `DEFINE_PLUGIN(...)`.
 */
struct PluginManifest {
    const char*   name       = nullptr; ///< Plugin name (auto-suffixed if duplicated)
    PluginVersion version    = {};      ///< Semantic version
    RegisterFn    onRegister = nullptr; ///< Phase 1 registration callback
    LifecycleFn   begin      = nullptr; ///< Phase 2 hardware/task start callback
    LifecycleFn   end        = nullptr; ///< Phase 3 hardware/task stop callback
};

// ============================================================================
// 2. PluginContext
// ============================================================================

/**
 * @brief Capability context passed to Tier 1 plugins on Nano.
 */
class PluginContext {
public:
    /** @brief Constructs a context bound to internal plugin index `pluginIdx`. */
    explicit PluginContext(uint8_t pluginIdx) : m_pluginIdx(pluginIdx) {}

    /** @brief Computes and returns the deterministic 16-bit FNV-1a `EventId` for `eventName`. */
    EventId registerEventEmitter(const char* eventName, bool remoteOnly = false);

    /** @brief Subscribes a synchronous handler for a specific hashed `eventName` with optional anti-echo tag. */
    bool subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag = 0);

    /** @brief Subscribes a wildcard synchronous handler for all posted events with optional anti-echo tag. */
    bool subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag = 0);

    /** @brief Registers a log sink callback (up to `kMaxNanoLogSinks` sinks). */
    bool registerLogSink(LogSinkFn sink);

    /** @brief Exposes a named function hook in Nano's compact hook table (up to `kMaxNanoHooks`). */
    bool exposeFunction(const char* funcName, HookFn fn);

    /** @brief Offloaded to higher tiers (retains compiled C++ defaults locally). */
    bool exposeSetting(const char*, const char*, const char*, SettingType, void*, const String&,
                       float = 0.0f, float = 0.0f, const char* = "any", const char* = nullptr,
                       bool = false, const char* = nullptr) { return true; }

    /** @brief Offloaded to higher tiers (emitted upstream via events or `E|` reports). */
    bool exposeTelemetry(const char*, const char*, const char*,
                         TelemetryFn = nullptr, TelemetryWarnFn = nullptr, const char* = nullptr) { return true; }

    /** @brief Offloaded to higher tiers (always returns `true`). */
    bool claimPin(int16_t, const char* = nullptr, bool = false) { return true; }

    /** @brief Offloaded to higher tiers. */
    void releasePin(int16_t) {}

    /** @brief Offloaded to higher tiers. */
    void releaseAllPins() {}

    /** @brief Offloaded to higher tiers (always returns `true`). */
    bool lockPin(int16_t, TickType_t = portMAX_DELAY) { return true; }

    /** @brief Offloaded to higher tiers. */
    void unlockPin(int16_t) {}

    /** @brief Offloaded to higher tiers (always returns `true`). */
    bool registerTaskStack(const char*, BaseType_t, TaskHandle_t) { return true; }

private:
    uint8_t m_pluginIdx; ///< Internal index in `NanoState::plugins`
};

// ============================================================================
// 3. Nano Kernel API Declarations & Inline Forwarding / Offload Stubs
// ============================================================================

/** @brief Registers a `PluginManifest` in Nano's compact table, auto-suffixing duplicate names. */
bool registerPlugin(PluginManifest& manifest);

/** @brief Executes Phase 1 (`onRegister`) across all registered plugins. */
esp_err_t initAllPlugins();

/** @brief Executes Phase 2 (`onBegin`) across all registered plugins. */
esp_err_t beginAllPlugins();

/** @brief Executes Phase 3 (`onEnd`) in reverse registration order. */
esp_err_t endAllPlugins();

/** @brief Formats a log line onto the stack and forwards it to attached log sinks. */
void writeLog(const char* level, const char* tag, const char* fmt, ...);

/** @brief Returns the active friendly name of this Nano node. */
const char* getDeviceName();

/** @brief Updates the active friendly name of this Nano node. */
bool setDeviceName(const char* newName);

/** @brief Returns total number of registered plugins on Nano. */
size_t getPluginCount();

/** @brief Retrieves name and version metadata for plugin index `idx`. */
bool getPluginInfo(size_t idx, PluginInfo& outInfo);

/** @brief Computes the deterministic 16-bit FNV-1a `EventId` for `eventName`. */
EventId findEventId(const char* eventName);

/** @brief Returns the most recently posted event name string. */
const char* getEventName(EventId id);

/** @brief Synchronously invokes matching event subscribers if `sourceTag` differs. */
bool postEvent(EventId id, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);

/** @brief Hashes `eventName` and synchronously dispatches it with optional anti-echo `sourceTag`. */
bool postEventByName(const char* eventName, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);

/** @brief ISR-safe event forwarder (dispatches directly to subscribers / `uart_lite`). */
inline bool postEventFromISR(EventId id, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0) {
    return postEvent(id, durationMs, param, sourceTag);
}

/** @brief Returns true if a hook matching `fullFuncName` (or its local suffix) is registered. */
bool hasFunction(const char* fullFuncName);

/** @brief Invokes a registered hook by full or local name, returning `fallback` if absent. */
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1 = 0, uintptr_t arg2 = 0, uintptr_t fallback = 0);

/** @brief Formats a stack string and passes it as `arg1` to `callFunction(...)`. */
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...);

/** @brief Emits the compact Nano handshake (`H|<name>|<version>|<cores>`) to `sink`. */
void syncCapabilities(CapabilitySinkFn sink);

/** @brief Parses and executes compact Nano edge opcodes (`Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|`). */
bool handleRemoteLine(const char* line, CapabilitySinkFn sink);

/** @brief Formats and emits a compact event report (`E|<evtId>|<val>`) to `sink`. */
void emitNanoEvent(CapabilitySinkFn sink, uint16_t evtId, int32_t val = 0);

/** @brief Formats and emits a compact fault report (`F|<faultCode>|<arg>`) to `sink`. */
void emitNanoFault(CapabilitySinkFn sink, uint16_t faultCode, int32_t arg = 0);
inline bool        setPluginEnabled(const char*, bool) { return false; }
inline size_t      getEventCount() { return 0; }
inline const char* getEventNameByIndex(size_t) { return "UNKNOWN"; }
inline bool        lockBusPin(int16_t, TickType_t = portMAX_DELAY) { return true; }
inline void        unlockBusPin(int16_t) {}
inline bool        isEventRemoteOnly(EventId) { return false; }
inline size_t      getSettingCount() { return 0; }
inline bool        getSetting(size_t, SettingDescriptor&) { return false; }
inline String      getSettingValueString(const SettingDescriptor& d) { return String(d.defVal); }
inline bool        setSettingFromString(const char*, const String&) { return false; }
inline bool        registerRemoteSetting(const char*, const char*, const char*, SettingType, const String&, float = 0.0f, float = 0.0f, bool = false) { return false; }
inline void        resetAllSettings() {}
inline bool        getSettingBool(const char*, bool fb = false) { return fb; }
inline float       getSettingFloat(const char*, float fb = 0.0f) { return fb; }
inline uint8_t     getSettingU8(const char*, uint8_t fb = 0) { return fb; }
inline String      getSettingString(const char*, const String& fb = "") { return fb; }
inline bool        registerRemoteTelemetry(const char*, const char*, const char*) { return false; }
inline bool        updateTelemetry(const char*, const String&, bool = false) { return false; }
inline size_t      getTelemetryCount() { return 0; }
inline bool        getTelemetry(size_t, TelemetryDescriptor&) { return false; }

/**
 * @brief Stack-allocated C++ stream helper backing `kernel.log(level, tag) << ...`.
 */
class LogStream {
public:
    /** @brief Starts a stack log buffer for `level` and `tag`. */
    LogStream(const char* level, const char* tag)
        : m_level(level ? level : "INFO"), m_tag(tag ? tag : "NANO") {}

    /** @brief Flushes the accumulated log line to `writeLog(...)` on scope exit. */
    ~LogStream() { writeLog(m_level, m_tag, "%s", m_buf); }

    LogStream& operator<<(const char* s)          { append(s ? s : ""); return *this; }
    LogStream& operator<<(const String& s)        { append(s.c_str()); return *this; }
    LogStream& operator<<(const PluginVersion& v) { append(v.str); return *this; }
    LogStream& operator<<(bool v)                 { append(v ? "true" : "false"); return *this; }

    LogStream& operator<<(int v) {
        char tmp[16]; std::snprintf(tmp, sizeof(tmp), "%d", v); append(tmp); return *this;
    }
    LogStream& operator<<(unsigned int v) {
        char tmp[16]; std::snprintf(tmp, sizeof(tmp), "%u", v); append(tmp); return *this;
    }
    LogStream& operator<<(uint32_t v) {
        char tmp[16]; std::snprintf(tmp, sizeof(tmp), "%lu", static_cast<unsigned long>(v)); append(tmp); return *this;
    }
    LogStream& operator<<(float v) {
        char tmp[20]; std::snprintf(tmp, sizeof(tmp), "%.2f", static_cast<double>(v)); append(tmp); return *this;
    }

private:
    void append(const char* s) {
        if (!s || m_len >= sizeof(m_buf) - 1) return;
        const size_t avail = (sizeof(m_buf) - 1) - m_len;
        std::strncpy(m_buf + m_len, s, avail);
        m_buf[sizeof(m_buf) - 1] = '\0';
        m_len += std::strlen(m_buf + m_len);
    }

    const char* m_level;
    const char* m_tag;
    char        m_buf[kLogLineLen] = {};
    size_t      m_len              = 0;
};

/**
 * @brief Proxy object allowing `kernel.name` to be read or assigned like a string.
 */
struct DeviceNameProxy {
    operator const char*() const { return getDeviceName(); }
    DeviceNameProxy& operator=(const char* newName)   { setDeviceName(newName); return *this; }
    DeviceNameProxy& operator=(const String& newName) { setDeviceName(newName.c_str()); return *this; }
};

/**
 * @brief Static constructor helper invoked by `DEFINE_PLUGIN(...)`.
 */
struct AutoPlugin {
    explicit AutoPlugin(PluginManifest& manifest) { registerPlugin(manifest); }
};

/**
 * @brief Global Tier 0 kernel facade (`kernel`) exposed to all Tier 1 plugins.
 */
struct PluginKernel {
    const char*     coreName = kCoreName;                                    ///< Immutable kernel name
    DeviceNameProxy name     = {};                                           ///< Editable node friendly name
    PluginVersion   version  = { kVersionMain, kVersionMinor, kVersionStep }; ///< Semantic kernel version

    /** @brief Runs Phase 1 (`initAllPlugins`) and Phase 2 (`beginAllPlugins`). */
    esp_err_t start() const;

    /** @brief Runs Phase 3 (`endAllPlugins`). */
    esp_err_t stop() const;

    /** @brief Creates a stack-allocated stream logger (`kernel.log("INFO", plugin.name) << ...`). */
    LogStream log(const char* level, const char* tag) const { return LogStream(level, tag); }

    /** @brief Emits a formatted `printf`-style log line. */
    void log(const char* level, const char* tag, const char* fmt, ...) const {
        if (!fmt) return;
        char msg[kLogLineLen];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(msg, sizeof(msg), fmt, args);
        va_end(args);
        writeLog(level, tag, "%s", msg);
    }

    /** @brief Clamps a FreeRTOS core ID safely for single-core and dual-core chips. */
    BaseType_t resolveCore(BaseType_t c) const { return pk::resolveCore(c); }

    /** @brief Emits the compact Nano handshake (`H|<name>|<version>|<cores>`) to `sink`. */
    void syncCapabilities(CapabilitySinkFn sink) const { pk::syncCapabilities(sink); }

    /** @brief Returns total number of registered plugins. */
    size_t getPluginCount() const { return pk::getPluginCount(); }

    /** @brief Retrieves metadata for plugin index `idx`. */
    bool getPluginInfo(size_t idx, PluginInfo& out) const { return pk::getPluginInfo(idx, out); }
};

} // namespace pk

extern pk::PluginKernel kernel;

#define _PK_CONCAT_IMPL(a, b) a##b
#define _PK_CONCAT(a, b)      _PK_CONCAT_IMPL(a, b)

/**
 * @brief Mandatory static self-registration macro for all Tier 1 plugins.
 */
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
