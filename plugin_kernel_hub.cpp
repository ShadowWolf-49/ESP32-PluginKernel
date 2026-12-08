/**
 * @file plugin_kernel_hub.cpp
 * @brief TIER 5 OVERLAY: Upgrades `Lite` -> `Hub` (`ESP32-PluginKernelHub`).
 *
 * @details
 * Welcome to Tier 5 (`Hub`), the top tier of the `pico -> nano -> edge -> lite -> hub` ladder!
 * Dropping this file into your sketch folder automatically upgrades your kernel from `Lite` to `Hub`:
 * - Expands local limits to **`20` plugins / `48` subscribers / `24` hooks / `28` GPIO pins / `32` named events / `48` settings / `32` telemetry items / `14` boot log lines / `32` async event slots**,
 *   plus Hub-only caps (**`16` remote children / `48` remote settings / `48` remote telemetry / `12` task stacks**).
 * - Overwrites Lite's defaults with Hub's core name, device name, and version once `"hub"` activates
 *   (missing `plugin_kernel_lite.cpp` fails at compile time; a manual `kKernelTier < 5` clamp leaves Hub inactive).
 * - Patches setting, telemetry, task-stack, and all 9 remote-coordinator slots via `replaceOp(...)`.
 * - Adds **Remote Satellite Hosting** (`ChildId` leases, `pruneRemoteChild` vs. `forgetRemoteChild`, `dirty`/ack)
 *   and **Live FreeRTOS Task Stack Watermark Diagnostics**.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS FOR HUB** — Edit these variables to overwrite Lite's defaults!
 * - **SECTION 2: OVERRIDES OF LITE/EDGE/PICO FUNCTIONS** — Patches setting/telemetry queries,
 *   `registerTaskStack(...)`, and Pico's 9 default coordinator stubs via `replaceOp(...)`.
 * - **SECTION 3: NEW CAPABILITIES ADDED IN HUB** — Brand-new coordinator and watermark logic (`G17`–`G18`).
 */

#include "plugin_kernel.hpp"
#include <type_traits>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS FOR HUB (Overwrites Lite Defaults)
// ============================================================================

/** @brief Overwrites Lite's `kLiteCoreName` once `"hub"` activates. */
constexpr const char* kHubCoreName            = "ESP32-PluginKernelHub";
/** @brief Overwrites Lite's `kLiteDefaultName` once `"hub"` activates. */
constexpr const char* kHubDefaultName         = "ESP32-Hub";
/** @brief Semantic major version applied when `"hub"` activates. */
constexpr uint8_t     kHubVerMain             = 3;
/** @brief Semantic minor version applied when `"hub"` activates. */
constexpr uint8_t     kHubVerMinor            = 0;
/** @brief Semantic patch version applied when `"hub"` activates. */
constexpr uint8_t     kHubVerStep             = 0;

/** @brief Default child lease window in milliseconds used by `getFleetSummary(...)` (`G17`). */
constexpr uint32_t    kHubDefaultChildLeaseMs = 60000;

} // namespace
namespace pk {
namespace {

/** @brief Tracks one remote child node's monotonic lease (`G17`). */
struct RemoteChildSlot {
    ChildId  child      = {};    ///< Transport-agnostic prefix (never `fromLink`)
    uint64_t lastSeenMs = 0;     ///< Monotonic `esp_timer_get_time() / 1000`
    bool     stale      = false; ///< True after `markChildStale(...)`
};

/** @brief Tracks one FreeRTOS task handle for stack diagnostics (`G18`). */
struct HubTaskSlot {
    char         name[24] = {};             ///< Printable task name
    BaseType_t   core     = tskNO_AFFINITY; ///< Assigned CPU core
    TaskHandle_t handle   = nullptr;        ///< FreeRTOS handle
};

/** @brief Owned copies of remote labels so parsers never leave dangling pointers. */
struct RemoteTextSlot {
    char groupOrSection[24] = {};
    char label[28]          = {};
};

/** @brief Complete static RAM owned by Hub (`0` bytes allocated below tier 5). */
struct HubState {
    RemoteChildSlot     children[kMaxRemoteChildren > 0 ? kMaxRemoteChildren : 1]             = {};
    uint8_t             childCount                                                            = 0;
    SettingDescriptor   remoteSettings[kMaxRemoteSettings > 0 ? kMaxRemoteSettings : 1]       = {};
    RemoteTextSlot      remoteSettingText[kMaxRemoteSettings > 0 ? kMaxRemoteSettings : 1]    = {};
    uint8_t             remoteSettingCount                                                    = 0;
    TelemetryDescriptor remoteTelemetry[kMaxRemoteTelemetry > 0 ? kMaxRemoteTelemetry : 1]    = {};
    RemoteTextSlot      remoteTelemetryText[kMaxRemoteTelemetry > 0 ? kMaxRemoteTelemetry : 1]= {};
    uint8_t             remoteTelemetryCount                                                  = 0;
    HubTaskSlot         tasks[kMaxTaskStacks > 0 ? kMaxTaskStacks : 1]                        = {};
    uint8_t             taskCount                                                             = 0;
};

/** @brief 1-byte placeholder when `kEnableHubFeatures == false`. */
struct EmptyHub {};

/** @brief Active Hub storage, stripped when `kActiveTier` is clamped below `5`. */
std::conditional_t<kEnableHubFeatures, HubState, EmptyHub> s_hub;

size_t (*s_prevGetSettingCount)()                                 = nullptr;
bool   (*s_prevGetSetting)(size_t, SettingDescriptor&)            = nullptr;
bool   (*s_prevSetSettingFromString)(const char*, const String&)  = nullptr;
size_t (*s_prevGetTelemetryCount)()                               = nullptr;
bool   (*s_prevGetTelemetry)(size_t, TelemetryDescriptor&)        = nullptr;
bool   (*s_prevUpdateTelemetry)(const char*, const String&, bool) = nullptr;

} // namespace
} // namespace pk
namespace pk {
namespace {

/** @brief Monotonic uptime in milliseconds without `millis()` wrap issues. */
uint64_t hubUptimeMs() {
    return static_cast<uint64_t>(esp_timer_get_time() / 1000LL);
}

/** @brief Copies `src` (or `fallback`) into fixed buffer `dst`. */
void copyLabel(char* dst, size_t dstLen, const char* src, const char* fallback) {
    if (!dst || dstLen == 0) return;
    const char* text = (src && src[0]) ? src : fallback;
    std::strncpy(dst, text, dstLen - 1);
    dst[dstLen - 1] = '\0';
}

/** @brief Finds the lease slot index for `child`, or `-1` if absent. */
int findChildSlot(const ChildId& child) {
    if constexpr (kEnableHubFeatures) {
        if (!child.valid()) return -1;
        for (uint8_t i = 0; i < s_hub.childCount; ++i) {
            if (std::strcmp(s_hub.children[i].child.prefix, child.prefix) == 0) {
                return static_cast<int>(i);
            }
        }
    } else {
        (void)child;
    }
    return -1;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF LITE/EDGE/PICO FUNCTIONS (Patched via replaceOp)
// ============================================================================

/** @brief Returns local settings (`prevOut`) plus hosted remote settings. */
size_t hubGetSettingCount() {
    const size_t local = s_prevGetSettingCount ? s_prevGetSettingCount() : 0;
    if constexpr (kEnableHubFeatures) return local + s_hub.remoteSettingCount;
    return local;
}

/** @brief Reads local setting `0..local-1` or remote setting `local..total-1`. */
bool hubGetSetting(size_t idx, SettingDescriptor& out) {
    const size_t local = s_prevGetSettingCount ? s_prevGetSettingCount() : 0;
    if (idx < local) return s_prevGetSetting ? s_prevGetSetting(idx, out) : false;
    if constexpr (kEnableHubFeatures) {
        const size_t rIdx = idx - local;
        if (rIdx >= s_hub.remoteSettingCount) return false;
        out = s_hub.remoteSettings[rIdx];
        return true;
    }
    return false;
}

/**
 * @brief Writes a local setting via `prevOut`, or stages a remote write with `dirty = true`.
 * @details Enforces `checkSettingPolicies(...)` on remote keys too.
 */
bool hubSetSettingFromString(const char* fullKey, const String& rawVal) {
    if (s_prevSetSettingFromString && s_prevSetSettingFromString(fullKey, rawVal)) {
        return true;
    }
    if constexpr (kEnableHubFeatures) {
        if (!fullKey || !fullKey[0]) return false;
        if (!checkSettingPolicies(fullKey, rawVal)) return false;
        for (uint8_t i = 0; i < s_hub.remoteSettingCount; ++i) {
            SettingDescriptor& d = s_hub.remoteSettings[i];
            if (std::strcmp(d.fullKey, fullKey) == 0) {
                std::strncpy(d.shadowVal, rawVal.c_str(), sizeof(d.shadowVal) - 1);
                d.shadowVal[sizeof(d.shadowVal) - 1] = '\0';
                d.dirty = true;
                return true;
            }
        }
    }
    return false;
}

size_t hubGetTelemetryCount() {
    const size_t local = s_prevGetTelemetryCount ? s_prevGetTelemetryCount() : 0;
    if constexpr (kEnableHubFeatures) return local + s_hub.remoteTelemetryCount;
    return local;
}

bool hubGetTelemetry(size_t idx, TelemetryDescriptor& out) {
    const size_t local = s_prevGetTelemetryCount ? s_prevGetTelemetryCount() : 0;
    if (idx < local) return s_prevGetTelemetry ? s_prevGetTelemetry(idx, out) : false;
    if constexpr (kEnableHubFeatures) {
        const size_t rIdx = idx - local;
        if (rIdx >= s_hub.remoteTelemetryCount) return false;
        out = s_hub.remoteTelemetry[rIdx];
        return true;
    }
    return false;
}

bool hubUpdateTelemetry(const char* fullKey, const String& value, bool warn) {
    if (s_prevUpdateTelemetry && s_prevUpdateTelemetry(fullKey, value, warn)) {
        return true;
    }
    if constexpr (kEnableHubFeatures) {
        if (!fullKey || !fullKey[0]) return false;
        for (uint8_t i = 0; i < s_hub.remoteTelemetryCount; ++i) {
            TelemetryDescriptor& t = s_hub.remoteTelemetry[i];
            if (std::strcmp(t.key, fullKey) == 0) {
                std::strncpy(t.pushedVal, value.c_str(), sizeof(t.pushedVal) - 1);
                t.pushedVal[sizeof(t.pushedVal) - 1] = '\0';
                t.pushedWarn = warn;
                return true;
            }
        }
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED IN HUB (Installed via replaceOp)
// ============================================================================

/** @brief Registers or updates one hosted remote setting under `child.prefix`. */
bool hubRegisterRemoteSetting(const ChildId& child, const char* group, const char* label,
                              const char* localKey, SettingType type, const String& currentVal,
                              float minVal, float maxVal, bool allowZero) {
    if constexpr (kEnableHubFeatures) {
        char fullKey[44];
        if (!formatChildKey(child, localKey, fullKey, sizeof(fullKey))) return false;

        for (uint8_t i = 0; i < s_hub.remoteSettingCount; ++i) {
            SettingDescriptor& d = s_hub.remoteSettings[i];
            if (std::strcmp(d.fullKey, fullKey) == 0) {
                std::strncpy(d.shadowVal, currentVal.c_str(), sizeof(d.shadowVal) - 1);
                d.shadowVal[sizeof(d.shadowVal) - 1] = '\0';
                d.dirty = false;
                return true;
            }
        }
        if (s_hub.remoteSettingCount >= kMaxRemoteSettings) {
            writeLog("WARN", "hub", "Remote setting table full (%u)",
                     static_cast<unsigned>(kMaxRemoteSettings));
            return false;
        }

        const uint8_t idx    = s_hub.remoteSettingCount++;
        SettingDescriptor& d = s_hub.remoteSettings[idx];
        RemoteTextSlot& txt  = s_hub.remoteSettingText[idx];
        copyLabel(txt.groupOrSection, sizeof(txt.groupOrSection), group, "Remote");
        copyLabel(txt.label, sizeof(txt.label), label, localKey);

        d = SettingDescriptor{};
        std::strncpy(d.fullKey, fullKey, sizeof(d.fullKey) - 1);
        d.group     = txt.groupOrSection;
        d.label     = txt.label;
        d.type      = type;
        d.varPtr    = nullptr;
        d.isRemote  = true;
        d.dirty     = false;
        d.minVal    = minVal;
        d.maxVal    = maxVal;
        d.allowZero = allowZero;
        std::strncpy(d.defVal, currentVal.c_str(), sizeof(d.defVal) - 1);
        std::strncpy(d.shadowVal, currentVal.c_str(), sizeof(d.shadowVal) - 1);
        return true;
    }
    return false;
}

/** @brief Clears `dirty` once a transport confirms delivery to the child. */
bool hubAckRemoteSetting(const char* fullKey) {
    if constexpr (kEnableHubFeatures) {
        if (!fullKey || !fullKey[0]) return false;
        for (uint8_t i = 0; i < s_hub.remoteSettingCount; ++i) {
            if (std::strcmp(s_hub.remoteSettings[i].fullKey, fullKey) == 0) {
                s_hub.remoteSettings[i].dirty = false;
                return true;
            }
        }
    }
    return false;
}

/** @brief Registers one hosted remote telemetry metric under `child.prefix`. */
bool hubRegisterRemoteTelemetry(const ChildId& child, const char* section,
                                const char* localKey, const char* label) {
    if constexpr (kEnableHubFeatures) {
        char fullKey[44];
        if (!formatChildKey(child, localKey, fullKey, sizeof(fullKey))) return false;

        for (uint8_t i = 0; i < s_hub.remoteTelemetryCount; ++i) {
            if (std::strcmp(s_hub.remoteTelemetry[i].key, fullKey) == 0) return true;
        }
        if (s_hub.remoteTelemetryCount >= kMaxRemoteTelemetry) {
            writeLog("WARN", "hub", "Remote telemetry table full (%u)",
                     static_cast<unsigned>(kMaxRemoteTelemetry));
            return false;
        }

        const uint8_t idx      = s_hub.remoteTelemetryCount++;
        TelemetryDescriptor& t = s_hub.remoteTelemetry[idx];
        RemoteTextSlot& txt    = s_hub.remoteTelemetryText[idx];
        copyLabel(txt.groupOrSection, sizeof(txt.groupOrSection), section, "Remote");
        copyLabel(txt.label, sizeof(txt.label), label, localKey);

        t = TelemetryDescriptor{};
        std::strncpy(t.key, fullKey, sizeof(t.key) - 1);
        t.section  = txt.groupOrSection;
        t.label    = txt.label;
        t.isRemote = true;
        return true;
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

bool hubTouchRemoteChild(const ChildId& child) {
    if constexpr (kEnableHubFeatures) {
        if (!child.valid()) return false;
        const int idx = findChildSlot(child);
        if (idx >= 0) {
            s_hub.children[idx].lastSeenMs = hubUptimeMs();
            s_hub.children[idx].stale      = false;
            return true;
        }
        if (s_hub.childCount >= kMaxRemoteChildren) {
            writeLog("WARN", "hub", "Remote child table full (%u)",
                     static_cast<unsigned>(kMaxRemoteChildren));
            return false;
        }
        s_hub.children[s_hub.childCount++] = RemoteChildSlot{child, hubUptimeMs(), false};
        return true;
    }
    return false;
}

bool hubIsChildOnline(const ChildId& child, uint32_t timeoutMs) {
    if constexpr (kEnableHubFeatures) {
        const int idx = findChildSlot(child);
        if (idx < 0 || s_hub.children[idx].stale) return false;
        return (hubUptimeMs() - s_hub.children[idx].lastSeenMs) <= timeoutMs;
    }
    return false;
}

bool hubMarkChildStale(const ChildId& child) {
    if constexpr (kEnableHubFeatures) {
        const int idx = findChildSlot(child);
        if (idx < 0) return false;
        s_hub.children[idx].stale = true;
        return true;
    }
    return false;
}

/** @brief Compacts one child's items while keeping parallel label slots in sync. */
bool hubPruneRemoteChild(const ChildId& child) {
    if constexpr (kEnableHubFeatures) {
        if (!child.valid()) return false;
        bool removed = false;

        uint8_t dstSet = 0;
        for (uint8_t i = 0; i < s_hub.remoteSettingCount; ++i) {
            if (matchChildKey(child, s_hub.remoteSettings[i].fullKey)) {
                removed = true;
                continue;
            }
            if (dstSet != i) {
                s_hub.remoteSettingText[dstSet] = s_hub.remoteSettingText[i];
                s_hub.remoteSettings[dstSet]    = s_hub.remoteSettings[i];
                s_hub.remoteSettings[dstSet].group = s_hub.remoteSettingText[dstSet].groupOrSection;
                s_hub.remoteSettings[dstSet].label = s_hub.remoteSettingText[dstSet].label;
            }
            ++dstSet;
        }
        s_hub.remoteSettingCount = dstSet;

        uint8_t dstTel = 0;
        for (uint8_t i = 0; i < s_hub.remoteTelemetryCount; ++i) {
            if (matchChildKey(child, s_hub.remoteTelemetry[i].key)) {
                removed = true;
                continue;
            }
            if (dstTel != i) {
                s_hub.remoteTelemetryText[dstTel] = s_hub.remoteTelemetryText[i];
                s_hub.remoteTelemetry[dstTel]     = s_hub.remoteTelemetry[i];
                s_hub.remoteTelemetry[dstTel].section = s_hub.remoteTelemetryText[dstTel].groupOrSection;
                s_hub.remoteTelemetry[dstTel].label   = s_hub.remoteTelemetryText[dstTel].label;
            }
            ++dstTel;
        }
        s_hub.remoteTelemetryCount = dstTel;
        return removed;
    }
    return false;
}

/** @brief Prunes items and frees the child's lease slot (dead node or shard move). */
bool hubForgetRemoteChild(const ChildId& child) {
    if constexpr (kEnableHubFeatures) {
        const bool pruned = hubPruneRemoteChild(child);
        const int idx = findChildSlot(child);
        if (idx < 0) return pruned;
        for (uint8_t i = static_cast<uint8_t>(idx + 1); i < s_hub.childCount; ++i) {
            s_hub.children[i - 1] = s_hub.children[i];
        }
        s_hub.children[--s_hub.childCount] = RemoteChildSlot{};
        return true;
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

bool hubRegisterTaskStack(const char* name, BaseType_t core, TaskHandle_t handle) {
    if constexpr (kEnableHubFeatures) {
        if (!handle) return false;
        for (uint8_t i = 0; i < s_hub.taskCount; ++i) {
            if (s_hub.tasks[i].handle == handle) return true;
        }
        if (s_hub.taskCount >= kMaxTaskStacks) {
            writeLog("WARN", "hub", "Task stack table full (%u)",
                     static_cast<unsigned>(kMaxTaskStacks));
            return false;
        }
        HubTaskSlot& slot = s_hub.tasks[s_hub.taskCount++];
        std::strncpy(slot.name, name ? name : "pk_task", sizeof(slot.name) - 1);
        slot.name[sizeof(slot.name) - 1] = '\0';
        slot.core   = core;
        slot.handle = handle;
        return true;
    }
    return false;
}

size_t hubGetTaskStackCount() {
    if constexpr (kEnableHubFeatures) return s_hub.taskCount;
    return 0;
}

bool hubGetTaskStackInfo(size_t idx, TaskStackInfo& out) {
    if constexpr (kEnableHubFeatures) {
        if (idx >= s_hub.taskCount || !s_hub.tasks[idx].handle) return false;
        const HubTaskSlot& slot = s_hub.tasks[idx];
        std::strncpy(out.name, slot.name, sizeof(out.name) - 1);
        out.name[sizeof(out.name) - 1] = '\0';
        out.core           = slot.core;
        out.freeStackBytes = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(slot.handle)) *
                             sizeof(StackType_t);
        return true;
    }
    return false;
}

FleetSummary hubGetFleetSummary(uint32_t lowStackBytes) {
    FleetSummary sum;
    if constexpr (kEnableHubFeatures) {
        const uint64_t nowMs = hubUptimeMs();
        for (uint8_t i = 0; i < s_hub.childCount; ++i) {
            const RemoteChildSlot& c = s_hub.children[i];
            if (!c.stale && (nowMs - c.lastSeenMs) <= kHubDefaultChildLeaseMs) {
                ++sum.onlineChildren;
            }
        }
        for (uint8_t i = 0; i < s_hub.remoteSettingCount; ++i) {
            if (s_hub.remoteSettings[i].dirty) ++sum.dirtyRemoteSettings;
        }
        TaskStackInfo info;
        for (uint8_t i = 0; i < s_hub.taskCount; ++i) {
            if (hubGetTaskStackInfo(i, info) && info.freeStackBytes < lowStackBytes) {
                ++sum.lowStackTasks;
            }
        }
    } else {
        (void)lowStackBytes;
    }
    return sum;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Installs Hub's overrides when `"hub"` activates (skipped if `kActiveTier < 5`).
 */
void applyHubTier(KernelOps& ops, ContextOps& ctxOps) {
    kernel.version = PluginVersion(kHubVerMain, kHubVerMinor, kHubVerStep);

    replaceOp(ops.getSettingCount,         &hubGetSettingCount,      &s_prevGetSettingCount);
    replaceOp(ops.getSetting,              &hubGetSetting,           &s_prevGetSetting);
    replaceOp(ops.setSettingFromString,    &hubSetSettingFromString, &s_prevSetSettingFromString);
    replaceOp(ops.getTelemetryCount,       &hubGetTelemetryCount,    &s_prevGetTelemetryCount);
    replaceOp(ops.getTelemetry,            &hubGetTelemetry,         &s_prevGetTelemetry);
    replaceOp(ops.updateTelemetry,         &hubUpdateTelemetry,      &s_prevUpdateTelemetry);
    replaceOp(ops.getTaskStackCount,       &hubGetTaskStackCount);
    replaceOp(ops.getTaskStackInfo,        &hubGetTaskStackInfo);
    replaceOp(ops.registerRemoteSetting,   &hubRegisterRemoteSetting);
    replaceOp(ops.ackRemoteSetting,        &hubAckRemoteSetting);
    replaceOp(ops.registerRemoteTelemetry, &hubRegisterRemoteTelemetry);
    replaceOp(ops.touchRemoteChild,        &hubTouchRemoteChild);
    replaceOp(ops.isChildOnline,           &hubIsChildOnline);
    replaceOp(ops.markChildStale,          &hubMarkChildStale);
    replaceOp(ops.pruneRemoteChild,        &hubPruneRemoteChild);
    replaceOp(ops.forgetRemoteChild,       &hubForgetRemoteChild);
    replaceOp(ops.getFleetSummary,         &hubGetFleetSummary);

    replaceOp(ctxOps.registerTaskStack,    &hubRegisterTaskStack);
}

/** @brief Tier 5 descriptor (`requiresExt = "lite"`, `isTier = true`). */
const KernelExtension kHubTierExt = {
    "hub",
    "lite",
    true,
    KernelTier::HUB,
    kHubCoreName,
    kHubDefaultName,
    &applyHubTier,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr
};

/** @brief Registers `"hub"` before `kernel.start()` runs. */
struct HubAutoRegister {
    HubAutoRegister() { registerKernelExtension(kHubTierExt); }
};
HubAutoRegister s_hubAutoRegister;

} // namespace
} // namespace pk
