/**
 * @file plugin_kernel.hpp
 * @brief Domain-Blind Tier 0 Primary Controller Kernel (`ESP32-PluginKernel`).
 *
 * Provides full GPIO pin arbitration, shared-bus mutexes, self-healing conflict
 * auto-retry, an asynchronous FreeRTOS event dispatcher with kernel-level `sourceTag`
 * anti-echo filtering, automatic duplicate plugin name suffixing (`name_2`, `name_3`),
 * task stack watermark diagnostics, and dynamic remote setting/telemetry hosting.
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
// USER-CONFIGURABLE PRIMARY KERNEL CONSTANTS
// ============================================================================

constexpr const char* kCoreName          = "ESP32-PluginKernel"; ///< Core kernel identifier
constexpr uint8_t     kVersionMain       = 2;                    ///< Semantic major version
constexpr uint8_t     kVersionMinor      = 0;                    ///< Semantic minor version
constexpr uint8_t     kVersionStep       = 0;                    ///< Semantic patch/step version
constexpr const char* kDefaultDeviceName = "ESP32-Primary";      ///< Default controller friendly name

constexpr BaseType_t  kEventTaskCore     = 1;                    ///< Preferred dispatcher core (clamped safely)
constexpr UBaseType_t kEventTaskPriority = 6;                    ///< Event dispatcher task priority
constexpr uint32_t    kEventTaskStack    = 4096;                 ///< Event dispatcher stack bytes
constexpr size_t      kEventQueueLen     = 48;                   ///< Async event queue depth

constexpr size_t      kMaxPlugins        = 20;                   ///< Max linked plugins
constexpr size_t      kMaxPins           = 32;                   ///< Max claimed GPIO pins
constexpr size_t      kMaxEvents         = 36;                   ///< Max registered event names
constexpr size_t      kMaxSubscriptions  = 48;                   ///< Max event subscriptions
constexpr size_t      kMaxLogSinks       = 4;                    ///< Max attached log sinks
constexpr size_t      kMaxFuncs          = 24;                   ///< Max exposed function hooks
constexpr size_t      kMaxGroups         = 16;                   ///< Max UI setting group cards
constexpr size_t      kMaxSettings       = 48;                   ///< Max local + remote settings
constexpr size_t      kMaxTelemetry      = 32;                   ///< Max local + remote telemetry metrics
constexpr size_t      kMaxStacks         = 16;                   ///< Max monitored FreeRTOS task stacks
constexpr size_t      kEarlyLogCap       = 24;                   ///< Early-boot cached log lines
constexpr size_t      kEarlyFieldLen     = 128;                  ///< Max early-boot log line length
constexpr size_t      kMaxDeviceNameLen  = 32;                   ///< Max friendly device name length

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
 * @brief Event payload structure queued and dispatched to subscribers.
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
 * @brief Full setting descriptor supporting local SRAM bindings and remote satellite proxies.
 */
struct SettingDescriptor {
    char        fullKey[36]   = {};                 ///< Prefixed setting key (`"<plugin>.<localKey>"`)
    char        group[32]     = {};                 ///< UI card group title
    char        label[40]     = {};                 ///< UI human-readable label
    SettingType type          = SettingType::FLOAT; ///< Value data type
    void*       varPtr        = nullptr;            ///< Bound SRAM variable pointer (`nullptr` if remote)
    char        defVal[32]    = {};                 ///< Default value string
    char        shadowVal[32] = {};                 ///< Current formatted value string
    float       minVal        = 0.0f;               ///< Minimum numeric bound
    float       maxVal        = 0.0f;               ///< Maximum numeric bound
    char        stepStr[12]   = "any";              ///< Input step hint (`"1"`, `"0.1"`, `"any"`)
    char        options[64]   = {};                 ///< Optional pipe-separated enum options
    char        tag[20]       = {};                 ///< Optional UI filter tag
    bool        allowZero     = false;              ///< Allow exact zero outside `[minVal, maxVal]`
    bool        isRemote      = false;              ///< True if discovered from a satellite node
};

/**
 * @brief Full telemetry descriptor supporting pull callbacks and push/remote values.
 */
struct TelemetryDescriptor {
    char            section[32]   = {};      ///< UI section header
    char            key[32]       = {};      ///< Prefixed telemetry key (`"<plugin>.<localKey>"`)
    char            label[36]     = {};      ///< UI card label
    char            tag[20]       = {};      ///< Optional UI filter tag
    String          (*getter)()   = nullptr; ///< Pull callback evaluated on demand
    bool            (*warnFn)()   = nullptr; ///< Optional warning predicate callback
    char            pushedVal[32] = {};      ///< Last pushed or remote value string
    bool            pushedWarn    = false;   ///< Last pushed warning state
    bool            isRemote      = false;   ///< True if discovered from a satellite node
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

/**
 * @brief Hardware GPIO ownership record returned by `getPinInfo(...)`.
 */
struct PinInfo {
    int16_t gpio         = -1;    ///< Claimed GPIO number
    bool    sharedBus    = false; ///< True if shared bus (I2C/SPI)
    char    purpose[32]  = {};    ///< Human-readable pin role
    char    owner[24]    = {};    ///< Owning plugin name or `"shared"`
};

/**
 * @brief Monitored FreeRTOS task stack diagnostic record returned by `getTaskStackInfo(...)`.
 */
struct TaskStackInfo {
    char         name[28] = {};      ///< Task label
    BaseType_t   core     = 0;       ///< Pinned CPU core
    TaskHandle_t handle   = nullptr; ///< FreeRTOS task handle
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

    /** @brief Binds a setting variable in SRAM and registers it for UI & persistence. */
    bool exposeSetting(const char* group, const char* label, const char* localKey,
                       SettingType type, void* varPtr, const String& defVal,
                       float minVal = 0.0f, float maxVal = 0.0f,
                       const char* stepStr = "any", const char* options = nullptr,
                       bool allowZero = false, const char* tag = nullptr);

    /** @brief Registers a live telemetry metric for UI & federation streaming. */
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

    /** @brief Registers a FreeRTOS task handle for stack high-water mark diagnostics. */
    bool registerTaskStack(const char* taskLabel, BaseType_t core, TaskHandle_t handle);

private:
    uint8_t m_pluginIdx; ///< Internal index in `PrimaryState::plugins`
};
// ============================================================================
// 3. Primary Kernel API Declarations
// ============================================================================

/** @brief Registers a Tier 1 plugin manifest prior to `kernel.start()`, auto-suffixing duplicate names. */
bool registerPlugin(PluginManifest& manifest);

/** @brief Executes Phase 1 (`onRegister`), sorts boot tiers, and flushes early logs. */
esp_err_t initAllPlugins();

/** @brief Executes Phase 2 (`onBegin`) and starts `pk_evt_task`. */
esp_err_t beginAllPlugins();

/** @brief Executes Phase 3 (`onEnd`) in reverse tier order and releases all pins. */
esp_err_t endAllPlugins();

/** @brief Formats and dispatches a log line (caching early-boot logs until `initAllPlugins` finishes). */
void writeLog(const char* level, const char* tag, const char* fmt, ...);

/** @brief Returns the active friendly name of this Primary node. */
const char* getDeviceName();

/** @brief Updates the active friendly name of this Primary node. */
bool setDeviceName(const char* newName);

/** @brief Returns total number of registered plugins. */
size_t getPluginCount();

/** @brief Retrieves runtime status metadata for plugin index `idx`. */
bool getPluginInfo(size_t idx, PluginInfo& outInfo);

/** @brief Returns total number of claimed GPIO pins. */
size_t getPinCount();

/** @brief Retrieves hardware GPIO claim info for index `idx`. */
bool getPinInfo(size_t idx, PinInfo& outInfo);

/** @brief Acquires the shared-bus mutex associated with `gpio`. */
bool lockBusPin(int16_t gpio, TickType_t timeoutTicks = portMAX_DELAY);

/** @brief Releases the shared-bus mutex associated with `gpio`. */
void unlockBusPin(int16_t gpio);

/** @brief Returns total number of monitored FreeRTOS task stacks. */
size_t getTaskStackCount();

/** @brief Retrieves monitored FreeRTOS task stack info for index `idx`. */
bool getTaskStackInfo(size_t idx, TaskStackInfo& outInfo);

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

/** @brief Returns total number of registered UI setting groups. */
size_t getGroupCount();

/** @brief Returns the UI group title at index `idx`. */
const char* getGroupName(size_t idx);

/** @brief Returns total number of registered local + remote settings. */
size_t getSettingCount();

/** @brief Retrieves setting descriptor `idx`. */
bool getSetting(size_t idx, SettingDescriptor& outDesc);

/** @brief Formats the current SRAM or shadow value of `desc` as a `String`. */
String getSettingValueString(const SettingDescriptor& desc);

/** @brief Parses and applies `rawVal` to `fullKey`, persists via `storage.save`, and retries conflicted plugins. */
bool setSettingFromString(const char* fullKey, const String& rawVal);

/** @brief Dynamically registers a satellite setting discovered via `CAP_SET`. */
bool registerRemoteSetting(const char* group, const char* label, const char* fullKey,
                           SettingType type, const String& defVal,
                           float minVal = 0.0f, float maxVal = 0.0f, bool allowZero = false);

/** @brief Resets all settings back to their registered defaults. */
void resetAllSettings();

/** @brief Reads a boolean setting value by `fullKey`. */
bool getSettingBool(const char* fullKey, bool fallback = false);

/** @brief Reads a float setting value by `fullKey`. */
float getSettingFloat(const char* fullKey, float fallback = 0.0f);

/** @brief Reads an 8-bit unsigned setting value by `fullKey`. */
uint8_t getSettingU8(const char* fullKey, uint8_t fallback = 0);

/** @brief Reads a String setting value by `fullKey`. */
String getSettingString(const char* fullKey, const String& fallback = "");

/** @brief Dynamically registers a satellite telemetry card discovered via `CAP_TEL`. */
bool registerRemoteTelemetry(const char* section, const char* fullKey, const char* label);

/** @brief Updates a push-based or remote telemetry slot by `fullKey`. */
bool updateTelemetry(const char* fullKey, const String& val, bool warn = false);

/** @brief Returns total number of local + remote telemetry items. */
size_t getTelemetryCount();

/** @brief Retrieves telemetry descriptor `idx`. */
bool getTelemetry(size_t idx, TelemetryDescriptor& outDesc);

/** @brief Emits this Primary node's identity frames (`CAP_NODE` + `CAP_END`) to `sink`. */
void syncCapabilities(CapabilitySinkFn sink);

/** @brief Compatibility stub on Primary (returns `false`). */
inline bool handleRemoteLine(const char*, CapabilitySinkFn) { return false; }
/**
 * @brief Stack-allocated C++ stream helper backing `kernel.log(level, tag) << ...`.
 */
class LogStream {
public:
    /** @brief Starts a stack log buffer for `level` and `tag`. */
    LogStream(const char* level, const char* tag)
        : m_level(level ? level : "INFO"), m_tag(tag ? tag : "SYS") {}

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
    const char*     coreName = kCoreName;                                    ///(vMain),                                    \
          static_cast<uint8_t>(vMinor),                                   \
          static_cast<uint8_t>(vStep) },                                  \
        (fnReg),                                                          \
        (fnBegin),                                                        \
        (fnEnd)                                                           \
    };                                                                    \
    static pk::AutoPlugin _PK_CONCAT(_sAutoPlugin_, __COUNTER__)(plugin)
