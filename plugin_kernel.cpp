/**
 * @file plugin_kernel.cpp
 * @brief Implementation of the Domain-Blind Tier 0 Plugin Kernel (`ESP32-PluginKernel`).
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
    bool           isStorage       = false;               ///< True if `storage.load` / `storage.save` exposed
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
    char              purpose[32]              = {};      ///< Pin purpose description
    bool              sharedBus                = false;   ///< True if shared bus (I2C/SPI)
    const char*       owners[kMaxOwnersPerPin] = {};      ///< Owning plugin name pointers
    uint8_t           ownerCount               = 0;       ///< Active owner count
    SemaphoreHandle_t busMutex                 = nullptr; ///< Shared-bus FreeRTOS mutex
};

/**
 * @brief Registered event name and routing metadata.
 */
struct EventDef {
    char name[32]   = {};    ///< Uppercase event string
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
    char tag[20]             = {}; ///< Source tag
    char msg[kEarlyFieldLen] = {}; ///< Formatted message text
};

/**
 * @brief Named function hook entry (`"<plugin>.<func>" -> HookFn`).
 */
struct ExposedFunc {
    char   fullName[40] = {};      ///< Prefixed hook name
    HookFn fn           = nullptr; ///< Callback function pointer
};

/**
 * @brief Complete static SRAM state of the Primary kernel.
 */
struct PrimaryState {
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

    char                groups[kMaxGroups][32]           = {};                           ///< UI group titles
    size_t              groupCount                       = 0;                            ///< Group count

    SettingDescriptor   settings[kMaxSettings]           = {};                           ///< Local + remote settings
    size_t              settingCount                     = 0;                            ///< Setting count

    TelemetryDescriptor telem[kMaxTelemetry]             = {};                           ///< Local + remote telemetry
    size_t              telemCount                       = 0;                            ///< Telemetry count

    TaskStackInfo       stacks[kMaxStacks]               = {};                           ///< Monitored task stacks
    size_t              stackCount                       = 0;                            ///< Stack count
};

/**
 * @brief Returns the singleton static Primary kernel state instance.
 * @return Reference to `PrimaryState`.
 */
PrimaryState& state() {
    static PrimaryState s;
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();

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
    if (p.isStorage) return PluginTier::STORAGE;
    if (p.isLogger) return PluginTier::LOGGING;
    if (p.subscribesEvent && !p.emitsLocalEvent) return PluginTier::INTERFACE;
    if (!p.subscribesEvent && (p.emitsLocalEvent || p.exposesAssets)) return PluginTier::DRIVER;
    return PluginTier::FEATURE;
}

/**
 * @brief Flushes cached early-boot log messages to all registered sinks and retires the buffer.
 */
void flushAndRetireEarlyLogs() {
    PrimaryState& st = state();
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
 * @brief Registers a UI setting group name if not already present (caller must hold `st.mux`).
 * @param st Primary state reference.
 * @param group Group title string.
 */
void ensureGroupLocked(PrimaryState& st, const char* group) {
    if (!group || group[0] == '\0') return;
    for (size_t i = 0; i < st.groupCount; ++i) {
        if (std::strcmp(st.groups[i], group) == 0) return;
    }
    if (st.groupCount < kMaxGroups) {
        copyStr(st.groups[st.groupCount++], sizeof(st.groups[0]), group);
    }
}

/**
 * @brief Loads a setting value from the Tier 10 `storage` plugin if available.
 * @param fullKey Prefixed setting key.
 * @param defVal Default fallback string.
 * @return Loaded value string or `defVal`.
 */
String loadFromStorageIfPresent(const char* fullKey, const String& defVal) {
    if (!hasFunction("storage.load")) return defVal;
    String buf = defVal;
    callFunction("storage.load", reinterpret_cast<uintptr_t>(fullKey), reinterpret_cast<uintptr_t>(&buf));
    return buf;
}

/**
 * @brief Persists a setting value through the Tier 10 `storage` plugin if available.
 * @param fullKey Prefixed setting key.
 * @param val Value string to save.
 */
void saveToStorageIfPresent(const char* fullKey, const String& val) {
    if (!hasFunction("storage.save")) return;
    callFunction("storage.save", reinterpret_cast<uintptr_t>(fullKey), reinterpret_cast<uintptr_t>(val.c_str()));
}

/**
 * @brief Registers `"kernel.deviceName"` into the Primary setting registry.
 */
void registerKernelDeviceNameSetting() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (st.coreSettingRegistered || st.settingCount >= kMaxSettings) {
        portEXIT_CRITICAL(&st.mux);
        return;
    }
    st.coreSettingRegistered = true;
    ensureGroupLocked(st, "System");
    SettingDescriptor& d = st.settings[st.settingCount++];
    copyStr(d.fullKey, sizeof(d.fullKey), "kernel.deviceName");
    copyStr(d.group, sizeof(d.group), "System");
    copyStr(d.label, sizeof(d.label), "Controller Friendly Name");
    copyStr(d.defVal, sizeof(d.defVal), kDefaultDeviceName);
    copyStr(d.shadowVal, sizeof(d.shadowVal), kDefaultDeviceName);
    d.type      = SettingType::STRING;
    d.varPtr    = &st.deviceName;
    d.minVal    = 1.0f;
    d.maxVal    = static_cast<float>(kMaxDeviceNameLen - 1);
    d.allowZero = false;
    portEXIT_CRITICAL(&st.mux);

    const String initial = loadFromStorageIfPresent("kernel.deviceName", kDefaultDeviceName);
    setSettingFromString("kernel.deviceName", initial);
}

/**
 * @brief Checks whether `pluginName` is currently started (caller must hold `st.mux`).
 * @param st Kernel state reference.
 * @param pluginName Target plugin name.
 * @return True if plugin is started.
 */
bool isPluginStartedLocked(const PrimaryState& st, const char* pluginName) {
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
    if (!st.bootCompleted) return;
    for (size_t i = 0; i < st.pluginCount; ++i) {
        portENTER_CRITICAL(&st.mux);
        const bool retry = (st.plugins[i].registered && !st.plugins[i].started && st.plugins[i].hasConflict);
        const char* pName = st.plugins[i].manifest.name;
        portEXIT_CRITICAL(&st.mux);
        if (retry && startSinglePlugin(i) == ESP_OK) {
            writeLog("INFO", "SYS", "Conflict resolved: '%s' enabled", pName);
        }
    }
}

/**
 * @brief Dedicated FreeRTOS event dispatcher task draining `st.eventQueue` with anti-echo filtering.
 * @param arg Unused task parameter.
 */
void eventDispatcherTask(void* arg) {
    (void)arg;
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
 * @param handler Callback invoked from the Primary event dispatcher task.
 * @param subscriberTag Optional non-zero tag used to suppress echo back to sender.
 * @return True if subscribed successfully.
 */
bool PluginContext::subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag) {
    if (!eventName || eventName[0] == '\0' || !handler) return false;
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;
    char fullName[40];
    std::snprintf(fullName, sizeof(fullName), "%s.%s", st.plugins[m_pluginIdx].manifest.name, funcName);

    portENTER_CRITICAL(&st.mux);
    st.plugins[m_pluginIdx].exposesAssets = true;
    if (std::strcmp(fullName, "storage.load") == 0 || std::strcmp(fullName, "storage.save") == 0) {
        st.plugins[m_pluginIdx].isStorage = true;
    }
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
// PluginContext Implementation (Settings & Telemetry)
// ============================================================================

/**
 * @brief Binds a setting variable in SRAM and registers it for UI & persistence.
 * @param group UI card group title.
 * @param label UI display label.
 * @param localKey Unprefixed setting key.
 * @param type Value data type.
 * @param varPtr Pointer to backing SRAM variable.
 * @param defVal Default value string.
 * @param minVal Optional minimum bound.
 * @param maxVal Optional maximum bound.
 * @param stepStr Optional input step string.
 * @param options Optional pipe-separated enum options.
 * @param allowZero True to allow `0` outside `[minVal, maxVal]`.
 * @param tag Optional UI filter tag.
 * @return True if registered successfully.
 */
bool PluginContext::exposeSetting(const char* group, const char* label, const char* localKey,
                                  SettingType type, void* varPtr, const String& defVal,
                                  float minVal, float maxVal, const char* stepStr,
                                  const char* options, bool allowZero, const char* tag) {
    if (!localKey || localKey[0] == '\0') return false;
    PrimaryState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;

    char fullKey[36];
    std::snprintf(fullKey, sizeof(fullKey), "%s.%s", st.plugins[m_pluginIdx].manifest.name, localKey);
    const char* grp = (group && group[0]) ? group : "General";

    portENTER_CRITICAL(&st.mux);
    st.plugins[m_pluginIdx].exposesAssets = true;
    ensureGroupLocked(st, grp);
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
    copyStr(d.group, sizeof(d.group), grp);
    copyStr(d.label, sizeof(d.label), (label && label[0]) ? label : localKey);
    copyStr(d.defVal, sizeof(d.defVal), defVal.c_str());
    copyStr(d.shadowVal, sizeof(d.shadowVal), defVal.c_str());
    copyStr(d.stepStr, sizeof(d.stepStr), (stepStr && stepStr[0]) ? stepStr : "any");
    copyStr(d.options, sizeof(d.options), options ? options : "");
    copyStr(d.tag, sizeof(d.tag), tag ? tag : "");
    d.type      = type;
    d.varPtr    = varPtr;
    d.minVal    = minVal;
    d.maxVal    = maxVal;
    d.allowZero = allowZero;
    d.isRemote  = false;
    portEXIT_CRITICAL(&st.mux);

    const String initial = loadFromStorageIfPresent(fullKey, defVal);
    setSettingFromString(fullKey, initial);
    return true;
}

/**
 * @brief Registers a live telemetry metric for UI & federation streaming.
 * @param section UI section header.
 * @param localKey Unprefixed telemetry key.
 * @param label UI card label.
 * @param getter Pull callback evaluated on demand.
 * @param warnFn Optional warning predicate callback.
 * @param tag Optional UI filter tag.
 * @return True if registered successfully.
 */
bool PluginContext::exposeTelemetry(const char* section, const char* localKey, const char* label,
                                    TelemetryFn getter, TelemetryWarnFn warnFn, const char* tag) {
    if (!localKey || localKey[0] == '\0') return false;
    PrimaryState& st = state();
    if (m_pluginIdx >= st.pluginCount) return false;

    char fullKey[32];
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
    copyStr(d.section, sizeof(d.section), (section && section[0]) ? section : "System");
    copyStr(d.key, sizeof(d.key), fullKey);
    copyStr(d.label, sizeof(d.label), (label && label[0]) ? label : localKey);
    copyStr(d.tag, sizeof(d.tag), tag ? tag : "");
    d.getter   = getter;
    d.warnFn   = warnFn;
    d.isRemote = false;
    if (!getter && d.pushedVal[0] == '\0') copyStr(d.pushedVal, sizeof(d.pushedVal), "N/A");
    portEXIT_CRITICAL(&st.mux);
    return true;
}
// ============================================================================
// Logging, Device Name & Plugin Inventory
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

    PrimaryState& st = state();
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
 * @brief Returns the active friendly name of this Primary node.
 * @return Null-terminated friendly name string.
 */
const char* getDeviceName() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    copyStr(st.deviceNameBuf, sizeof(st.deviceNameBuf), st.deviceName.c_str());
    portEXIT_CRITICAL(&st.mux);
    return st.deviceNameBuf;
}

/**
 * @brief Updates the active friendly name of this Primary node (persisted if `storage` is active).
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
// ============================================================================
// Pin Inspection, Shared-Bus Mutexes & Task Stack Diagnostics
// ============================================================================

/**
 * @brief Returns total number of claimed GPIO pins.
 * @return Claimed pin count.
 */
size_t getPinCount() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.pinCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves hardware GPIO claim info for index `idx`.
 * @param idx Zero-based pin index.
 * @param outInfo Destination `PinInfo` struct.
 * @return True if `idx` is valid.
 */
bool getPinInfo(size_t idx, PinInfo& outInfo) {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.pinCount) { portEXIT_CRITICAL(&st.mux); return false; }
    const PinSlot& s = st.pins[idx];
    outInfo.gpio      = s.gpio;
    outInfo.sharedBus = s.sharedBus;
    copyStr(outInfo.purpose, sizeof(outInfo.purpose), s.purpose);
    const char* owner = (s.ownerCount > 1) ? "shared" : ((s.ownerCount == 1 && s.owners[0]) ? s.owners[0] : "");
    copyStr(outInfo.owner, sizeof(outInfo.owner), owner);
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
    SemaphoreHandle_t m = nullptr;
    portENTER_CRITICAL(&st.mux);
    for (size_t i = 0; i < st.pinCount; ++i) {
        if (st.pins[i].gpio == gpio) { m = st.pins[i].busMutex; break; }
    }
    portEXIT_CRITICAL(&st.mux);
    if (m != nullptr) xSemaphoreGive(m);
}

/**
 * @brief Returns total number of monitored FreeRTOS task stacks.
 * @return Monitored task stack count.
 */
size_t getTaskStackCount() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.stackCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves monitored FreeRTOS task stack info for index `idx`.
 * @param idx Zero-based stack index.
 * @param outInfo Destination `TaskStackInfo` struct.
 * @return True if `idx` is valid.
 */
bool getTaskStackInfo(size_t idx, TaskStackInfo& outInfo) {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.stackCount) { portEXIT_CRITICAL(&st.mux); return false; }
    outInfo = st.stacks[idx];
    portEXIT_CRITICAL(&st.mux);
    return true;
}
// ============================================================================
// Async Anti-Echo Event Bus & Function Hooks
// ============================================================================

/**
 * @brief Looks up the numeric `EventId` for `eventName`.
 * @param eventName Uppercase event name string.
 * @return Assigned `EventId` or `kInvalidEvent` if not found.
 */
EventId findEventId(const char* eventName) {
    if (!eventName || eventName[0] == '\0') return kInvalidEvent;
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    PrimaryState& st = state();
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
    char buf[160];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return callFunction(fullFuncName, reinterpret_cast<uintptr_t>(buf));
}
// ============================================================================
// Setting Groups, Descriptors & String Formatting
// ============================================================================

/**
 * @brief Returns total number of registered UI setting groups.
 * @return Group count.
 */
size_t getGroupCount() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.groupCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Returns the UI group title at index `idx`.
 * @param idx Zero-based group index.
 * @return Group title string or `""`.
 */
const char* getGroupName(size_t idx) {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    const char* res = (idx < st.groupCount) ? st.groups[idx] : "";
    portEXIT_CRITICAL(&st.mux);
    return res;
}

/**
 * @brief Returns total number of registered local + remote settings.
 * @return Registered setting count.
 */
size_t getSettingCount() {
    PrimaryState& st = state();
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
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.settingCount) { portEXIT_CRITICAL(&st.mux); return false; }
    outDesc = st.settings[idx];
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Formats the current SRAM or shadow value of `desc` as a `String`.
 * @param desc Setting descriptor to read.
 * @return Formatted value string.
 */
String getSettingValueString(const SettingDescriptor& desc) {
    if (desc.isRemote || desc.varPtr == nullptr) return String(desc.shadowVal);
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
// ============================================================================
// Setting Mutators, Remote Settings & Typed Accessors
// ============================================================================

/**
 * @brief Parses and applies `rawVal` to `fullKey`, persists via `storage.save`, and retries conflicted plugins.
 * @param fullKey Prefixed setting key (`"<plugin>.<localKey>"`).
 * @param rawVal String value to parse, store, and persist.
 * @return True if `fullKey` was found and updated.
 */
bool setSettingFromString(const char* fullKey, const String& rawVal) {
    if (!fullKey || fullKey[0] == '\0') return false;
    PrimaryState& st = state();
    String finalVal = rawVal;

    portENTER_CRITICAL(&st.mux);
    size_t idx = st.settingCount;
    for (size_t i = 0; i < st.settingCount; ++i) {
        if (std::strcmp(st.settings[i].fullKey, fullKey) == 0) { idx = i; break; }
    }
    if (idx >= st.settingCount) { portEXIT_CRITICAL(&st.mux); return false; }

    SettingDescriptor& d = st.settings[idx];
    switch (d.type) {
        case SettingType::BOOL: {
            const bool b = (rawVal == "1" || rawVal.equalsIgnoreCase("true"));
            if (!d.isRemote && d.varPtr) *static_cast<bool*>(d.varPtr) = b;
            finalVal = b ? "1" : "0";
            break;
        }
        case SettingType::U8: {
            const uint8_t v = static_cast<uint8_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            if (!d.isRemote && d.varPtr) *static_cast<uint8_t*>(d.varPtr) = v;
            finalVal = String(v);
            break;
        }
        case SettingType::U16: {
            const uint16_t v = static_cast<uint16_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            if (!d.isRemote && d.varPtr) *static_cast<uint16_t*>(d.varPtr) = v;
            finalVal = String(v);
            break;
        }
        case SettingType::U32: {
            const uint32_t v = static_cast<uint32_t>(clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero) + 0.5f);
            if (!d.isRemote && d.varPtr) *static_cast<uint32_t*>(d.varPtr) = v;
            finalVal = String(v);
            break;
        }
        case SettingType::FLOAT:
        case SettingType::SECONDS: {
            const float v = clampNumeric(rawVal.toFloat(), d.minVal, d.maxVal, d.allowZero);
            if (!d.isRemote && d.varPtr) *static_cast<float*>(d.varPtr) = v;
            finalVal = String(v, 3);
            break;
        }
        case SettingType::STRING: {
            String s = rawVal;
            if (d.maxVal > 0.0f && s.length() > static_cast<size_t>(d.maxVal)) s = s.substring(0, static_cast<size_t>(d.maxVal));
            if (!d.isRemote && d.varPtr) *static_cast<String*>(d.varPtr) = s;
            finalVal = s;
            break;
        }
    }
    copyStr(d.shadowVal, sizeof(d.shadowVal), finalVal.c_str());
    portEXIT_CRITICAL(&st.mux);

    saveToStorageIfPresent(fullKey, finalVal);
    retryConflictedPlugins();
    return true;
}

/**
 * @brief Dynamically registers a satellite setting discovered via `CAP_SET` and loads any saved NVS value.
 * @param group UI group card title.
 * @param label UI human-readable label.
 * @param fullKey Prefixed setting key (`"<plugin>.<localKey>"`).
 * @param type Value data type.
 * @param defVal Default value string.
 * @param minVal Minimum numeric bound.
 * @param maxVal Maximum numeric bound.
 * @param allowZero True to permit exact zero outside `[minVal, maxVal]`.
 * @return True if registered or updated successfully.
 */
bool registerRemoteSetting(const char* group, const char* label, const char* fullKey,
                           SettingType type, const String& defVal,
                           float minVal, float maxVal, bool allowZero) {
    if (!fullKey || fullKey[0] == '\0') return false;
    PrimaryState& st = state();
    const char* grp = (group && group[0]) ? group : "Satellite Node";

    portENTER_CRITICAL(&st.mux);
    ensureGroupLocked(st, grp);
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
    copyStr(d.group, sizeof(d.group), grp);
    copyStr(d.label, sizeof(d.label), (label && label[0]) ? label : fullKey);
    copyStr(d.defVal, sizeof(d.defVal), defVal.c_str());
    copyStr(d.shadowVal, sizeof(d.shadowVal), defVal.c_str());
    copyStr(d.tag, sizeof(d.tag), "remote");
    d.type      = type;
    d.varPtr    = nullptr;
    d.minVal    = minVal;
    d.maxVal    = maxVal;
    d.allowZero = allowZero;
    d.isRemote  = true;
    portEXIT_CRITICAL(&st.mux);

    const String saved = loadFromStorageIfPresent(fullKey, defVal);
    setSettingFromString(fullKey, saved);
    return true;
}

/**
 * @brief Resets all settings back to their registered defaults.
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
// ============================================================================
// Telemetry, Capability Handshake & Kernel Start/Stop
// ============================================================================

/**
 * @brief Dynamically registers a satellite telemetry card discovered via `CAP_TEL`.
 * @param section UI section header.
 * @param fullKey Prefixed telemetry key (`"<plugin>.<localKey>"`).
 * @param label UI card label.
 * @return True if registered or updated successfully.
 */
bool registerRemoteTelemetry(const char* section, const char* fullKey, const char* label) {
    if (!fullKey || fullKey[0] == '\0') return false;
    PrimaryState& st = state();

    portENTER_CRITICAL(&st.mux);
    size_t idx = st.telemCount;
    for (size_t i = 0; i < st.telemCount; ++i) {
        if (std::strcmp(st.telem[i].key, fullKey) == 0) { idx = i; break; }
    }
    if (idx == st.telemCount) {
        if (st.telemCount >= kMaxTelemetry) { portEXIT_CRITICAL(&st.mux); return false; }
        ++st.telemCount;
    }
    TelemetryDescriptor& d = st.telem[idx];
    copyStr(d.section, sizeof(d.section), (section && section[0]) ? section : "Satellite Node");
    copyStr(d.key, sizeof(d.key), fullKey);
    copyStr(d.label, sizeof(d.label), (label && label[0]) ? label : fullKey);
    copyStr(d.tag, sizeof(d.tag), "remote");
    d.getter   = nullptr;
    d.warnFn   = nullptr;
    d.isRemote = true;
    if (d.pushedVal[0] == '\0') copyStr(d.pushedVal, sizeof(d.pushedVal), "Pending...");
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Updates a push-based or remote telemetry slot by `fullKey`.
 * @param fullKey Prefixed telemetry key (`"<plugin>.<localKey>"`).
 * @param val Formatted value string.
 * @param warn True to highlight warning state.
 * @return True if `fullKey` was found and updated.
 */
bool updateTelemetry(const char* fullKey, const String& val, bool warn) {
    if (!fullKey || fullKey[0] == '\0') return false;
    PrimaryState& st = state();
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
 * @brief Returns total number of local + remote telemetry items.
 * @return Telemetry item count.
 */
size_t getTelemetryCount() {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    const size_t c = st.telemCount;
    portEXIT_CRITICAL(&st.mux);
    return c;
}

/**
 * @brief Retrieves telemetry descriptor `idx`.
 * @param idx Zero-based telemetry index.
 * @param outDesc Destination `TelemetryDescriptor` struct.
 * @return True if `idx` is valid.
 */
bool getTelemetry(size_t idx, TelemetryDescriptor& outDesc) {
    PrimaryState& st = state();
    portENTER_CRITICAL(&st.mux);
    if (idx >= st.telemCount) { portEXIT_CRITICAL(&st.mux); return false; }
    outDesc = st.telem[idx];
    portEXIT_CRITICAL(&st.mux);
    return true;
}

/**
 * @brief Emits this Primary node's identity frames (`CAP_NODE` + `CAP_END`) to `sink`.
 * @param sink Line-transmission callback.
 */
void syncCapabilities(CapabilitySinkFn sink) {
    if (sink == nullptr) return;
    char line[128];
    std::snprintf(line, sizeof(line), "CAP_NODE|%s|%s|%s|%d",
                  getDeviceName(), kCoreName, kernel.version.str, static_cast<int>(portNUM_PROCESSORS));
    sink(line);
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
