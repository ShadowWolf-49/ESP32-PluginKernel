/**
 * @file plugin_kernel_edge.cpp
 * @brief TIER 3 OVERLAY: Upgrades `Nano` -> `Edge` (`ESP32-PluginKernelEdge`).
 *
 * @details
 * Welcome to Tier 3 (`Edge`), the configurable-node tier of the `pico -> nano -> edge -> lite -> hub` ladder!
 * Dropping this file into your sketch folder automatically upgrades your kernel from `Nano` to `Edge`:
 * - Expands limits to **`12` plugins / `16` subscribers / `16` hooks / `20` GPIO pins / `24` named events / `24` settings / `16` telemetry items / `10` boot log lines / `4` `dependsOn` slots**.
 * - Overwrites Nano's defaults with Edge's core name, device name, `kernel.description`, and version
 *   (missing `plugin_kernel_nano.cpp` fails at compile time; a manual `kKernelTier < 3` clamp leaves Edge inactive).
 * - Chains `attachPinISR` onto `prevOut` so exclusive pin claims run before Nano's ISR tracking without naming Nano symbols.
 * - Adds **Named Event Lookup**, **GPIO Pin Arbitration**, **Tier-Sorted Lifecycle**, **Local Settings & Telemetry**, and **`CAP_*` Discovery**.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS FOR EDGE** — Edit these variables to overwrite Nano's defaults!
 * - **SECTION 2: OVERRIDES OF PICO/NANO FUNCTIONS** — Patches lifecycle, named events, settings,
 *   telemetry, `CAP_*`, and `prevOut`-chained pin/ISR hooks via `replaceOp(...)`.
 * - **SECTION 3: NEW CAPABILITIES ADDED IN EDGE** — Brand-new features introduced at Tier 3
 *   (runtime `setPluginEnabled` dependant cascade and `getPinOwnerName`).
 */

#include "plugin_kernel.hpp"
#include <cstdlib>
#include <type_traits>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS FOR EDGE (Overwrites Nano Defaults)
// ============================================================================

/** @brief Overwrites Nano's `kNanoCoreName` once `"edge"` activates. */
constexpr const char* kEdgeCoreName    = "ESP32-PluginKernelEdge";
/** @brief Overwrites Nano's `kNanoDefaultName` once `"edge"` activates. */
constexpr const char* kEdgeDefaultName = "ESP32-Edge";
/** @brief Default value for Edge's `kernel.description` setting (`G12`). */
constexpr const char* kEdgeDefaultDesc = "";
/** @brief Semantic major version applied when `"edge"` activates. */
constexpr uint8_t     kEdgeVerMain     = 3;
/** @brief Semantic minor version applied when `"edge"` activates. */
constexpr uint8_t     kEdgeVerMinor    = 0;
/** @brief Semantic patch version applied when `"edge"` activates. */
constexpr uint8_t     kEdgeVerStep     = 0;

} // namespace
namespace pk {
namespace {

/** @brief Managed plugin record (`G11`: tier sort, 4 deps, enable/disable, pin conflict). */
struct EdgePlugin {
    PluginManifest* manifest             = nullptr;
    char            uniqueName[24]       = {};
    PluginTier      tier                 = PluginTier::DRIVER;
    KernelTier      minLocalTier         = KernelTier::PICO;
    KernelTier      minReachableTier     = KernelTier::PICO;
    const char*     deps[kMaxPluginDeps] = {};
    uint8_t         depCount             = 0;
    bool            enabled              = true;
    bool            registered           = false;
    bool            started              = false;
    bool            hasConflict          = false;
    int16_t         conflictPin          = -1;
    const char*     missingDep           = nullptr;
};

/** @brief Arbitrated GPIO ownership slot (`G10`). */
struct EdgePin {
    int16_t         gpio      = -1;      ///< Physical GPIO (`-1` = unused)
    PluginManifest* owner     = nullptr; ///< Owning plugin manifest
    const char*     ownerName = nullptr; ///< Printable owner name
    const char*     purpose   = nullptr; ///< Diagnostic label
    bool            sharedBus = false;   ///< True when multiple drivers may share
};

/** @brief Event listener gated by `ownerIdx` (`kCoreOwnerIdx` = always active). */
struct EdgeSub {
    EventId        eventId       = kInvalidEvent;
    EventHandlerFn handler       = nullptr;
    uint16_t       subscriberTag = 0;
    uint8_t        ownerIdx      = kCoreOwnerIdx;
};

/** @brief Complete static RAM owned by Edge (`G6`–`G8` stay in Nano). */
struct EdgeState {
    PluginManifest*     rawManifests[kMaxPlugins]                        = {};
    uint8_t             rawCount                                         = 0;
    EdgePlugin          plugins[kMaxPlugins]                             = {};
    uint8_t             pluginCount                                      = 0;
    EdgePin             pins[kMaxPins > 0 ? kMaxPins : 1]                = {};
    char                eventNames[kMaxEvents > 0 ? kMaxEvents : 1][32]  = {};
    uint8_t             eventCount                                       = 0;
    EdgeSub             subs[kMaxEventSubs]                              = {};
    uint8_t             subCount                                         = 0;
    SettingDescriptor   settings[kMaxSettings > 0 ? kMaxSettings : 1]    = {};
    uint8_t             settingCount                                     = 0;
    TelemetryDescriptor telemetry[kMaxTelemetry > 0 ? kMaxTelemetry : 1] = {};
    uint8_t             telemetryCount                                   = 0;
    String              descriptionText                                  = kEdgeDefaultDesc;
    int16_t             lastAttemptedPin                                 = -1;
};

/** @brief 1-byte placeholder when `kEnableEdgeFeatures == false`. */
struct EmptyEdge {};

/** @brief Active Edge storage, stripped when `kActiveTier` is clamped below `3`. */
std::conditional_t<kEnableEdgeFeatures, EdgeState, EmptyEdge> s_edge;

/** @brief Previous `registerEventEmitter` (Nano's `G6` wrapper). */
EventId (*s_prevRegisterEventEmitter)(const char*, bool) = nullptr;
/** @brief Previous `releaseAllPins` (Nano's `G8` ISR cleanup). */
void (*s_prevReleaseAllPins)(PluginManifest*) = nullptr;
/** @brief Previous `attachPinISR` (Nano's `G8` ISR tracker). */
bool (*s_prevAttachPinISR)(PluginManifest*, int16_t, int, PinIsrFn, void*, const char*) = nullptr;
/** @brief Previous `detachPinISR` (Nano's `G8` ISR detach). */
void (*s_prevDetachPinISR)(PluginManifest*, int16_t) = nullptr;
/** @brief Previous `exposeFunction` (Pico's `ownerIdx`-gated hook table). */
bool (*s_prevExposeFunction)(PluginManifest*, const char*, HookFn) = nullptr;

} // namespace
} // namespace pk
namespace pk {
namespace {

/** @brief Matches base dependency names (`foo` matches `foo` and `foo_2`). */
bool edgeMatchesDep(const char* uniqueName, const char* depName) {
    if (!uniqueName || !depName || !depName[0]) return false;
    const size_t len = std::strlen(depName);
    return std::strncmp(uniqueName, depName, len) == 0 &&
           (uniqueName[len] == '\0' || uniqueName[len] == '_');
}

uint8_t edgeFindPluginIdx(const PluginManifest* m) {
    if constexpr (kEnableEdgeFeatures) {
        if (!m) return kCoreOwnerIdx;
        for (uint8_t i = 0; i < s_edge.pluginCount; ++i) {
            if (s_edge.plugins[i].manifest == m) return i;
        }
    }
    return kCoreOwnerIdx;
}

EdgePlugin* edgeFindPluginByName(const char* name) {
    if constexpr (kEnableEdgeFeatures) {
        if (!name) return nullptr;
        for (uint8_t i = 0; i < s_edge.pluginCount; ++i) {
            if (std::strcmp(s_edge.plugins[i].uniqueName, name) == 0) return &s_edge.plugins[i];
        }
    }
    return nullptr;
}

bool edgeOwnerActive(uint8_t ownerIdx) {
    if (ownerIdx == kCoreOwnerIdx) return true;
    if constexpr (kEnableEdgeFeatures) {
        return (ownerIdx < s_edge.pluginCount) && s_edge.plugins[ownerIdx].started;
    }
    return false;
}

const char* edgeMissingDep(const EdgePlugin& rec) {
    if constexpr (kEnableEdgeFeatures) {
        for (uint8_t d = 0; d < rec.depCount; ++d) {
            if (isExtensionActive(rec.deps[d])) continue;
            bool ok = false;
            for (uint8_t j = 0; j < s_edge.pluginCount; ++j) {
                if (s_edge.plugins[j].started &&
                    edgeMatchesDep(s_edge.plugins[j].uniqueName, rec.deps[d])) {
                    ok = true;
                    break;
                }
            }
            if (!ok) return rec.deps[d];
        }
    }
    return nullptr;
}

/** @brief Parses text into `d.varPtr` or stores it in `d.shadowVal`. */
void writeTypedSetting(SettingDescriptor& d, const String& raw) {
    if (!d.varPtr) {
        std::strncpy(d.shadowVal, raw.c_str(), sizeof(d.shadowVal) - 1);
        d.shadowVal[sizeof(d.shadowVal) - 1] = '\0';
        return;
    }
    switch (d.type) {
        case SettingType::BOOL: {
            String v = raw;
            v.trim();
            v.toLowerCase();
            *static_cast<bool*>(d.varPtr) = (v == "1" || v == "true" || v == "on" || v == "yes");
            break;
        }
        case SettingType::U8:      *static_cast<uint8_t*>(d.varPtr)  = static_cast<uint8_t>(raw.toInt()); break;
        case SettingType::U16:     *static_cast<uint16_t*>(d.varPtr) = static_cast<uint16_t>(raw.toInt()); break;
        case SettingType::U32:     *static_cast<uint32_t*>(d.varPtr) = static_cast<uint32_t>(std::strtoul(raw.c_str(), nullptr, 10)); break;
        case SettingType::FLOAT:
        case SettingType::SECONDS: *static_cast<float*>(d.varPtr)    = raw.toFloat(); break;
        case SettingType::STRING:  *static_cast<String*>(d.varPtr)   = raw; break;
    }
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF PICO/NANO FUNCTIONS (Patched via replaceOp)
// ============================================================================

bool edgeRegisterPlugin(PluginManifest& manifest) {
    if constexpr (kEnableEdgeFeatures) {
        if (s_edge.rawCount >= kMaxPlugins) {
            writeLog("WARN", "edge", "Plugin table full (%u)", static_cast<unsigned>(kMaxPlugins));
            return false;
        }
        s_edge.rawManifests[s_edge.rawCount++] = &manifest;
        return true;
    }
    return false;
}

bool edgeCommitManifest(PluginManifest& manifest) {
    if constexpr (kEnableEdgeFeatures) {
        if (s_edge.pluginCount >= kMaxPlugins) return false;
        char unique[24];
        std::strncpy(unique, manifest.name, sizeof(unique) - 1);
        unique[sizeof(unique) - 1] = '\0';

        uint8_t suffix = 2;
        while (edgeFindPluginByName(unique) != nullptr) {
            std::snprintf(unique, sizeof(unique), "%.19s_%u", manifest.name, static_cast<unsigned>(suffix++));
        }

        EdgePlugin& rec = s_edge.plugins[s_edge.pluginCount++];
        rec.manifest = &manifest;
        std::strncpy(rec.uniqueName, unique, sizeof(rec.uniqueName) - 1);
        rec.uniqueName[sizeof(rec.uniqueName) - 1] = '\0';
        manifest.name = rec.uniqueName;
        return true;
    }
    return false;
}

/**
 * @brief Registers `kernel.description` (`G12`), runs `onRegister`, boot-skips, and tier-sorts.
 */
esp_err_t edgeInitAll() {
    if constexpr (kEnableEdgeFeatures) {
        esp_err_t overall = ESP_OK;

        if (s_edge.settingCount < kMaxSettings) {
            SettingDescriptor& desc = s_edge.settings[s_edge.settingCount++];
            std::strncpy(desc.fullKey, "kernel.description", sizeof(desc.fullKey) - 1);
            desc.group  = "Kernel";
            desc.label  = "Description";
            desc.type   = SettingType::STRING;
            desc.varPtr = &s_edge.descriptionText;
            std::strncpy(desc.defVal, kEdgeDefaultDesc, sizeof(desc.defVal) - 1);
        }

        for (uint8_t i = 0; i < s_edge.rawCount; ++i) {
            PluginManifest* m = s_edge.rawManifests[i];
            if (!m || !edgeCommitManifest(*m)) continue;
            const uint8_t idx = edgeFindPluginIdx(m);
            PluginContext ctx(m);
            const esp_err_t err = m->onRegister(ctx);
            if (idx >= s_edge.pluginCount) continue;

            EdgePlugin& rec = s_edge.plugins[idx];
            if (static_cast<uint8_t>(localTier()) < static_cast<uint8_t>(rec.minLocalTier)) {
                writeLog("WARN", rec.uniqueName, "Boot-skip: requires local tier %u",
                         static_cast<unsigned>(rec.minLocalTier));
                for (uint8_t k = idx + 1; k < s_edge.pluginCount; ++k) s_edge.plugins[k - 1] = s_edge.plugins[k];
                s_edge.plugins[--s_edge.pluginCount] = EdgePlugin{};
                continue;
            }
            if (err == ESP_OK) rec.registered = true;
            else if (overall == ESP_OK) overall = err;
        }

        for (uint8_t i = 1; i < s_edge.pluginCount; ++i) {
            EdgePlugin key = s_edge.plugins[i];
            int j = static_cast<int>(i) - 1;
            while (j >= 0 && static_cast<uint8_t>(s_edge.plugins[j].tier) > static_cast<uint8_t>(key.tier)) {
                s_edge.plugins[j + 1] = s_edge.plugins[j];
                --j;
            }
            s_edge.plugins[j + 1] = key;
        }

        initExtensions();
        return overall;
    }
    return ESP_OK;
}

/**
 * @brief Starts active core extensions once, then tier-sorted plugins whose deps pass.
 */
esp_err_t edgeBeginAll() {
    if constexpr (kEnableEdgeFeatures) {
        esp_err_t overall = ESP_OK;
        bool failed[kMaxPlugins] = {};
        bool progress = true;

        beginExtensions();

        while (progress) {
            progress = false;
            for (uint8_t i = 0; i < s_edge.pluginCount; ++i) {
                EdgePlugin& rec = s_edge.plugins[i];
                if (!rec.registered || !rec.enabled || rec.started || failed[i]) continue;
                if (static_cast<uint8_t>(effectiveTier()) < static_cast<uint8_t>(rec.minReachableTier)) continue;

                const char* miss = edgeMissingDep(rec);
                if (miss) { rec.missingDep = miss; continue; }
                rec.missingDep = nullptr;

                s_edge.lastAttemptedPin = -1;
                PluginContext ctx(rec.manifest);
                const esp_err_t err = rec.manifest->begin(ctx);
                if (err == ESP_OK) {
                    rec.started     = true;
                    rec.hasConflict = false;
                    rec.conflictPin = -1;
                    markCapsDirty();
                    progress        = true;
                } else {
                    failed[i] = true;
                    ctx.releaseAllPins();
                    rec.hasConflict = (s_edge.lastAttemptedPin >= 0);
                    rec.conflictPin = s_edge.lastAttemptedPin;
                    if (overall == ESP_OK) overall = err;
                }
            }
        }
        return overall;
    }
    return ESP_OK;
}

/**
 * @brief Stops dependants before providers, then stops active core extensions in reverse.
 */
esp_err_t edgeEndAll() {
    if constexpr (kEnableEdgeFeatures) {
        esp_err_t overall = ESP_OK;
        bool progress = true;

        while (progress) {
            progress = false;
            for (uint8_t i = s_edge.pluginCount; i > 0; --i) {
                EdgePlugin& rec = s_edge.plugins[i - 1];
                if (!rec.started) continue;

                bool hasDependant = false;
                for (uint8_t j = 0; j < s_edge.pluginCount; ++j) {
                    if (!s_edge.plugins[j].started) continue;
                    for (uint8_t d = 0; d < s_edge.plugins[j].depCount; ++d) {
                        if (edgeMatchesDep(rec.uniqueName, s_edge.plugins[j].deps[d])) {
                            hasDependant = true;
                            break;
                        }
                    }
                    if (hasDependant) break;
                }
                if (hasDependant) continue;

                PluginContext ctx(rec.manifest);
                const esp_err_t err = rec.manifest->end(ctx);
                if (err != ESP_OK) {
                    writeLog("WARN", rec.uniqueName, "end() returned %d", static_cast<int>(err));
                    if (overall == ESP_OK) overall = err;
                }
                ctx.releaseAllPins();
                rec.started = false;
                markCapsDirty();
                progress    = true;
            }
        }

        endExtensions();
        return overall;
    }
    return ESP_OK;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

EventId edgeFindEventId(const char* name) {
    if constexpr (kEnableEdgeFeatures) {
        if (!name || !name[0]) return kInvalidEvent;
        for (uint8_t i = 0; i < s_edge.eventCount; ++i) {
            if (std::strcmp(s_edge.eventNames[i], name) == 0) return i;
        }
    }
    return kInvalidEvent;
}

EventId edgeRegisterEventEmitter(const char* name, bool remoteOnly) {
    if constexpr (kEnableEdgeFeatures) {
        if (!name || !name[0]) return kInvalidEvent;
        EventId id = edgeFindEventId(name);
        if (id == kInvalidEvent) {
            if (s_edge.eventCount >= kMaxEvents) {
                writeLog("WARN", "edge", "Event table full (%u)", static_cast<unsigned>(kMaxEvents));
                return kInvalidEvent;
            }
            id = s_edge.eventCount++;
            std::strncpy(s_edge.eventNames[id], name, sizeof(s_edge.eventNames[id]) - 1);
            s_edge.eventNames[id][sizeof(s_edge.eventNames[id]) - 1] = '\0';
        }
        if (remoteOnly && s_prevRegisterEventEmitter) {
            s_prevRegisterEventEmitter(name, true);
        }
        return id;
    }
    return kInvalidEvent;
}

bool edgeSubscribeEvent(const char* name, EventHandlerFn fn, uint16_t tag, uint8_t ownerIdx) {
    if constexpr (kEnableEdgeFeatures) {
        const EventId id = edgeRegisterEventEmitter(name, false);
        if (id == kInvalidEvent || !fn || s_edge.subCount >= kMaxEventSubs) return false;
        s_edge.subs[s_edge.subCount++] = EdgeSub{id, fn, tag, ownerIdx};
        return true;
    }
    return false;
}

bool edgeSubscribeAllEvents(EventHandlerFn fn, uint16_t tag, uint8_t ownerIdx) {
    if constexpr (kEnableEdgeFeatures) {
        if (!fn || s_edge.subCount >= kMaxEventSubs) return false;
        s_edge.subs[s_edge.subCount++] = EdgeSub{kInvalidEvent, fn, tag, ownerIdx};
        return true;
    }
    return false;
}

/** @brief Enforces event policies, delivers to active owners, and notifies observers. */
bool edgePostEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if constexpr (kEnableEdgeFeatures) {
        if (id >= s_edge.eventCount) return false;
        const Event evt{id, durationMs, param, sourceTag};
        if (!checkEventPolicies(evt)) return false;

        for (uint8_t i = 0; i < s_edge.subCount; ++i) {
            const EdgeSub& sub = s_edge.subs[i];
            if (!sub.handler || !edgeOwnerActive(sub.ownerIdx)) continue;
            if (sourceTag != 0 && sub.subscriberTag == sourceTag) continue;
            if (sub.eventId == kInvalidEvent || sub.eventId == id) sub.handler(evt);
        }
        notifyEventExtensions(evt);
        return true;
    }
    return false;
}

bool edgePostEventByName(const char* name, uint32_t ms, uintptr_t param, uint16_t tag) {
    const EventId id = edgeRegisterEventEmitter(name, false);
    return (id != kInvalidEvent) ? postEvent(id, ms, param, tag) : false;
}

const char* edgeGetEventName(EventId id) {
    if constexpr (kEnableEdgeFeatures) {
        if (id < s_edge.eventCount) return s_edge.eventNames[id];
    }
    return "UNKNOWN";
}

size_t edgeGetEventCount() {
    if constexpr (kEnableEdgeFeatures) return s_edge.eventCount;
    return 0;
}

const char* edgeGetEventNameByIndex(size_t idx) {
    return edgeGetEventName(static_cast<EventId>(idx));
}

size_t edgeGetSettingCount() {
    if constexpr (kEnableEdgeFeatures) return s_edge.settingCount;
    return 0;
}

bool edgeGetSetting(size_t idx, SettingDescriptor& out) {
    if constexpr (kEnableEdgeFeatures) {
        if (idx >= s_edge.settingCount) return false;
        out = s_edge.settings[idx];
        return true;
    }
    return false;
}

/** @brief Enforces setting policies before writing a local setting. */
bool edgeSetSettingFromString(const char* fullKey, const String& rawVal) {
    if constexpr (kEnableEdgeFeatures) {
        if (!fullKey || !fullKey[0]) return false;
        if (!checkSettingPolicies(fullKey, rawVal)) return false;

        for (uint8_t i = 0; i < s_edge.settingCount; ++i) {
            if (std::strcmp(s_edge.settings[i].fullKey, fullKey) == 0) {
                writeTypedSetting(s_edge.settings[i], rawVal);
                return true;
            }
        }
    }
    return false;
}

void edgeResetAllSettings() {
    if constexpr (kEnableEdgeFeatures) {
        for (uint8_t i = 0; i < s_edge.settingCount; ++i) {
            if (!s_edge.settings[i].isRemote) {
                writeTypedSetting(s_edge.settings[i], String(s_edge.settings[i].defVal));
            }
        }
    }
}

size_t edgeGetTelemetryCount() {
    if constexpr (kEnableEdgeFeatures) return s_edge.telemetryCount;
    return 0;
}

bool edgeGetTelemetry(size_t idx, TelemetryDescriptor& out) {
    if constexpr (kEnableEdgeFeatures) {
        if (idx >= s_edge.telemetryCount) return false;
        out = s_edge.telemetry[idx];
        return true;
    }
    return false;
}

bool edgeUpdateTelemetry(const char* fullKey, const String& value, bool warn) {
    if constexpr (kEnableEdgeFeatures) {
        if (!fullKey) return false;
        for (uint8_t i = 0; i < s_edge.telemetryCount; ++i) {
            if (std::strcmp(s_edge.telemetry[i].key, fullKey) == 0) {
                std::strncpy(s_edge.telemetry[i].pushedVal, value.c_str(),
                             sizeof(s_edge.telemetry[i].pushedVal) - 1);
                s_edge.telemetry[i].pushedVal[sizeof(s_edge.telemetry[i].pushedVal) - 1] = '\0';
                s_edge.telemetry[i].pushedWarn = warn;
                return true;
            }
        }
    }
    return false;
}

void edgeSyncCapabilities(CapabilitySinkFn sink) {
    if constexpr (kEnableEdgeFeatures) {
        if (!sink) return;
        char line[160];
        std::snprintf(line, sizeof(line), "CAP_NODE|%s|%s|%s|%d|%u",
                      getDeviceName(), getCoreName(), kernel.version.str,
                      static_cast<int>(portNUM_PROCESSORS), static_cast<unsigned>(effectiveTier()));
        sink(line);

        for (uint8_t i = 0; i < s_edge.pluginCount; ++i) {
            const EdgePlugin& p = s_edge.plugins[i];
            std::snprintf(line, sizeof(line), "CAP_PLG|%s|%s|%d|%d",
                          p.uniqueName, p.manifest->version.str, static_cast<int>(p.tier), p.started ? 1 : 0);
            sink(line);
        }

        SettingDescriptor sd;
        for (size_t i = 0, n = getSettingCount(); i < n; ++i) {
            if (!getSetting(i, sd)) continue;
            const String cur = getSettingValueString(sd);
            std::snprintf(line, sizeof(line), "CAP_SET|%s|%s|%s|%d|%s|%.3f|%.3f|%d",
                          sd.group ? sd.group : "General", sd.label ? sd.label : sd.fullKey,
                          sd.fullKey, static_cast<int>(sd.type), cur.c_str(),
                          static_cast<double>(sd.minVal), static_cast<double>(sd.maxVal), sd.allowZero ? 1 : 0);
            sink(line);
        }

        TelemetryDescriptor td;
        for (size_t i = 0, n = getTelemetryCount(); i < n; ++i) {
            if (!getTelemetry(i, td)) continue;
            std::snprintf(line, sizeof(line), "CAP_TEL|%s|%s|%s",
                          td.section ? td.section : "System", td.key, td.label ? td.label : td.key);
            sink(line);
        }
        sink("CAP_END");
    } else {
        (void)sink;
    }
}

} // namespace
} // namespace pk
namespace pk {
namespace {

bool edgeClaimPin(PluginManifest* m, int16_t gpio, const char* purpose, bool sharedBus) {
    if constexpr (kEnableEdgeFeatures) {
        if (!m || !isValidGpio(gpio, false)) return false;
        s_edge.lastAttemptedPin = gpio;
        int freeSlot = -1;

        for (size_t i = 0; i < kMaxPins; ++i) {
            EdgePin& p = s_edge.pins[i];
            if (p.gpio == gpio) {
                if (p.owner == m) return true;
                return (p.sharedBus && sharedBus);
            }
            if (p.gpio < 0 && freeSlot < 0) freeSlot = static_cast<int>(i);
        }
        if (freeSlot < 0) return false;

        EdgePin& slot  = s_edge.pins[freeSlot];
        slot.gpio      = gpio;
        slot.owner     = m;
        slot.ownerName = m->name ? m->name : "unknown";
        slot.purpose   = purpose ? purpose : "GPIO";
        slot.sharedBus = sharedBus;
        return true;
    }
    return false;
}

void edgeReleasePin(PluginManifest* m, int16_t gpio) {
    if constexpr (kEnableEdgeFeatures) {
        for (size_t i = 0; i < kMaxPins; ++i) {
            if (s_edge.pins[i].gpio == gpio && s_edge.pins[i].owner == m) {
                s_edge.pins[i] = EdgePin{};
                return;
            }
        }
    } else {
        (void)m;
        (void)gpio;
    }
}

void edgeReleaseAllPins(PluginManifest* m) {
    if (s_prevReleaseAllPins) s_prevReleaseAllPins(m);
    if constexpr (kEnableEdgeFeatures) {
        for (size_t i = 0; i < kMaxPins; ++i) {
            if (s_edge.pins[i].owner == m) s_edge.pins[i] = EdgePin{};
        }
    }
}

/** @brief Claims `gpio` exclusively first, then delegates to Nano via `prevOut`. */
bool edgeAttachPinISR(PluginManifest* m, int16_t gpio, int mode,
                      PinIsrFn fn, void* arg, const char* purpose) {
    if (!edgeClaimPin(m, gpio, purpose ? purpose : "Pin ISR", false)) return false;
    const bool ok = s_prevAttachPinISR
                        ? s_prevAttachPinISR(m, gpio, mode, fn, arg, purpose)
                        : false;
    if (!ok) edgeReleasePin(m, gpio);
    return ok;
}

void edgeDetachPinISR(PluginManifest* m, int16_t gpio) {
    if (s_prevDetachPinISR) s_prevDetachPinISR(m, gpio);
    edgeReleasePin(m, gpio);
}

bool edgeExposeFunction(PluginManifest* m, const char* funcName, HookFn fn) {
    if (!funcName || !funcName[0] || !fn) return false;
    if constexpr (kEnableEdgeFeatures) {
        const uint8_t idx = edgeFindPluginIdx(m);
        if (idx < s_edge.pluginCount &&
            (std::strcmp(funcName, "load") == 0 || std::strcmp(funcName, "save") == 0)) {
            s_edge.plugins[idx].tier = PluginTier::STORAGE;
        }
    }
    return s_prevExposeFunction ? s_prevExposeFunction(m, funcName, fn) : false;
}

bool edgeExposeSetting(PluginManifest* m, const char* group, const char* label, const char* key,
                       SettingType type, void* varPtr, const String& defaultVal,
                       float minVal, float maxVal, bool allowZero) {
    if constexpr (kEnableEdgeFeatures) {
        if (!m || !m->name || !key || !key[0]) return false;
        char full[44];
        std::snprintf(full, sizeof(full), "%s.%s", m->name, key);

        SettingDescriptor* slot = nullptr;
        for (uint8_t i = 0; i < s_edge.settingCount; ++i) {
            if (std::strcmp(s_edge.settings[i].fullKey, full) == 0) {
                slot = &s_edge.settings[i];
                break;
            }
        }
        if (!slot) {
            if (s_edge.settingCount >= kMaxSettings) {
                writeLog("WARN", "edge", "Setting table full (%u)", static_cast<unsigned>(kMaxSettings));
                return false;
            }
            slot = &s_edge.settings[s_edge.settingCount++];
        }

        std::strncpy(slot->fullKey, full, sizeof(slot->fullKey) - 1);
        slot->group     = group ? group : m->name;
        slot->label     = label ? label : key;
        slot->type      = type;
        slot->varPtr    = varPtr;
        slot->isRemote  = false;
        slot->minVal    = minVal;
        slot->maxVal    = maxVal;
        slot->allowZero = allowZero;
        std::strncpy(slot->defVal, defaultVal.c_str(), sizeof(slot->defVal) - 1);
        writeTypedSetting(*slot, defaultVal);
        return true;
    }
    return false;
}

bool edgeExposeTelemetry(PluginManifest* m, const char* section, const char* key,
                         const char* label, TelemetryFn getter, TelemetryWarnFn warnFn) {
    if constexpr (kEnableEdgeFeatures) {
        if (!m || !m->name || !key || !key[0]) return false;
        char full[44];
        std::snprintf(full, sizeof(full), "%s.%s", m->name, key);

        TelemetryDescriptor* slot = nullptr;
        for (uint8_t i = 0; i < s_edge.telemetryCount; ++i) {
            if (std::strcmp(s_edge.telemetry[i].key, full) == 0) {
                slot = &s_edge.telemetry[i];
                break;
            }
        }
        if (!slot) {
            if (s_edge.telemetryCount >= kMaxTelemetry) {
                writeLog("WARN", "edge", "Telemetry table full (%u)", static_cast<unsigned>(kMaxTelemetry));
                return false;
            }
            slot = &s_edge.telemetry[s_edge.telemetryCount++];
        }

        std::strncpy(slot->key, full, sizeof(slot->key) - 1);
        slot->section  = section ? section : m->name;
        slot->label    = label ? label : key;
        slot->getter   = getter;
        slot->warnFn   = warnFn;
        slot->isRemote = false;
        return true;
    }
    return false;
}

bool edgeRequireLocalTier(PluginManifest* m, KernelTier tier) {
    if constexpr (kEnableEdgeFeatures) {
        const uint8_t idx = edgeFindPluginIdx(m);
        if (idx >= s_edge.pluginCount) return false;
        const KernelTier norm = normalizeTier(tier);
        if (static_cast<uint8_t>(norm) > static_cast<uint8_t>(s_edge.plugins[idx].minLocalTier)) {
            s_edge.plugins[idx].minLocalTier = norm;
        }
        return true;
    }
    return false;
}

bool edgeRequireReachableTier(PluginManifest* m, KernelTier tier) {
    if constexpr (kEnableEdgeFeatures) {
        const uint8_t idx = edgeFindPluginIdx(m);
        if (idx >= s_edge.pluginCount) return false;
        const KernelTier norm = normalizeTier(tier);
        if (static_cast<uint8_t>(norm) > static_cast<uint8_t>(s_edge.plugins[idx].minReachableTier)) {
            s_edge.plugins[idx].minReachableTier = norm;
        }
        return true;
    }
    return false;
}

bool edgeDependsOn(PluginManifest* m, const char* depName) {
    if constexpr (kEnableEdgeFeatures) {
        const uint8_t idx = edgeFindPluginIdx(m);
        if (idx >= s_edge.pluginCount || !depName || !depName[0]) return false;
        EdgePlugin& rec = s_edge.plugins[idx];
        for (uint8_t i = 0; i < rec.depCount; ++i) {
            if (std::strcmp(rec.deps[i], depName) == 0) return true;
        }
        if (rec.depCount >= kMaxPluginDeps) return false;
        rec.deps[rec.depCount++] = depName;
        return true;
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED IN EDGE
// ============================================================================

void edgeStopDependants() {
    if constexpr (kEnableEdgeFeatures) {
        bool changed = true;
        while (changed) {
            changed = false;
            for (uint8_t i = s_edge.pluginCount; i > 0; --i) {
                EdgePlugin& rec = s_edge.plugins[i - 1];
                if (!rec.started) continue;
                const char* miss = edgeMissingDep(rec);
                if (!miss) continue;
                PluginContext ctx(rec.manifest);
                rec.manifest->end(ctx);
                ctx.releaseAllPins();
                rec.started    = false;
                rec.missingDep = miss;
                markCapsDirty();
                changed        = true;
            }
        }
    }
}

bool edgeSetPluginEnabled(const char* pluginName, bool enabled) {
    if constexpr (kEnableEdgeFeatures) {
        EdgePlugin* rec = edgeFindPluginByName(pluginName);
        if (!rec || !rec->registered || rec->enabled == enabled) return false;
        rec->enabled = enabled;
        PluginContext ctx(rec->manifest);

        if (!enabled) {
            rec->missingDep = nullptr;
            if (rec->started) {
                rec->manifest->end(ctx);
                ctx.releaseAllPins();
                rec->started = false;
                markCapsDirty();
                edgeStopDependants();
            }
            return true;
        }
        if (!rec->started) {
            return beginAllPlugins() == ESP_OK;
        }
        return true;
    }
    return false;
}

size_t edgeGetPluginCount() {
    if constexpr (kEnableEdgeFeatures) return s_edge.pluginCount;
    return 0;
}

bool edgeGetPluginInfo(size_t idx, PluginInfo& out) {
    if constexpr (kEnableEdgeFeatures) {
        if (idx >= s_edge.pluginCount) return false;
        const EdgePlugin& rec = s_edge.plugins[idx];
        std::strncpy(out.name, rec.uniqueName, sizeof(out.name) - 1);
        out.name[sizeof(out.name) - 1] = '\0';
        out.version          = rec.manifest->version;
        out.tier             = rec.tier;
        out.minLocalTier     = rec.minLocalTier;
        out.minReachableTier = rec.minReachableTier;
        out.registered       = rec.registered;
        out.started          = rec.started;
        out.hasConflict      = rec.hasConflict;
        out.conflictPin      = rec.conflictPin;
        out.missingDep       = (rec.missingDep != nullptr);
        out.missingDepName   = rec.missingDep;
        return true;
    }
    return false;
}

} // namespace

/**
 * @brief Returns the plugin name owning `gpio` on Edge+, or `nullptr` if unclaimed (`G10`).
 * @param gpio Physical GPIO pin number.
 * @return Owner plugin name, or `nullptr`.
 */
const char* getPinOwnerName(int16_t gpio) {
    if constexpr (kEnableEdgeFeatures) {
        for (size_t i = 0; i < kMaxPins; ++i) {
            if (s_edge.pins[i].gpio == gpio) return s_edge.pins[i].ownerName;
        }
    } else {
        (void)gpio;
    }
    return nullptr;
}

} // namespace pk
namespace pk {
namespace {

/**
 * @brief Installs Edge's overrides when `"edge"` activates (skipped if `kActiveTier < 3`).
 */
void applyEdgeTier(KernelOps& ops, ContextOps& ctxOps) {
    kernel.version = PluginVersion(kEdgeVerMain, kEdgeVerMinor, kEdgeVerStep);

    replaceOp(ops.registerPlugin,       &edgeRegisterPlugin);
    replaceOp(ops.initAllPlugins,       &edgeInitAll);
    replaceOp(ops.beginAllPlugins,      &edgeBeginAll);
    replaceOp(ops.endAllPlugins,        &edgeEndAll);
    replaceOp(ops.getPluginCount,       &edgeGetPluginCount);
    replaceOp(ops.getPluginInfo,        &edgeGetPluginInfo);
    replaceOp(ops.setPluginEnabled,     &edgeSetPluginEnabled);
    replaceOp(ops.registerEventEmitter, &edgeRegisterEventEmitter, &s_prevRegisterEventEmitter);
    replaceOp(ops.subscribeEvent,       &edgeSubscribeEvent);
    replaceOp(ops.subscribeAllEvents,   &edgeSubscribeAllEvents);
    replaceOp(ops.findEventId,          &edgeFindEventId);
    replaceOp(ops.getEventName,         &edgeGetEventName);
    replaceOp(ops.getEventCount,        &edgeGetEventCount);
    replaceOp(ops.getEventNameByIndex,  &edgeGetEventNameByIndex);
    replaceOp(ops.postEvent,            &edgePostEvent);
    replaceOp(ops.postEventByName,      &edgePostEventByName);
    replaceOp(ops.getSettingCount,      &edgeGetSettingCount);
    replaceOp(ops.getSetting,           &edgeGetSetting);
    replaceOp(ops.setSettingFromString, &edgeSetSettingFromString);
    replaceOp(ops.resetAllSettings,     &edgeResetAllSettings);
    replaceOp(ops.getTelemetryCount,    &edgeGetTelemetryCount);
    replaceOp(ops.getTelemetry,         &edgeGetTelemetry);
    replaceOp(ops.updateTelemetry,      &edgeUpdateTelemetry);
    replaceOp(ops.syncCapabilities,     &edgeSyncCapabilities);

    replaceOp(ctxOps.requireLocalTier,     &edgeRequireLocalTier);
    replaceOp(ctxOps.requireReachableTier, &edgeRequireReachableTier);
    replaceOp(ctxOps.dependsOn,            &edgeDependsOn);
    replaceOp(ctxOps.exposeFunction,       &edgeExposeFunction,   &s_prevExposeFunction);
    replaceOp(ctxOps.exposeSetting,        &edgeExposeSetting);
    replaceOp(ctxOps.exposeTelemetry,      &edgeExposeTelemetry);
    replaceOp(ctxOps.claimPin,             &edgeClaimPin);
    replaceOp(ctxOps.releasePin,           &edgeReleasePin);
    replaceOp(ctxOps.releaseAllPins,       &edgeReleaseAllPins,   &s_prevReleaseAllPins);
    replaceOp(ctxOps.attachPinISR,         &edgeAttachPinISR,     &s_prevAttachPinISR);
    replaceOp(ctxOps.detachPinISR,         &edgeDetachPinISR,     &s_prevDetachPinISR);
}

/** @brief Tier 3 descriptor (`requiresExt = "nano"`, outside `exts[]`). */
const KernelTierOverlay kEdgeTierExt = {
    "edge",
    "nano",
    KernelTier::EDGE,
    kEdgeCoreName,
    kEdgeDefaultName,
    &applyEdgeTier
};

/** @brief Registers `"edge"` before `kernel.start()` runs. */
struct EdgeAutoRegister {
    EdgeAutoRegister() { registerKernelTier(kEdgeTierExt); }
};
EdgeAutoRegister s_edgeAutoRegister;

} // namespace
} // namespace pk
