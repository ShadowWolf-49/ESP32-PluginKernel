/**
 * @file plugin_kernel.hpp
 * @brief Lean Autonomous Satellite Plugin Kernel (`ESP32-PluginKernelLite`).
 *
 * Provides full GPIO pin arbitration, shared-bus mutexes, self-healing conflict
 * auto-retry, an asynchronous FreeRTOS event dispatcher with kernel-level `sourceTag`
 * anti-echo filtering, automatic duplicate plugin name suffixing (`name_2`, `name_3`),
 * and Flash-pointer `CAP_*` capability streaming in ~4–5 KB of static SRAM.
 */

#pragma once

#include <Arduino.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace pk {

// ============================================================================
// USER-CONFIGURABLE LITE KERNEL CONSTANTS
// ============================================================================

constexpr const char* kCoreName          = "ESP32-PluginKernelLite"; ///< Core kernel identifier
constexpr uint8_t     kVersionMain       = 2;                        ///< Semantic major version
constexpr uint8_t     kVersionMinor      = 0;                        ///< Semantic minor version
constexpr uint8_t     kVersionStep       = 0;                        ///< Semantic patch/step version
constexpr const char* kDefaultDeviceName = "ESP32-Lite";             ///< Default satellite friendly name

constexpr BaseType_t  kEventTaskCore     = 1;                        ///< Preferred dispatcher core (clamped safely)
constexpr UBaseType_t kEventTaskPriority = 6;                        ///< Event dispatcher task priority
constexpr uint32_t    kEventTaskStack    = 3072;                     ///< Event dispatcher stack bytes
constexpr size_t      kEventQueueLen     = 24;                       ///< Async event queue depth

constexpr size_t      kMaxPlugins        = 12;                       ///< Max linked plugins
constexpr size_t      kMaxPins           = 20;                       ///< Max claimed GPIO pins
constexpr size_t      kMaxEvents         = 24;                       ///< Max registered event names
constexpr size_t      kMaxSubscriptions  = 32;                       ///< Max event subscriptions
constexpr size_t      kMaxLogSinks       = 2;                        ///< Max attached log sinks
constexpr size_t      kMaxFuncs          = 16;                       ///< Max exposed function hooks
constexpr size_t      kMaxSettings       = 24;                       ///< Max exposed settings
constexpr size_t      kMaxTelemetry      = 16;                       ///< Max exposed telemetry metrics
constexpr size_t      kEarlyLogCap       = 12;                       ///< Early-boot cached log lines
constexpr size_t      kEarlyFieldLen     = 96;                       ///< Max early-boot log line length
constexpr size_t      kMaxDeviceNameLen  = 32;                       ///< Max friendly device name length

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
 * @brief Automatic boot-order classification tiers.
 */
enum class PluginTier : uint8_t {
    STORAGE   = 10, ///< NVS/Flash persistence plugins
    LOGGING   = 20, ///< Log sink plugins
    DRIVER    = 30, ///< Hardware I/O & sensor drivers
    FEATURE   = 40, ///< State machines & automation features
    INTERFACE = 50  ///< Transport & UI bridges
};

using EventId = uint16_t;                ///< Numeric event handle
constexpr EventId kInvalidEvent = 0xFFFF; ///< Sentinel invalid event ID

/**
 * @brief Event payload structure queued and dispatched by `lite_evt_task`.
 */
struct Event {
    EventId   id         = kInvalidEvent; ///< Registered event ID
    uint32_t  durationMs = 0;             ///< Optional duration parameter in milliseconds
    uintptr_t param      = 0;             ///< Optional generic integer or pointer payload
    uint16_t  sourceTag  = 0;             ///< 0 = local; non-zero = skip subscriber with matching sourceTag
};

/**
 * @brief Supported configuration data types.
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
 * @brief Lean setting descriptor storing Flash pointers for `group` and `label`.
 */
struct SettingDescriptor {
    char        fullKey[32]   = {};                 ///< Prefixed setting key (`"<plugin>.<localKey>"`)
    const char* group         = nullptr;            ///< Flash pointer to UI group title
    const char* label         = nullptr;            ///< Flash pointer to UI display label
    SettingType type          = SettingType::FLOAT; ///< Value data type
    void*       varPtr        = nullptr;            ///< Bound SRAM variable pointer
    char        defVal[24]    = {};                 ///< Default value string
    char        shadowVal[24] = {};                 ///< Shadow value string
    float       minVal        = 0.0f;               ///< Minimum numeric bound
    float       maxVal        = 0.0f;               ///< Maximum numeric bound
    bool        allowZero     = false;              ///< Allow exact zero outside `[minVal, maxVal]`
};

/**
 * @brief Lean telemetry descriptor storing Flash pointers for `section` and `label`.
 */
struct TelemetryDescriptor {
    char            key[24]       = {};      ///< Prefixed telemetry key (`"<plugin>.<localKey>"`)
    const char*     section       = nullptr; ///< Flash pointer to UI section header
    const char*     label         = nullptr; ///< Flash pointer to UI card label
    String          (*getter)()   = nullptr; ///< Pull callback evaluated on demand
    bool            (*warnFn)()   = nullptr; ///< Optional warning predicate callback
    char            pushedVal[24] = {};      ///< Last pushed value string
    bool            pushedWarn    = false;   ///< Last pushed warning state
};

/**
 * @brief Runtime plugin status record returned by `getPluginInfo(...)`.
 */
struct PluginInfo {
    char          name[24]    = {};                  ///< Plugin name (auto-suffixed if duplicated)
    PluginVersion version     = {};                  ///< Plugin semantic version
    PluginTier    tier        = PluginTier::FEATURE; ///< Classified boot tier
    bool          registered  = false;               ///< True after `onRegister` succeeds
    bool          started     = false;               ///< True after `onBegin` succeeds
    bool          hasConflict = false;               ///< True if `onBegin` failed due to pin conflict
    int16_t       conflictPin = -1;                  ///< Conflicting GPIO number (`-1` if none)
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
 * @brief Capability context passed to Tier 1 plugins during lifecycle callbacks.
 */
class PluginContext {
public:
    /** @brief Constructs a context bound to internal plugin index `pluginIdx`. */
    explicit PluginContext(uint8_t pluginIdx) : m_pluginIdx(pluginIdx) {}

    /** @brief Registers an event name emitted by this plugin. */
    EventId registerEventEmitter(const char* eventName, bool remoteOnly = false);

    /** @brief Subscribes a handler to a specific event name with optional anti-echo `subscriberTag`. */
    bool subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag = 0);

    /** @brief Subscribes a wildcard handler to every posted event with optional anti-echo `subscriberTag`. */
    bool subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag = 0);

    /** @brief Registers a log sink callback. */
    bool registerLogSink(LogSinkFn sink);

    /** @brief Exposes a named function hook (`"<plugin>.<funcName>"`). */
    bool exposeFunction(const char* funcName, HookFn fn);

    /** @brief Binds a setting variable in SRAM and retains Flash pointers for `syncCapabilities`. */
    bool exposeSetting(const char* group, const char* label, const char* localKey,
                       SettingType type, void* varPtr, const String& defVal,
                       float minVal = 0.0f, float maxVal = 0.0f,
                       const char* stepStr = "any", const char* options = nullptr,
                       bool allowZero = false, const char* tag = nullptr);

    /** @brief Registers a live telemetry metric and retains Flash pointers for `syncCapabilities`. */
    bool exposeTelemetry(const char* section, const char* localKey, const char* label,
                         TelemetryFn getter = nullptr, TelemetryWarnFn warnFn = nullptr,
                         const char* tag = nullptr);

    /** @brief Claims exclusive or shared-bus ownership of a hardware GPIO pin. */
    bool claimPin(int16_t gpio, const char* purpose = nullptr, bool sharedBus = false);

    /** @brief Releases a single GPIO pin claimed by this plugin. */
    void releasePin(int16_t gpio);

    /** @brief Releases all GPIO pins claimed by this plugin. */
    void releaseAllPins();

    /** @brief Acquires the FreeRTOS mutex for a shared bus GPIO pin. */
    bool lockPin(int16_t gpio, TickType_t timeoutTicks = portMAX_DELAY);

    /** @brief Releases the FreeRTOS mutex for a shared bus GPIO pin. */
    void unlockPin(int16_t gpio);

    /** @brief Compatibility stub on Lite (returns `true`). */
    bool registerTaskStack(const char*, BaseType_t, TaskHandle_t) { return true; }

private:
    uint8_t m_pluginIdx; ///< Internal index in `LiteState::plugins`
};

// ============================================================================
// 3. Lite Kernel API Declarations
// ============================================================================

/** @brief Registers a Tier 1 plugin manifest prior to `kernel.start()`, auto-suffixing duplicate names. */
bool registerPlugin(PluginManifest& manifest);

/** @brief Executes Phase 1 (`onRegister`), sorts boot tiers, and flushes early logs. */
esp_err_t initAllPlugins();

/** @brief Executes Phase 2 (`onBegin`) and starts `lite_evt_task`. */
esp_err_t beginAllPlugins();

/** @brief Executes Phase 3 (`onEnd`) in reverse tier order and releases all pins. */
esp_err_t endAllPlugins();

/** @brief Formats and dispatches a log line (caching early-boot logs until `initAllPlugins` finishes). */
void writeLog(const char* level, const char* tag, const char* fmt, ...);

/** @brief Returns the active friendly name of this Lite node. */
const char* getDeviceName();

/** @brief Updates the active friendly name of this Lite node. */
bool setDeviceName(const char* newName);

/** @brief Returns total number of registered plugins. */
size_t getPluginCount();

/** @brief Retrieves runtime status metadata for plugin index `idx`. */
bool getPluginInfo(size_t idx, PluginInfo& outInfo);

/** @brief Acquires the shared-bus mutex associated with `gpio`. */
bool lockBusPin(int16_t gpio, TickType_t timeoutTicks = portMAX_DELAY);

/** @brief Releases the shared-bus mutex associated with `gpio`. */
void unlockBusPin(int16_t gpio);

/** @brief Looks up the numeric `EventId` for `eventName`. */
EventId findEventId(const char* eventName);

/** @brief Resolves `id` back to its registered event name string. */
const char* getEventName(EventId id);

/** @brief Returns true if `id` is marked remote-only. */
bool isEventRemoteOnly(EventId id);

/** @brief Enqueues an event onto the FreeRTOS event queue with optional anti-echo `sourceTag`. */
bool postEvent(EventId id, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);

/** @brief Looks up `eventName` and enqueues it onto the FreeRTOS event queue with optional `sourceTag`. */
bool postEventByName(const char* eventName, uint32_t durationMs = 0, uintptr_t param = 0, uint16_t sourceTag = 0);

/** @brief Returns true if `fullFuncName` (`"<plugin>.<func>"`) is exposed. */
bool hasFunction(const char* fullFuncName);

/** @brief Invokes a registered function hook by full name, returning `fallback` if absent. */
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1 = 0, uintptr_t arg2 = 0, uintptr_t fallback = 0);

/** @brief Formats a stack string and passes it as `arg1` to `callFunction(...)`. */
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...);
/** @brief Returns total number of registered settings on this Lite node. */
size_t getSettingCount();

/** @brief Retrieves setting descriptor `idx`. */
bool getSetting(size_t idx, SettingDescriptor& outDesc);

/** @brief Formats the current SRAM value of `desc` as a `String`. */
String getSettingValueString(const SettingDescriptor& desc);

/** @brief Parses and applies `rawVal` into the SRAM variable bound to `fullKey`. */
bool setSettingFromString(const char* fullKey, const String& rawVal);

/** @brief Resets all local settings back to their registered defaults. */
void resetAllSettings();

/** @brief Reads a boolean setting value by `fullKey`. */
bool getSettingBool(const char* fullKey, bool fallback = false);

/** @brief Reads a float setting value by `fullKey`. */
float getSettingFloat(const char* fullKey, float fallback = 0.0f);

/** @brief Reads an 8-bit unsigned setting value by `fullKey`. */
uint8_t getSettingU8(const char* fullKey, uint8_t fallback = 0);

/** @brief Reads a String setting value by `fullKey`. */
String getSettingString(const char* fullKey, const String& fallback = "");

/** @brief Updates a push-based telemetry slot by `fullKey`. */
bool updateTelemetry(const char* fullKey, const String& val, bool warn = false);

/** @brief Returns total number of exposed telemetry items on this Lite node. */
size_t getTelemetryCount();

/** @brief Retrieves telemetry descriptor `idx` for streaming. */
bool getTelemetry(size_t idx, TelemetryDescriptor& outDesc);

/** @brief Streams this Lite node's complete capability manifest (`CAP_*`) line-by-line to `sink`. */
void syncCapabilities(CapabilitySinkFn sink);

/** @brief Compatibility stub on Lite (returns `false`). */
inline bool handleRemoteLine(const char*, CapabilitySinkFn) { return false; }

/** @brief Compatibility stub on Lite (returns `false`). */
inline bool registerRemoteSetting(const char*, const char*, const char*, SettingType, const String&, float = 0.0f, float = 0.0f, bool = false) { return false; }

/** @brief Compatibility stub on Lite (returns `false`). */
inline bool registerRemoteTelemetry(const char*, const char*, const char*) { return false; }

/**
 * @brief Stack-allocated C++ stream helper backing `kernel.log(level, tag) << ...`.
 */
class LogStream {
public:
    /** @brief Starts a stack log buffer for `level` and `tag`. */
    LogStream(const char* level, const char* tag)
        : m_level(level ? level : "INFO"), m_tag(tag ? tag : "LITE") {}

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
    char        m_buf[kEarlyFieldLen] = {};
    size_t      m_len                 = 0;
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
    DeviceNameProxy name     = {};                                           ///< Editable satellite friendly name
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
        char msg[kEarlyFieldLen];
        va_list args;
        va_start(args, fmt);
        std::vsnprintf(msg, sizeof(msg), fmt, args);
        va_end(args);
        writeLog(level, tag, "%s", msg);
    }

    /** @brief Clamps a FreeRTOS core ID safely for single-core and dual-core chips. */
    BaseType_t resolveCore(BaseType_t c) const { return pk::resolveCore(c); }

    /** @brief Streams this Lite node's capability manifest (`CAP_*`) to `sink`. */
    void syncCapabilities(CapabilitySinkFn sink) const { pk::syncCapabilities(sink); }

    /** @brief Returns total number of registered plugins. */
    size_t getPluginCount() const { return pk::getPluginCount(); }

    /** @brief Retrieves runtime status metadata for plugin index `idx`. */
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
