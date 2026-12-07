/**
 * @file plugin_kernel_lite.cpp
 * @brief Implementation of the Lean Satellite Plugin Kernel (`ESP32-PluginKernelLite`).
 */

#include "plugin_kernel.hpp"
#include <cmath>
#include <freertos/portmacro.h>

namespace pk {
namespace {

constexpr size_t kMaxOwnersPerPin = 4; ///< Maximum shared-bus owners per GPIO pin

/**
 * @brief Internal registry slot for a linked Tier 1 plugin.
 */
struct RegisteredPlugin {
    PluginManifest manifest;                              ///< Static plugin manifest
    PluginTier     tier            = PluginTier::FEATURE; ///< Automatically assigned boot tier
    bool           isLogger        = false;               ///< True if `registerLogSink` was called
    bool           emitsLocalEvent = false;               ///< True if non-remote events are emitted
    bool           subscribesEvent = false;               ///< True if event subscriptions exist
    bool           exposesAssets   = false;               ///< True if hooks, settings, or telemetry exist
    bool           registered      = false;               ///< True after `onRegister` succeeds
    bool           started         = false;               ///< True after `onBegin` succeeds
    bool           hasConflict     = false;               ///< True if `onBegin` failed due to pin conflict
    int16_t        conflictPin     = -1;                  ///< Conflicting GPIO number (`-1` if none)
};

/**
 * @brief Hardware GPIO ownership and shared-bus mutex slot.
 */
struct PinSlot {
    int16_t           gpio                     = -1;      ///< Claimed GPIO number
    const char*       purpose                  = nullptr; ///< Flash pointer to pin description
    bool              sharedBus                = false;   ///< True if shared bus (I2C/SPI)
    const char*       owners[kMaxOwnersPerPin] = {};      ///< Owning plugin name pointers
    uint8_t           ownerCount               = 0;       ///< Active owner count
    SemaphoreHandle_t busMutex                 = nullptr; ///< Shared-bus FreeRTOS mutex
};

/**
 * @brief Registered event name and routing metadata.
 */
struct EventDef {
    char name[28]   = {};    ///< Uppercase event string
    bool remoteOnly = false; ///< True if consumed remotely without local producers
};

/**
 * @brief Event subscription binding (`eventId -> handler`) with anti-echo `subscriberTag`.
 */
struct EventSubscription {
    EventId        eventId       = kInvalidEvent; ///< Target event ID (`kInvalidEvent` = wildcard)
    const char*    pluginName    = nullptr;       ///< Subscribing plugin name
    EventHandlerFn handler       = nullptr;       ///< Asynchronous callback pointer
    uint16_t       subscriberTag = 0;             ///< Non-zero origin tag to suppress echo
};

/**
 * @brief Fixed-size early-boot log item cached before log sinks are attached.
 */
struct EarlyLogItem {
    char level[12]           = {}; ///< Severity label
    char tag[16]             = {}; ///< Source tag
    char msg[kEarlyFieldLen] = {}; ///< Formatted message text
};

/**
 * @brief Named function hook entry (`"<plugin>.<func>" -> HookFn`).
 */
struct ExposedFunc {
    char   fullName[32] = {};      ///< Prefixed hook name
    HookFn fn           = nullptr; ///< Callback function pointer
};

/**
 * @brief Complete static SRAM state of the Lite kernel.
 */
struct LiteState {
    portMUX_TYPE        mux                              = portMUX_INITIALIZER_UNLOCKED; ///< Spinlock
    QueueHandle_t       eventQueue                       = nullptr;                      ///< FreeRTOS event queue
    TaskHandle_t        eventTask                        = nullptr;                      ///< Event dispatcher task
    bool                bootCompleted                    = false;                        ///< True after `beginAllPlugins`

    String              deviceName                       = kDefaultDeviceName;           ///< Editable friendly name
    char                deviceNameBuf[kMaxDeviceNameLen] = {};                           ///< C-string return buffer
    bool                coreSettingRegistered            = false;                        ///< Core setting guard

    RegisteredPlugin    plugins[kMaxPlugins]             = {};                           ///< Plugin table
    char                namePool[kMaxPlugins][24]        = {};                           ///< Static name pool for auto-numbering
    size_t              pluginCount                      = 0;                            ///< Registered plugin count

    PinSlot             pins[kMaxPins]                   = {};                           ///< GPIO claim table
    size_t              pinCount                         = 0;                            ///< Claimed pin count

    EventDef            events[kMaxEvents]               = {};                           ///< Event name table
    size_t              eventCount                       = 0;                            ///< Registered event count

    EventSubscription   subs[kMaxSubscriptions]          = {};                           ///< Event subscription table
    size_t              subCount                         = 0;                            ///< Subscription count

    LogSinkFn           logSinks[kMaxLogSinks]           = {};                           ///< Registered log sinks
    size_t              logSinkCount                     = 0;                            ///< Log sink count
    EarlyLogItem        earlyLogs[kEarlyLogCap]          = {};                           ///< Early log ring buffer
    size_t              earlyLogCount                    = 0;                            ///< Cached early log count
    bool                earlyLogClosed                   = false;                        ///< True once flushed

    ExposedFunc         funcs[kMaxFuncs]                 = {};                           ///< Exposed hook table
    size_t              funcCount                        = 0;                            ///< Hook count

    SettingDescriptor   settings[kMaxSettings]           = {};                           ///< Exposed setting table
    size_t              settingCount                     = 0;                            ///< Setting count

    TelemetryDescriptor telem[kMaxTelemetry]             = {};                           ///< Exposed telemetry table
    size_t              telemCount                       = 0;                            ///< Telemetry count
};

/**
 * @brief Returns the singleton static Lite kernel state instance.
 * @return Reference to `LiteState`.
 */
LiteState& state() {
    static LiteState s;
    return s;
}

/**
 * @brief Safely copies `src` into fixed-size `dst` with guaranteed null termination.
 * @param dst Destination character buffer.
 * @param dstSize Capacity of `dst` in bytes.
 * @param src Null-terminated source string (nullable).
 */
inline void copyStr(char* dst, size_t dstSize, const char* src) {
    if (!dst || dstSize == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    std::strncpy(dst, src, dstSize - 1);
    dst[dstSize - 1] = '\0';
}

/**
 * @brief Lazily creates the FreeRTOS event queue in a thread-safe manner.
 */
void ensureEventQueue() {
    LiteState& st = state();
    if (st.eventQueue == nullptr) {
        QueueHandle_t q = xQueueCreate(kEventQueueLen, sizeof(Event));
        portENTER_CRITICAL(&st.mux);
        if (st.eventQueue == nullptr) { st.eventQueue = q; q = nullptr; }
        portEXIT_CRITICAL(&st.mux);
        if (q != nullptr) vQueueDelete(q);
    }
}

/**
 * @brief Registers an event name if absent and returns its numeric `EventId`.
 * @param eventName Unique uppercase event string.
 * @param remoteOnly True if event has no local emitter yet.
 * @return Assigned `EventId` or `kInvalidEvent` if full.
 */
EventId registerEventInternal(const char* eventName, bool remoteOnly) {
    if (!eventName || eventName[0] == '\0') return kInvalidEvent;
    LiteState& st = state();

    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.eventCount; ++i) {
        if (std::strcmp(st.events[i].name, eventName) == 0) {
            if (!remoteOnly) st.events[i].remoteOnly = false;
            portEXIT_CRITICAL(&st.mux);
            return static_cast<EventId>(i);
        }
    }
    if (st.eventCount >= kMaxEvents) {
        portEXIT_CRITICAL(&st.mux);
        return kInvalidEvent;
    }
    const EventId id = static_cast<EventId>(st.eventCount++);
    copyStr(st.events[id].name, sizeof(st.events[id].name), eventName);
    st.events[id].remoteOnly = remoteOnly;
    portEXIT_CRITICAL(&st.mux);
    return id;
}

/**
 * @brief Automatically classifies a plugin's boot tier from its declared capabilities.
 * @param p Registered plugin entry.
 * @return Computed `PluginTier`.
 */
PluginTier classifyPlugin(const RegisteredPlugin& p) {
    if (p.isLogger) return PluginTier::LOGGING;
    if (p.subscribesEvent && !p.emitsLocalEvent) return PluginTier::INTERFACE;
    if (!p.subscribesEvent && (p.emitsLocalEvent || p.exposesAssets)) return PluginTier::DRIVER;
    return PluginTier::FEATURE;
}
/**
 * @brief Flushes cached early-boot log messages to all registered sinks and retires the buffer.
 */
void flushAndRetireEarlyLogs() {
    LiteState& st = state();
    EarlyLogItem snapshot[kEarlyLogCap];
    LogSinkFn    sinks[kMaxLogSinks];
    size_t       itemCount = 0;
    size_t       sinkCount = 0;

    portENTER_CRITICAL(&st.mux);
    if (st.earlyLogClosed) { portEXIT_CRITICAL(&st.mux); return; }
    itemCount = st.earlyLogCount;
    for (size_t i = 0; i < itemCount; ++i) snapshot[i] = st.earlyLogs[i];
    sinkCount = st.logSinkCount;
    for (size_t i = 0; i < sinkCount; ++i) sinks[i] = st.logSinks[i];

    std::memset(st.earlyLogs, 0, sizeof(st.earlyLogs));
    st.earlyLogCount  = 0;
    st.earlyLogClosed = true;
    portEXIT_CRITICAL(&st.mux);

    for (size_t s = 0; s < sinkCount; ++s) {
        if (sinks[s] != nullptr) {
            for (size_t i = 0; i < itemCount; ++i) {
                sinks[s](snapshot[i].level, snapshot[i].tag, snapshot[i].msg);
            }
        }
    }
}

/**
 * @brief Clamps a numeric setting value within `[minVal, maxVal]`, honoring `allowZero`.
 * @param v Input floating-point value.
 * @param minVal Minimum bound.
 * @param maxVal Maximum bound.
 * @param allowZero True to permit exact `0.0f` outside `[minVal, maxVal]`.
 * @return Clamped value.
 */
float clampNumeric(float v, float minVal, float maxVal, bool allowZero) {
    if (allowZero && std::fabs(v) < 0.0001f) return 0.0f;
    if (maxVal > minVal) {
        if (v < minVal) return minVal;
        if (v > maxVal) return maxVal;
    }
    return v;
}

/**
 * @brief Registers `"kernel.deviceName"` into the Lite setting registry.
 */
void registerKernelDeviceNameSetting() {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (st.coreSettingRegistered || st.settingCount >= kMaxSettings) {
        portEXIT_CRITICAL(&st.mux);
        return;
    }
    st.coreSettingRegistered = true;
    SettingDescriptor& d = st.settings[st.settingCount++];
    copyStr(d.fullKey, sizeof(d.fullKey), "kernel.deviceName");
    d.group     = "System";
    d.label     = "Satellite Friendly Name";
    copyStr(d.defVal, sizeof(d.defVal), kDefaultDeviceName);
    copyStr(d.shadowVal, sizeof(d.shadowVal), kDefaultDeviceName);
    d.type      = SettingType::STRING;
    d.varPtr    = &st.deviceName;
    d.minVal    = 1.0f;
    d.maxVal    = static_cast<float>(kMaxDeviceNameLen - 1);
    d.allowZero = false;
    portEXIT_CRITICAL(&st.mux);
}

/**
 * @brief Checks whether `pluginName` is currently started (caller must hold `st.mux`).
 * @param st Kernel state reference.
 * @param pluginName Target plugin name.
 * @return True if plugin is started.
 */
bool isPluginStartedLocked(const LiteState& st, const char* pluginName) {
    if (!pluginName) return false;
    for (size_t i = 0; i < st.pluginCount; ++i) {
        if (std::strcmp(st.plugins[i].manifest.name, pluginName) == 0) {
            return st.plugins[i].started;
        }
    }
    return false;
}

/**
 * @brief Invokes `onBegin` for plugin `idx`, rolling back any claimed pins on failure.
 * @param idx Index in `st.plugins`.
 * @return `ESP_OK` on success, or error returned by `onBegin`.
 */
esp_err_t startSinglePlugin(size_t idx) {
    LiteState& st = state();
    if (idx >= st.pluginCount || !st.plugins[idx].registered || st.plugins[idx].started) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&st.mux);
    st.plugins[idx].hasConflict = false;
    st.plugins[idx].conflictPin = -1;
    portEXIT_CRITICAL(&st.mux);

    PluginContext ctx(static_cast<uint8_t>(idx));
    const esp_err_t err = st.plugins[idx].manifest.begin(ctx);
    if (err == ESP_OK) {
        portENTER_CRITICAL(&st.mux);
        st.plugins[idx].started     = true;
        st.plugins[idx].hasConflict = false;
        st.plugins[idx].conflictPin = -1;
        portEXIT_CRITICAL(&st.mux);
    } else {
        ctx.releaseAllPins();
        portENTER_CRITICAL(&st.mux);
        st.plugins[idx].started     = false;
        st.plugins[idx].hasConflict = true;
        portEXIT_CRITICAL(&st.mux);
    }
    return err;
}

/**
 * @brief Re-attempts `onBegin` for any conflicted plugin after a setting change.
 */
void retryConflictedPlugins() {
    LiteState& st = state();
    if (!st.bootCompleted) return;
    for (size_t i = 0; i < st.pluginCount; ++i) {
        portENTER_CRITICAL(&st.mux);
        const bool retry = (st.plugins[i].registered && !st.plugins[i].started && st.plugins[i].hasConflict);
        const char* pName = st.plugins[i].manifest.name;
        portEXIT_CRITICAL(&st.mux);
        if (retry && startSinglePlugin(i) == ESP_OK) {
            writeLog("INFO", "LITE", "Conflict resolved: '%s' enabled", pName);
        }
    }
}

/**
 * @brief Dedicated FreeRTOS event dispatcher task draining `st.eventQueue` with anti-echo filtering.
 * @param arg Unused task parameter.
 */
void eventDispatcherTask(void* arg) {
    (void)arg;
    LiteState& st = state();
    Event evt;
    while (true) {
        if (st.eventQueue != nullptr && xQueueReceive(st.eventQueue, &evt, portMAX_DELAY) == pdTRUE) {
            EventHandlerFn targets[kMaxSubscriptions];
            size_t targetCount = 0;
            portENTER_CRITICAL(&st.mux);
            for (size_t i = 0; i < st.subCount; ++i) {
                const EventSubscription& sub = st.subs[i];
                if (sub.handler != nullptr &&
                    isPluginStartedLocked(st, sub.pluginName) &&
                    (sub.eventId == kInvalidEvent || sub.eventId == evt.id) &&
                    (evt.sourceTag == 0 || sub.subscriberTag != evt.sourceTag)) {
                    targets[targetCount++] = sub.handler;
                }
            }
            portEXIT_CRITICAL(&st.mux);
            for (size_t i = 0; i < targetCount; ++i) targets[i](evt);
        }
    }
}

} // namespace
// ============================================================================
// PluginContext Implementation (Events, Logs & Hooks)
// ============================================================================

/**
 * @brief Registers an event name emitted by this plugin.
 * @param eventName Unique uppercase event string.
 * @param remoteOnly True if event is only consumed remotely.
 * @return Numeric `EventId` or `kInvalidEvent` if registry is full.
 */
EventId PluginContext::registerEventEmitter(const char* eventName, bool remoteOnly) {
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return kInvalidEvent;
    if (!remoteOnly) {
        portENTER_CRITICAL(&st.mux);
        st.plugins[m_pluginIdx].emitsLocalEvent = true;
        portEXIT_CRITICAL(&st.mux);
    }
    return registerEventInternal(eventName, remoteOnly);
}

/**
 * @brief Subscribes a handler to a specific event name with optional anti-echo `subscriberTag`.
 * @param eventName Target event name.
 * @param handler Callback invoked from the Lite event dispatcher task.
 * @param subscriberTag Optional non-zero tag used to suppress echo back to sender.
 * @return True if subscribed successfully.
 */
bool PluginContext::subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag) {
    if (!eventName || eventName[0] == '\0' || !handler) return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;
    const EventId id = registerEventInternal(eventName, true);
    if (id == kInvalidEvent) return false;

    portENTER_CRITICAL(&st.mux);
    const char* pName = st.plugins[m_pluginIdx].manifest.name;
    st.plugins[m_pluginIdx].subscribesEvent = true;
    for (size_t i = 0; i < st.subCount; ++i) {
        if (st.subs[i].pluginName == pName && st.subs[i].eventId == id && st.subs[i].handler == handler) {
            st.subs[i].subscriberTag = subscriberTag;
            portEXIT_CRITICAL(&st.mux);
            return true;
        }
    }
    if (st.subCount >= kMaxSubscriptions) { portEXIT_CRITICAL(&st.mux); return false; }
    st.subs[st.subCount++] = EventSubscription{id, pName, handler, subscriberTag};
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Subscribes a wildcard handler to every posted event with optional anti-echo `subscriberTag`.
 * @param handler Callback invoked for all events.
 * @param subscriberTag Optional non-zero tag used to suppress echo back to sender.
 * @return True if subscribed successfully.
 */
bool PluginContext::subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag) {
    if (!handler) return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;
    portENTER_CRITICAL(&st.mux);
    if (st.subCount >= kMaxSubscriptions) { portEXIT_CRITICAL(&st.mux); return false; }
    st.plugins[m_pluginIdx].subscribesEvent = true;
    st.subs[st.subCount++] = EventSubscription{kInvalidEvent, st.plugins[m_pluginIdx].manifest.name, handler, subscriberTag};
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Registers a log sink callback.
 * @param sink Callback receiving `(level, tag, msg)`.
 * @return True if registered successfully.
 */
bool PluginContext::registerLogSink(LogSinkFn sink) {
    if (!sink) return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;
    portENTER_CRITICAL(&st.mux);
    if (st.logSinkCount >= kMaxLogSinks) { portEXIT_CRITICAL(&st.mux); return false; }
    st.plugins[m_pluginIdx].isLogger = true;
    st.logSinks[st.logSinkCount++] = sink;
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Exposes a named function hook (`"<plugin>.<funcName>"`).
 * @param funcName Local unprefixed function name.
 * @param fn Callback function pointer.
 * @return True if registered successfully.
 */
bool PluginContext::exposeFunction(const char* funcName, HookFn fn) {
    if (!funcName || funcName[0] == '\0' || !fn) return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;
    char fullName[32];
    std::snprintf(fullName, sizeof(fullName), "%s.%s", st.plugins[m_pluginIdx].manifest.name, funcName);

    portENTER_CRITICAL(&st.mux);
    st.plugins[m_pluginIdx].exposesAssets = true;
    for (size_t i = 0; i < st.funcCount; ++i) {
        if (std::strcmp(st.funcs[i].fullName, fullName) == 0) {
            st.funcs[i].fn = fn;
            portEXIT_CRITICAL(&st.mux);
            return true;
        }
    }
    if (st.funcCount >= kMaxFuncs) { portEXIT_CRITICAL(&st.mux); return false; }
    copyStr(st.funcs[st.funcCount].fullName, sizeof(st.funcs[0].fullName), fullName);
    st.funcs[st.funcCount++].fn = fn;
    portEXIT_CRITICAL(&st.mux);
    return true;
}
// ============================================================================
// PluginContext Implementation (Settings, Telemetry & Pin Arbitration)
// ============================================================================

/**
 * @brief Binds a setting variable in SRAM and retains Flash pointers for `syncCapabilities`.
 * @param group Flash string literal for UI card grouping.
 * @param label Flash string literal for UI display label.
 * @param localKey Unprefixed setting key.
 * @param type Value data type.
 * @param varPtr Pointer to backing SRAM variable.
 * @param defVal Default value string.
 * @param minVal Optional minimum bound.
 * @param maxVal Optional maximum bound.
 * @param allowZero True to allow `0` outside `[minVal, maxVal]`.
 * @return True if registered successfully.
 */
bool PluginContext::exposeSetting(const char* group, const char* label, const char* localKey,
                                  SettingType type, void* varPtr, const String& defVal,
                                  float minVal, float maxVal, const char*,
                                  const char*, bool allowZero, const char*) {
    if (!localKey || localKey[0] == '\0') return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;

    char fullKey[32];
    std::snprintf(fullKey, sizeof(fullKey), "%s.%s", st.plugins[m_pluginIdx].manifest.name, localKey);

    portENTER_CRITICAL(&st.mux);
    st.plugins[m_pluginIdx].exposesAssets = true;
    size_t idx = st.settingCount;
    for (size_t i = 0; i < st.settingCount; ++i) {
        if (std::strcmp(st.settings[i].fullKey, fullKey) == 0) { idx = i; break; }
    }
    if (idx == st.settingCount) {
        if (st.settingCount >= kMaxSettings) { portEXIT_CRITICAL(&st.mux); return false; }
        ++st.settingCount;
    }
    SettingDescriptor& d = st.settings[idx];
    copyStr(d.fullKey, sizeof(d.fullKey), fullKey);
    d.group     = group ? group : "Satellite Node";
    d.label     = label ? label : localKey;
    copyStr(d.defVal, sizeof(d.defVal), defVal.c_str());
    copyStr(d.shadowVal, sizeof(d.shadowVal), defVal.c_str());
    d.type      = type;
    d.varPtr    = varPtr;
    d.minVal    = minVal;
    d.maxVal    = maxVal;
    d.allowZero = allowZero;
    portEXIT_CRITICAL(&st.mux);

    setSettingFromString(fullKey, defVal);
    return true;
}

/**
 * @brief Registers a live telemetry metric and retains Flash pointers for `syncCapabilities`.
 * @param section Flash string literal for UI section header.
 * @param localKey Unprefixed telemetry key.
 * @param label Flash string literal for UI card label.
 * @param getter Pull callback evaluated on demand.
 * @param warnFn Optional warning predicate callback.
 * @return True if registered successfully.
 */
bool PluginContext::exposeTelemetry(const char* section, const char* localKey, const char* label,
                                    TelemetryFn getter, TelemetryWarnFn warnFn, const char*) {
    if (!localKey || localKey[0] == '\0') return false;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;

    char fullKey[24];
    std::snprintf(fullKey, sizeof(fullKey), "%s.%s", st.plugins[m_pluginIdx].manifest.name, localKey);

    portENTER_CRITICAL(&st.mux);
    st.plugins[m_pluginIdx].exposesAssets = true;
    size_t idx = st.telemCount;
    for (size_t i = 0; i < st.telemCount; ++i) {
        if (std::strcmp(st.telem[i].key, fullKey) == 0) { idx = i; break; }
    }
    if (idx == st.telemCount) {
        if (st.telemCount >= kMaxTelemetry) { portEXIT_CRITICAL(&st.mux); return false; }
        ++st.telemCount;
    }
    TelemetryDescriptor& d = st.telem[idx];
    copyStr(d.key, sizeof(d.key), fullKey);
    d.section = section ? section : "Satellite Node";
    d.label   = label ? label : localKey;
    d.getter  = getter;
    d.warnFn  = warnFn;
    if (!getter && d.pushedVal[0] == '\0') copyStr(d.pushedVal, sizeof(d.pushedVal), "N/A");
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Claims exclusive or shared-bus ownership of a hardware GPIO pin.
 * @param gpio GPIO number (`< 0` treated as disabled/no-op).
 * @param purpose Flash string literal describing pin role.
 * @param sharedBus True for shared buses (I2C/SPI) to allocate a per-pin mutex.
 * @return True if claimed; false if blocked by a conflicting owner.
 */
bool PluginContext::claimPin(int16_t gpio, const char* purpose, bool sharedBus) {
    if (gpio < 0) return true;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;

    const char* myName      = st.plugins[m_pluginIdx].manifest.name;
    const char* conflictWho = nullptr;
    bool        needMutex   = false;
    size_t      slotIdx     = kMaxPins;

    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        if (st.pins[i].gpio == gpio) { slotIdx = i; break; }
    }

    if (slotIdx < st.pinCount) {
        PinSlot& slot = st.pins[slotIdx];
        for (uint8_t k = 0; k < slot.ownerCount; ++k) {
            if (slot.owners[k] == myName) { portEXIT_CRITICAL(&st.mux); return true; }
        }
        if (slot.sharedBus && sharedBus && slot.ownerCount < kMaxOwnersPerPin) {
            slot.owners[slot.ownerCount++] = myName;
            needMutex = (slot.busMutex == nullptr);
            portEXIT_CRITICAL(&st.mux);
            if (needMutex) {
                SemaphoreHandle_t m = xSemaphoreCreateMutex();
                portENTER_CRITICAL(&st.mux);
                if (slot.busMutex == nullptr) { slot.busMutex = m; m = nullptr; }
                portEXIT_CRITICAL(&st.mux);
                if (m != nullptr) vSemaphoreDelete(m);
            }
            return true;
        }
        conflictWho = (slot.ownerCount > 0 && slot.owners[0]) ? slot.owners[0] : "other";
        st.plugins[m_pluginIdx].hasConflict = true;
        st.plugins[m_pluginIdx].conflictPin = gpio;
        portEXIT_CRITICAL(&st.mux);
        writeLog("ERR", "PIN", "GPIO %d conflict: '%s' blocked by '%s'", gpio, myName, conflictWho);
        return false;
    }

    if (st.pinCount >= kMaxPins) { portEXIT_CRITICAL(&st.mux); return false; }
    PinSlot& s   = st.pins[st.pinCount++];
    s.gpio       = gpio;
    s.purpose    = purpose ? purpose : "GPIO";
    s.sharedBus  = sharedBus;
    s.owners[0]  = myName;
    s.ownerCount = 1;
    portEXIT_CRITICAL(&st.mux);

    if (sharedBus) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&st.mux);
        if (s.busMutex == nullptr) { s.busMutex = m; m = nullptr; }
        portEXIT_CRITICAL(&st.mux);
        if (m != nullptr) vSemaphoreDelete(m);
    }
    return true;
}

/**
 * @brief Releases a single GPIO pin claimed by this plugin.
 * @param gpio GPIO number to release.
 */
void PluginContext::releasePin(int16_t gpio) {
    if (gpio < 0) return;
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return;

    const char* myName = st.plugins[m_pluginIdx].manifest.name;
    SemaphoreHandle_t delMux = nullptr;

    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        PinSlot& slot = st.pins[i];
        if (slot.gpio != gpio) continue;
        for (uint8_t k = 0; k < slot.ownerCount; ++k) {
            if (slot.owners[k] == myName) {
                for (uint8_t m = k; m + 1 < slot.ownerCount; ++m) slot.owners[m] = slot.owners[m + 1];
                slot.owners[--slot.ownerCount] = nullptr;
                break;
            }
        }
        if (slot.ownerCount == 0) {
            delMux = slot.busMutex;
            for (size_t j = i; j + 1 < st.pinCount; ++j) st.pins[j] = st.pins[j + 1];
            st.pins[--st.pinCount] = PinSlot{};
        }
        break;
    }
    portEXIT_CRITICAL(&st.mux);
    if (delMux != nullptr) vSemaphoreDelete(delMux);
}

/**
 * @brief Releases all GPIO pins claimed by this plugin.
 */
void PluginContext::releaseAllPins() {
    LiteState& st = state();
    if (m_pluginIdx >= st.pluginCount) return;
    int16_t owned[kMaxPins];
    size_t count = 0;
    const char* myName = st.plugins[m_pluginIdx].manifest.name;

    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        for (uint8_t k = 0; k < st.pins[i].ownerCount; ++k) {
            if (st.pins[i].owners[k] == myName && count < kMaxPins) {
                owned[count++] = st.pins[i].gpio;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < count; ++i) releasePin(owned[i]);
}

/**
 * @brief Acquires the FreeRTOS mutex for a shared bus GPIO pin.
 * @param gpio Shared-bus GPIO number.
 * @param timeoutTicks FreeRTOS ticks to wait.
 * @return True if mutex was acquired.
 */
bool PluginContext::lockPin(int16_t gpio, TickType_t timeoutTicks) { return lockBusPin(gpio, timeoutTicks); }

/**
 * @brief Releases the FreeRTOS mutex for a shared bus GPIO pin.
 * @param gpio Shared-bus GPIO number.
 */
void PluginContext::unlockPin(int16_t gpio) { unlockBusPin(gpio); }
// ============================================================================
// Plugin Registration (with Auto-Numbering) & Boot Lifecycle
// ============================================================================

/**
 * @brief Registers a Tier 1 plugin manifest, auto-suffixing duplicate names (`name_2`, `name_3`, ...).
 * @param manifest Static manifest constructed by `DEFINE_PLUGIN(...)`.
 * @return True if registered in the sorted table.
 */
bool registerPlugin(PluginManifest& manifest) {
    if (!manifest.name || manifest.name[0] == '\0' || !manifest.onRegister || !manifest.begin || !manifest.end) {
        return false;
    }
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (st.pluginCount >= kMaxPlugins) { portEXIT_CRITICAL(&st.mux); return false; }

    char uniqueName[24];
    copyStr(uniqueName, sizeof(uniqueName), manifest.name);
    uint8_t suffix = 2;
    while (true) {
        bool exists = false;
        for (size_t i = 0; i < st.pluginCount; ++i) {
            if (std::strcmp(st.plugins[i].manifest.name, uniqueName) == 0) { exists = true; break; }
        }
        if (!exists) break;
        std::snprintf(uniqueName, sizeof(uniqueName), "%.19s_%u", manifest.name, static_cast<unsigned>(suffix++));
    }

    size_t idx = st.pluginCount;
    while (idx > 0 && std::strcmp(st.plugins[idx - 1].manifest.name, uniqueName) > 0) {
        st.plugins[idx] = st.plugins[idx - 1];
        --idx;
    }
    copyStr(st.namePool[st.pluginCount], sizeof(st.namePool[0]), uniqueName);
    manifest.name            = st.namePool[st.pluginCount];
    st.plugins[idx]          = RegisteredPlugin{};
    st.plugins[idx].manifest = manifest;
    ++st.pluginCount;
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Runs Phase 1 (`onRegister`), classifies boot tiers, sorts plugins, and flushes early logs.
 * @return `ESP_OK` if all plugins registered cleanly, or first error code.
 */
esp_err_t initAllPlugins() {
    ensureEventQueue();
    LiteState& st = state();
    esp_err_t overall = ESP_OK;

    for (size_t i = 0; i < st.pluginCount; ++i) {
        if (!st.plugins[i].registered) {
            PluginContext ctx(static_cast<uint8_t>(i));
            const esp_err_t err = st.plugins[i].manifest.onRegister(ctx);
            if (err == ESP_OK) st.plugins[i].registered = true;
            else if (overall == ESP_OK) overall = err;
        }
    }
    registerKernelDeviceNameSetting();

    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pluginCount; ++i) st.plugins[i].tier = classifyPlugin(st.plugins[i]);
    for (size_t i = 1; i < st.pluginCount; ++i) {
        RegisteredPlugin key = st.plugins[i];
        const uint8_t keyRank = static_cast<uint8_t>(key.tier);
        size_t j = i;
        while (j > 0) {
            const uint8_t prevRank = static_cast<uint8_t>(st.plugins[j - 1].tier);
            if (prevRank > keyRank || (prevRank == keyRank && std::strcmp(st.plugins[j - 1].manifest.name, key.manifest.name) > 0)) {
                st.plugins[j] = st.plugins[j - 1];
                --j;
            } else break;
        }
        st.plugins[j] = key;
    }
    portEXIT_CRITICAL(&st.mux);

    flushAndRetireEarlyLogs();
    return overall;
}

/**
 * @brief Runs Phase 2 (`onBegin`) on all registered plugins and starts the event dispatcher task.
 * @return `ESP_OK` if all plugins started cleanly, or first error code.
 */
esp_err_t beginAllPlugins() {
    LiteState& st = state();
    esp_err_t overall = ESP_OK;
    for (size_t i = 0; i < st.pluginCount; ++i) {
        if (st.plugins[i].registered && !st.plugins[i].started) {
            const esp_err_t err = startSinglePlugin(i);
            if (err != ESP_OK && overall == ESP_OK) overall = err;
        }
    }
    if (st.eventTask == nullptr && st.eventQueue != nullptr) {
        const BaseType_t core = resolveCore(kEventTaskCore);
        xTaskCreatePinnedToCore(&eventDispatcherTask, "lite_evt_task", kEventTaskStack,
                                nullptr, kEventTaskPriority, &st.eventTask, core);
    }
    st.bootCompleted = true;
    return overall;
}

/**
 * @brief Runs Phase 3 (`onEnd`) in reverse tier order and releases all pins.
 * @return `ESP_OK` if all plugins stopped cleanly, or first error code.
 */
esp_err_t endAllPlugins() {
    LiteState& st = state();
    st.bootCompleted = false;
    esp_err_t overall = ESP_OK;
    for (size_t i = st.pluginCount; i > 0; --i) {
        const size_t idx = i - 1;
        PluginContext ctx(static_cast<uint8_t>(idx));
        if (st.plugins[idx].started) {
            const esp_err_t err = st.plugins[idx].manifest.end(ctx);
            st.plugins[idx].started = false;
            if (err != ESP_OK && overall == ESP_OK) overall = err;
        }
        ctx.releaseAllPins();
        st.plugins[idx].hasConflict = false;
        st.plugins[idx].conflictPin = -1;
    }
    return overall;
}
// ============================================================================
// Logging, Inventory, Bus Locks, Async Event Bus & Function Hooks
// ============================================================================

/**
 * @brief Formats and dispatches a log line (caching early-boot logs until `initAllPlugins` completes).
 * @param level Severity tag (e.g., `"INFO"`, `"WARN"`, `"ERR"`).
 * @param tag Source module tag.
 * @param fmt `printf`-style format string.
 */
void writeLog(const char* level, const char* tag, const char* fmt, ...) {
    if (!fmt) return;
    char msg[kEarlyFieldLen];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    const char* lvlStr = level ? level : "INFO";
    const char* tagStr = tag ? tag : "SYS";

    LiteState& st = state();
    LogSinkFn sinks[kMaxLogSinks];
    size_t sinkCount = 0;

    portENTER_CRITICAL(&st.mux);
    if (!st.earlyLogClosed) {
        if (st.earlyLogCount < kEarlyLogCap) {
            EarlyLogItem& item = st.earlyLogs[st.earlyLogCount++];
            copyStr(item.level, sizeof(item.level), lvlStr);
            copyStr(item.tag, sizeof(item.tag), tagStr);
            copyStr(item.msg, sizeof(item.msg), msg);
        }
        portEXIT_CRITICAL(&st.mux);
        return;
    }
    sinkCount = st.logSinkCount;
    for (size_t i = 0; i < sinkCount; ++i) sinks[i] = st.logSinks[i];
    portEXIT_CRITICAL(&st.mux);

    for (size_t i = 0; i < sinkCount; ++i) {
        if (sinks[i] != nullptr) sinks[i](lvlStr, tagStr, msg);
    }
}

/**
 * @brief Returns the active friendly name of this Lite node.
 * @return Null-terminated friendly name string.
 */
const char* getDeviceName() {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    copyStr(st.deviceNameBuf, sizeof(st.deviceNameBuf), st.deviceName.c_str());
    portEXIT_CRITICAL(&st.mux);
    return st.deviceNameBuf;
}

/**
 * @brief Updates the active friendly name of this Lite node.
 * @param newName New null-terminated friendly name.
 * @return True if updated successfully.
 */
bool setDeviceName(const char* newName) {
    if (!newName || newName[0] == '\0') return false;
    return setSettingFromString("kernel.deviceName", String(newName));
}

/**
 * @brief Returns total number of registered plugins.
 * @return Registered plugin count.
 */
size_t getPluginCount() {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.pluginCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves runtime status metadata for plugin index `idx`.
 * @param idx Zero-based plugin index.
 * @param outInfo Destination `PluginInfo` struct.
 * @return True if `idx` is valid.
 */
bool getPluginInfo(size_t idx, PluginInfo& outInfo) {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.pluginCount) { portEXIT_CRITICAL(&st.mux); return false; }
    const RegisteredPlugin& p = st.plugins[idx];
    copyStr(outInfo.name, sizeof(outInfo.name), p.manifest.name);
    outInfo.version     = p.manifest.version;
    outInfo.tier        = p.tier;
    outInfo.registered  = p.registered;
    outInfo.started     = p.started;
    outInfo.hasConflict = p.hasConflict;
    outInfo.conflictPin = p.conflictPin;
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Acquires the shared-bus mutex associated with `gpio`.
 * @param gpio Shared-bus GPIO number.
 * @param timeoutTicks FreeRTOS ticks to wait.
 * @return True if mutex was acquired.
 */
bool lockBusPin(int16_t gpio, TickType_t timeoutTicks) {
    if (gpio < 0) return false;
    LiteState& st = state();
    SemaphoreHandle_t m = nullptr;
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        if (st.pins[i].gpio == gpio) { m = st.pins[i].busMutex; break; }
    }
    portEXIT_CRITICAL(&st.mux);
    return (m != nullptr) && (xSemaphoreTake(m, timeoutTicks) == pdTRUE);
}

/**
 * @brief Releases the shared-bus mutex associated with `gpio`.
 * @param gpio Shared-bus GPIO number.
 */
void unlockBusPin(int16_t gpio) {
    if (gpio < 0) return;
    LiteState& st = state();
    SemaphoreHandle_t m = nullptr;
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        if (st.pins[i].gpio == gpio) { m = st.pins[i].busMutex; break; }
    }
    portEXIT_CRITICAL(&st.mux);
    if (m != nullptr) xSemaphoreGive(m);
}

/**
 * @brief Looks up the numeric `EventId` for `eventName`.
 * @param eventName Uppercase event name string.
 * @return Assigned `EventId` or `kInvalidEvent` if not found.
 */
EventId findEventId(const char* eventName) {
    if (!eventName || eventName[0] == '\0') return kInvalidEvent;
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.eventCount; ++i) {
        if (std::strcmp(st.events[i].name, eventName) == 0) {
            portEXIT_CRITICAL(&st.mux);
            return static_cast<EventId>(i);
        }
    }
    portEXIT_CRITICAL(&st.mux);
    return kInvalidEvent;
}

/**
 * @brief Resolves `id` back to its registered event name string.
 * @param id Numeric `EventId`.
 * @return Event name string or `"UNKNOWN"`.
 */
const char* getEventName(EventId id) {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    const char* res = (id < st.eventCount) ? st.events[id].name : "UNKNOWN";
    portEXIT_CRITICAL(&st.mux);
    return res;
}

/**
 * @brief Returns true if `id` is marked remote-only.
 * @param id Numeric `EventId`.
 * @return True if remote-only.
 */
bool isEventRemoteOnly(EventId id) {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    const bool res = (id < st.eventCount) ? st.events[id].remoteOnly : false;
    portEXIT_CRITICAL(&st.mux);
    return res;
}

/**
 * @brief Enqueues an event onto the FreeRTOS event queue with optional anti-echo `sourceTag`.
 * @param id Numeric `EventId`.
 * @param durationMs Optional duration parameter in milliseconds.
 * @param param Optional generic integer or pointer payload.
 * @param sourceTag 0 for local events; non-zero origin tag to skip matching subscriber.
 * @return True if enqueued successfully.
 */
bool postEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if (id == kInvalidEvent) return false;
    ensureEventQueue();
    LiteState& st = state();
    if (st.eventQueue == nullptr) return false;
    const Event evt{id, durationMs, param, sourceTag};
    return xQueueSend(st.eventQueue, &evt, 0) == pdTRUE;
}

/**
 * @brief Looks up `eventName` and enqueues it onto the FreeRTOS event queue with optional `sourceTag`.
 * @param eventName Uppercase event name string.
 * @param durationMs Optional duration parameter in milliseconds.
 * @param param Optional generic integer or pointer payload.
 * @param sourceTag 0 for local events; non-zero origin tag to skip matching subscriber.
 * @return True if event exists and was enqueued.
 */
bool postEventByName(const char* eventName, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    const EventId id = findEventId(eventName);
    return (id != kInvalidEvent) && postEvent(id, durationMs, param, sourceTag);
}

/**
 * @brief Returns true if `fullFuncName` (`"<plugin>.<func>"`) is exposed.
 * @param fullFuncName Prefixed hook name.
 * @return True if hook exists.
 */
bool hasFunction(const char* fullFuncName) {
    if (!fullFuncName || fullFuncName[0] == '\0') return false;
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.funcCount; ++i) {
        if (std::strcmp(st.funcs[i].fullName, fullFuncName) == 0 && st.funcs[i].fn != nullptr) {
            portEXIT_CRITICAL(&st.mux);
            return true;
        }
    }
    portEXIT_CRITICAL(&st.mux);
    return false;
}

/**
 * @brief Invokes a registered function hook by full name, returning `fallback` if absent.
 * @param fullFuncName Prefixed hook name (`"<plugin>.<func>"`).
 * @param arg1 First generic argument.
 * @param arg2 Second generic argument.
 * @param fallback Return value if hook is not registered.
 * @return Hook return value or `fallback`.
 */
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1, uintptr_t arg2, uintptr_t fallback) {
    if (!fullFuncName || fullFuncName[0] == '\0') return fallback;
    LiteState& st = state();
    HookFn target = nullptr;
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.funcCount; ++i) {
        if (std::strcmp(st.funcs[i].fullName, fullFuncName) == 0) { target = st.funcs[i].fn; break; }
    }
    portEXIT_CRITICAL(&st.mux);
    return target ? target(arg1, arg2) : fallback;
}

/**
 * @brief Formats a stack string and passes it as `arg1` to `callFunction(...)`.
 * @param fullFuncName Prefixed hook name (`"<plugin>.<func>"`).
 * @param fmt `printf`-style format string.
 * @return Hook return value or `0` if hook is absent.
 */
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...) {
    if (!fullFuncName || !fmt || !hasFunction(fullFuncName)) return 0;
    char buf[128];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return callFunction(fullFuncName, reinterpret_cast<uintptr_t>(buf));
}
// ============================================================================
// Settings & Telemetry Accessors
// ============================================================================

/**
 * @brief Returns total number of registered settings on this Lite node.
 * @return Registered setting count.
 */
size_t getSettingCount() {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.settingCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves setting descriptor `idx`.
 * @param idx Zero-based setting index.
 * @param outDesc Destination `SettingDescriptor` struct.
 * @return True if `idx` is valid.
 */
bool getSetting(size_t idx, SettingDescriptor& outDesc) {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.settingCount) { portEXIT_CRITICAL(&st.mux); return false; }
    outDesc = st.settings[idx];
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Formats the current SRAM value of `desc` as a `String`.
 * @param desc Setting descriptor to read.
 * @return Formatted value string.
 */
String getSettingValueString(const SettingDescriptor& desc) {
    if (desc.varPtr == nullptr) return String(desc.defVal);
    switch (desc.type) {
        case SettingType::BOOL:    return (*static_cast<const bool*>(desc.varPtr)) ? "1" : "0";
        case SettingType::U8:      return String(*static_cast<const uint8_t*>(desc.varPtr));
        case SettingType::U16:     return String(*static_cast<const uint16_t*>(desc.varPtr));
        case SettingType::U32:     return String(*static_cast<const uint32_t*>(desc.varPtr));
        case SettingType::FLOAT:
        case SettingType::SECONDS: {
            String s(*static_cast<const float*>(desc.varPtr), 3);
            while (s.indexOf('.') >= 0 && (s.endsWith("0") || s.endsWith("."))) {
                const bool wasDot = s.endsWith(".");
                s.remove(s.length() - 1);
                if (wasDot) break;
            }
            return s;
        }
        case SettingType::STRING:  return *static_cast<const String*>(desc.varPtr);
    }
    return String(desc.defVal);
}

/**
 * @brief Parses and applies `rawVal` into the SRAM variable bound to `fullKey`, retrying conflicted plugins.
 * @param fullKey Prefixed setting key (`"<plugin>.<localKey>"`).
 * @param rawVal String value to parse and apply.
 * @return True if `fullKey` was found and updated.
 */
bool setSettingFromString(const char* fullKey, const String& rawVal) {
    if (!fullKey || fullKey[0] == '\0') return false;
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    size_t idx = st.settingCount;
    for (size_t i = 0; i < st.settingCount; ++i) {
        if (std::strcmp(st.settings[i].fullKey, fullKey) == 0) { idx = i; break; }
    }
    if (idx >= st.settingCount) { portEXIT_CRITICAL(&st.mux); return false; }

    SettingDescriptor& d = st.settings[idx];
    switch (d.type) {
        case SettingType::BOOL:
            if (d.varPtr) *static_cast<bool*>(d.varPtr) = (rawVal == "1" || rawVal.equalsIgnoreCase("true"));
            break;
        case SettingType::U8:
            if (d.varPtr) *static_cast<uint8_t*>(d.varPtr) = static_cast<uint8_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            break;
        case SettingType::U16:
            if (d.varPtr) *static_cast<uint16_t*>(d.varPtr) = static_cast<uint16_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            break;
        case SettingType::U32:
            if (d.varPtr) *static_cast<uint32_t*>(d.varPtr) = static_cast<uint32_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            break;
        case SettingType::FLOAT:
        case SettingType::SECONDS:
            if (d.varPtr) *static_cast<float*>(d.varPtr) = clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero);
            break;
        case SettingType::STRING: {
            String s = rawVal;
            if (d.maxVal > 0.0f && s.length() > static_cast<size_t>(d.maxVal)) s = s.substring(0, static_cast<size_t>(d.maxVal));
            if (d.varPtr) *static_cast<String*>(d.varPtr) = s;
            break;
        }
    }
    copyStr(d.shadowVal, sizeof(d.shadowVal), rawVal.c_str());
    portEXIT_CRITICAL(&st.mux);
    retryConflictedPlugins();
    return true;
}

/**
 * @brief Resets all local settings back to their registered defaults.
 */
void resetAllSettings() {
    const size_t count = getSettingCount();
    SettingDescriptor desc;
    for (size_t i = 0; i < count; ++i) {
        if (getSetting(i, desc)) setSettingFromString(desc.fullKey, String(desc.defVal));
    }
}

/**
 * @brief Reads a boolean setting value by `fullKey`.
 * @param fullKey Prefixed setting key.
 * @param fallback Default return value if key is absent.
 * @return Current boolean value or `fallback`.
 */
bool getSettingBool(const char* fullKey, bool fallback) {
    const size_t count = getSettingCount();
    SettingDescriptor desc;
    for (size_t i = 0; i < count; ++i) {
        if (getSetting(i, desc) && std::strcmp(desc.fullKey, fullKey) == 0) return getSettingValueString(desc) == "1";
    }
    return fallback;
}

/**
 * @brief Reads a float setting value by `fullKey`.
 * @param fullKey Prefixed setting key.
 * @param fallback Default return value if key is absent.
 * @return Current float value or `fallback`.
 */
float getSettingFloat(const char* fullKey, float fallback) {
    const size_t count = getSettingCount();
    SettingDescriptor desc;
    for (size_t i = 0; i < count; ++i) {
        if (getSetting(i, desc) && std::strcmp(desc.fullKey, fullKey) == 0) return getSettingValueString(desc).toFloat();
    }
    return fallback;
}

/**
 * @brief Reads an 8-bit unsigned setting value by `fullKey`.
 * @param fullKey Prefixed setting key.
 * @param fallback Default return value if key is absent.
 * @return Current `uint8_t` value or `fallback`.
 */
uint8_t getSettingU8(const char* fullKey, uint8_t fallback) {
    const size_t count = getSettingCount();
    SettingDescriptor desc;
    for (size_t i = 0; i < count; ++i) {
        if (getSetting(i, desc) && std::strcmp(desc.fullKey, fullKey) == 0) return static_cast<uint8_t>(getSettingValueString(desc).toInt());
    }
    return fallback;
}

/**
 * @brief Reads a String setting value by `fullKey`.
 * @param fullKey Prefixed setting key.
 * @param fallback Default return value if key is absent.
 * @return Current `String` value or `fallback`.
 */
String getSettingString(const char* fullKey, const String& fallback) {
    const size_t count = getSettingCount();
    SettingDescriptor desc;
    for (size_t i = 0; i < count; ++i) {
        if (getSetting(i, desc) && std::strcmp(desc.fullKey, fullKey) == 0) return getSettingValueString(desc);
    }
    return fallback;
}

/**
 * @brief Updates a push-based telemetry slot by `fullKey`.
 * @param fullKey Prefixed telemetry key (`"<plugin>.<localKey>"`).
 * @param val Formatted value string.
 * @param warn True to highlight warning state.
 * @return True if `fullKey` was found and updated.
 */
bool updateTelemetry(const char* fullKey, const String& val, bool warn) {
    if (!fullKey || fullKey[0] == '\0') return false;
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.telemCount; ++i) {
        if (std::strcmp(st.telem[i].key, fullKey) == 0) {
            copyStr(st.telem[i].pushedVal, sizeof(st.telem[i].pushedVal), val.c_str());
            st.telem[i].pushedWarn = warn;
            portEXIT_CRITICAL(&st.mux);
            return true;
        }
    }
    portEXIT_CRITICAL(&st.mux);
    return false;
}

/**
 * @brief Returns total number of exposed telemetry items on this Lite node.
 * @return Registered telemetry item count.
 */
size_t getTelemetryCount() {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.telemCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves telemetry descriptor `idx` for streaming.
 * @param idx Zero-based telemetry index.
 * @param outDesc Destination `TelemetryDescriptor` struct.
 * @return True if `idx` is valid.
 */
bool getTelemetry(size_t idx, TelemetryDescriptor& outDesc) {
    LiteState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.telemCount) { portEXIT_CRITICAL(&st.mux); return false; }
    outDesc = st.telem[idx];
    portEXIT_CRITICAL(&st.mux);
    return true;
}
// ============================================================================
// Capability Manifest Streaming (`CAP_*`) & Kernel Start/Stop
// ============================================================================

/**
 * @brief Streams this Lite node's complete capability manifest (`CAP_*`) line-by-line to `sink`.
 * @param sink Line-transmission callback.
 */
void syncCapabilities(CapabilitySinkFn sink) {
    if (sink == nullptr) return;
    LiteState& st = state();
    char line[160];

    std::snprintf(line, sizeof(line), "CAP_NODE|%s|%s|%s|%d",
                  getDeviceName(), kCoreName, kernel.version.str, static_cast<int>(portNUM_PROCESSORS));
    sink(line);

    portENTER_CRITICAL(&st.mux);
    const size_t pCount = st.pluginCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < pCount; ++i) {
        PluginInfo info;
        if (getPluginInfo(i, info)) {
            std::snprintf(line, sizeof(line), "CAP_PLG|%s|%s|%d|%d",
                          info.name, info.version.str, info.started ? 1 : 0, static_cast<int>(info.conflictPin));
            sink(line);
        }
    }

    portENTER_CRITICAL(&st.mux);
    const size_t pinCnt = st.pinCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < pinCnt; ++i) {
        portENTER_CRITICAL(&st.mux);
        const PinSlot s = st.pins[i];
        portEXIT_CRITICAL(&st.mux);
        const char* owner = (s.ownerCount > 1) ? "shared" : ((s.ownerCount == 1 && s.owners[0]) ? s.owners[0] : "");
        std::snprintf(line, sizeof(line), "CAP_PIN|%d|%s|%s|%d",
                      static_cast<int>(s.gpio), owner, s.purpose ? s.purpose : "GPIO", s.sharedBus ? 1 : 0);
        sink(line);
    }

    portENTER_CRITICAL(&st.mux);
    const size_t evtCnt = st.eventCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < evtCnt; ++i) {
        portENTER_CRITICAL(&st.mux);
        const EventDef e = st.events[i];
        portEXIT_CRITICAL(&st.mux);
        if (!e.remoteOnly) {
            std::snprintf(line, sizeof(line), "CAP_EVT|PUB|%s", e.name);
            sink(line);
        }
    }

    portENTER_CRITICAL(&st.mux);
    const size_t setCnt = st.settingCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < setCnt; ++i) {
        portENTER_CRITICAL(&st.mux);
        const SettingDescriptor s = st.settings[i];
        portEXIT_CRITICAL(&st.mux);
        if (std::strcmp(s.fullKey, "kernel.deviceName") == 0) continue;
        std::snprintf(line, sizeof(line), "CAP_SET|%s|%s|%s|%u|%s|%.2f|%.2f|%d",
                      s.group ? s.group : "Satellite Node",
                      s.label ? s.label : s.fullKey,
                      s.fullKey,
                      static_cast<unsigned>(s.type),
                      s.defVal,
                      static_cast<double>(s.minVal),
                      static_cast<double>(s.maxVal),
                      s.allowZero ? 1 : 0);
        sink(line);
    }

    portENTER_CRITICAL(&st.mux);
    const size_t telCnt = st.telemCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < telCnt; ++i) {
        portENTER_CRITICAL(&st.mux);
        const TelemetryDescriptor t = st.telem[i];
        portEXIT_CRITICAL(&st.mux);
        std::snprintf(line, sizeof(line), "CAP_TEL|%s|%s|%s",
                      t.section ? t.section : "Satellite Node",
                      t.key,
                      t.label ? t.label : t.key);
        sink(line);
    }

    portENTER_CRITICAL(&st.mux);
    const size_t fnCnt = st.funcCount;
    portEXIT_CRITICAL(&st.mux);
    for (size_t i = 0; i < fnCnt; ++i) {
        portENTER_CRITICAL(&st.mux);
        const ExposedFunc f = st.funcs[i];
        portEXIT_CRITICAL(&st.mux);
        std::snprintf(line, sizeof(line), "CAP_FN|%s", f.fullName);
        sink(line);
    }

    std::snprintf(line, sizeof(line), "CAP_END|%s", getDeviceName());
    sink(line);
}

/**
 * @brief Runs Phase 1 (`initAllPlugins`) and Phase 2 (`beginAllPlugins`).
 * @return `ESP_OK` on clean startup, or first error code.
 */
esp_err_t PluginKernel::start() const {
    esp_err_t err = initAllPlugins();
    esp_err_t bErr = beginAllPlugins();
    return (err != ESP_OK) ? err : bErr;
}

/**
 * @brief Runs Phase 3 (`endAllPlugins`).
 * @return `ESP_OK` on clean shutdown, or first error code.
 */
esp_err_t PluginKernel::stop() const {
    return endAllPlugins();
}

} // namespace pk

pk::PluginKernel kernel;
