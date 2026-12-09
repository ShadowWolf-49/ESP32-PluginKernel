/**
 * @file plugin_kernel_pico.cpp
 * @brief TIER 1 (BASE): Minimal Leaf Kernel (`ESP32-PluginKernelPico`).
 *
 * @details
 * Welcome to Tier 1 (`Pico`), the base of the `pico -> nano -> edge -> lite -> hub` ladder!
 * Every higher tier builds on this file without deleting earlier functions:
 * - Starts at **`4` plugins / `4` subscribers / `4` hooks / `1` log sink / `6` boot log lines / `2` `dependsOn` slots**.
 * - Keeps tier upgrades (`tierOverlays[4]`) separate from additive core extensions (`exts[kMaxKernelExts]`).
 * - Provides **buffered plugin registration**, **3-phase lifecycle** with dependant-safe teardown,
 *   **FNV-1a filtered + wildcard events**, **`ownerIdx`-gated subs & hooks**, and **`ALLOW`/`DENY` event policies**.
 * - Adds **split tier gates** (`requireLocalTier` / `requireReachableTier`), **capability queries**,
 *   **raw one-hop relay**, and **`ChildId` helpers** — while never naming `nano`, `edge`, `lite`, or `hub` symbols directly.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS FOR PICO** — Edit these variables to set the base defaults!
 * - **SECTION 2: BASE DISPATCH TABLES** — Initial `KernelOps` / `ContextOps` slots higher tiers patch via `replaceOp(...)`.
 * - **SECTION 3: CORE PICO CAPABILITIES** — Base features shared by all 5 tiers
 *   (tier overlays capped at `kActiveTier`, core extensions, lifecycle, events, hooks, `H|...`, `Q`/`C|`, relay, and `ChildId`).
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS FOR PICO (Higher Tiers Overwrite These)
// ============================================================================

/** @brief Core name reported before an active higher tier replaces it. */
constexpr const char* kPicoCoreName    = "ESP32-PluginKernelPico";
/** @brief Default friendly node name before a sketch or active tier changes it. */
constexpr const char* kPicoDefaultName = "ESP32-Pico";
/** @brief Semantic major version assigned to `kernel.version` on boot. */
constexpr uint8_t     kPicoVerMain     = 3;
/** @brief Semantic minor version assigned to `kernel.version` on boot. */
constexpr uint8_t     kPicoVerMinor    = 0;
/** @brief Semantic patch version assigned to `kernel.version` on boot. */
constexpr uint8_t     kPicoVerStep     = 0;

} // namespace
namespace pk {
namespace {

// ============================================================================
// SECTION 2: BASE DISPATCH TABLES (Tiers Overwrite Slots via replaceOp)
// ============================================================================

struct PicoState;
PicoState& state();
void initBaseTables();

/** @brief Active kernel function table; tiers patch slots via `replaceOp(...)`. */
KernelOps s_ops;
/** @brief Active `PluginContext` backend; tiers patch slots via `replaceOp(...)`. */
ContextOps s_ctxOps;
/** @brief Guards one-time population of `s_ops` and `s_ctxOps`. */
bool s_tablesReady = false;

/**
 * @brief Ensures `s_ops` and `s_ctxOps` hold Pico's defaults before first use.
 */
void ensureTables() {
    if (!s_tablesReady) {
        s_tablesReady = true;
        initBaseTables();
    }
}

} // namespace
} // namespace pk
namespace pk {
namespace {

// ============================================================================
// SECTION 3: CORE PICO CAPABILITIES (G1–G4)
// ============================================================================

/** @brief Registered additive core extension (`0` `kMaxPlugins` slots). */
struct ExtSlot {
    const KernelExtension* ext    = nullptr; ///< Static descriptor pointer
    bool                   active = false;   ///< True once active in the chain
};

/** @brief One local plugin entry in `kMaxPlugins`. */
struct PicoPlugin {
    PluginManifest* manifest             = nullptr;          ///< Plugin manifest
    char            uniqueName[24]       = {};               ///< Auto-numbered name
    KernelTier      minLocalTier         = KernelTier::PICO; ///< On-chip floor
    KernelTier      minReachableTier     = KernelTier::PICO; ///< Network-aware floor
    const char*     deps[kMaxPluginDeps] = {};               ///< Required extension or plugin names
    uint8_t         depCount             = 0;                ///< Active dependency count
    bool            registered           = false;            ///< True after `onRegister`
    bool            started              = false;            ///< Gates subs & hooks
    const char*     missingDep           = nullptr;          ///< First missing dependency
};

/** @brief Event subscription gated by `ownerIdx` (`kCoreOwnerIdx` = always active). */
struct PicoSub {
    EventId        eventId       = kInvalidEvent; ///< FNV-1a ID, or `kInvalidEvent` for wildcard
    EventHandlerFn handler       = nullptr;       ///< Callback
    uint16_t       subscriberTag = 0;             ///< Anti-echo tag
    uint8_t        ownerIdx      = kCoreOwnerIdx; ///< Owning plugin index
};

/** @brief Function hook gated by `ownerIdx`. */
struct PicoHook {
    const char* name     = nullptr;       ///< Hook name
    HookFn      fn       = nullptr;       ///< Callback
    uint8_t     ownerIdx = kCoreOwnerIdx; ///< Owning plugin index
};

/** @brief Static early-boot log line replayed to the first log sink. */
struct BootLogEntry {
    char level[12]        = {};
    char tag[24]          = {};
    char msg[kLogLineLen] = {};
};

/** @brief Complete static RAM state owned by Pico. */
struct PicoState {
    const char*              coreName                      = kPicoCoreName;
    char                     deviceName[kMaxDeviceNameLen] = {};
    bool                     nameReady                     = false;
    KernelTier               localTier                     = KernelTier::PICO;
    KernelTier               networkTier                   = static_cast<KernelTier>(0);
    bool                     tierDirty                     = false;
    bool                     capsDirty                     = false;

    const KernelTierOverlay* tierOverlays[4]               = {};
    uint8_t                  tierOverlayCount              = 0;
    ExtSlot                  exts[kMaxKernelExts]          = {};
    uint8_t                  extCount                      = 0;
    bool                     extsResolved                  = false;
    bool                     extsInited                    = false;
    bool                     extsBegun                     = false;

    PluginManifest*          rawManifests[kMaxPlugins]     = {};
    uint8_t                  rawCount                      = 0;

    PicoPlugin               plugins[kMaxPlugins]          = {};
    uint8_t                  pluginCount                   = 0;
    PicoSub                  subs[kMaxEventSubs]           = {};
    uint8_t                  subCount                      = 0;
    PicoHook                 hooks[kMaxHooks]              = {};
    uint8_t                  hookCount                     = 0;

    EventPolicyFn            eventPolicies[kMaxEventPolicies]                                  = {};
    uint8_t                  eventPolicyCount                                                  = 0;
    SettingPolicyFn          settingPolicies[kMaxSettingPolicies > 0 ? kMaxSettingPolicies : 1] = {};
    uint8_t                  settingPolicyCount                                                = 0;

    LogSinkFn                logSinks[kMaxLogSinks]        = {};
    uint8_t                  logSinkCount                  = 0;
    BootLogEntry             bootLogs[kBootLogSlots]       = {};
    uint8_t                  bootLogCount                  = 0;
    bool                     bootLogsFlushed               = false;

    RelayOutFn               upstreamRelay                 = nullptr;
    CapabilitySinkFn         lastCapSink                   = nullptr;
    const char*              lastEvtName                   = "PK_EVT";
};

PicoState& state() {
    static PicoState s;
    if (!s.nameReady) {
        s.nameReady = true;
        std::strncpy(s.deviceName, kPicoDefaultName, sizeof(s.deviceName) - 1);
        s.deviceName[sizeof(s.deviceName) - 1] = '\0';
        kernel.version = PluginVersion(kPicoVerMain, kPicoVerMinor, kPicoVerStep);
    }
    return s;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Hashes an event name into a 16-bit FNV-1a ID (`0xFFFF` reserved as sentinel).
 * @param str Null-terminated event name.
 * @return 16-bit `EventId`, or `kInvalidEvent` if empty.
 */
EventId hashEventName(const char* str) {
    if (!str || str[0] == '\0') return kInvalidEvent;
    uint16_t h = 0x811Cu;
    for (const char* p = str; *p != '\0'; ++p) {
        h ^= static_cast<uint8_t>(*p);
        h = static_cast<uint16_t>(h * 0x0193u);
    }
    return (h == kInvalidEvent) ? 0xFFFEu : h;
}

/**
 * @brief Checks whether `uniqueName` satisfies base dependency `depName` (`foo` or `foo_2`).
 */
bool matchesDepName(const char* uniqueName, const char* depName) {
    if (!uniqueName || !depName || depName[0] == '\0') return false;
    const size_t len = std::strlen(depName);
    return std::strncmp(uniqueName, depName, len) == 0 &&
           (uniqueName[len] == '\0' || uniqueName[len] == '_');
}

/**
 * @brief Finds a plugin index by manifest pointer, or `kCoreOwnerIdx` if absent.
 */
uint8_t findPluginIdx(const PluginManifest* m) {
    if (!m) return kCoreOwnerIdx;
    PicoState& st = state();
    for (uint8_t i = 0; i < st.pluginCount; ++i) {
        if (st.plugins[i].manifest == m) return i;
    }
    return kCoreOwnerIdx;
}

/**
 * @brief Returns true when a subscriber or hook owner is allowed to run.
 */
bool isOwnerActive(uint8_t ownerIdx) {
    if (ownerIdx == kCoreOwnerIdx) return true;
    PicoState& st = state();
    return (ownerIdx < st.pluginCount) && st.plugins[ownerIdx].started;
}

/**
 * @brief Returns the first unsatisfied dependency for `rec`, or `nullptr`.
 * @details Checks active tiers/core extensions first, then started plugins.
 */
const char* findMissingDep(const PicoPlugin& rec) {
    PicoState& st = state();
    for (uint8_t d = 0; d < rec.depCount; ++d) {
        if (isExtensionActive(rec.deps[d])) continue;
        bool ok = false;
        for (uint8_t j = 0; j < st.pluginCount; ++j) {
            if (st.plugins[j].started && matchesDepName(st.plugins[j].uniqueName, rec.deps[d])) {
                ok = true;
                break;
            }
        }
        if (!ok) return rec.deps[d];
    }
    return nullptr;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

/**
 * @brief Activates contiguous tiers up to `kActiveTier`, then additive core extensions.
 * @details Only `KernelTierOverlay` entries receive `apply(s_ops, s_ctxOps)`.
 */
void resolveExtensionsOnce() {
    PicoState& st = state();
    if (st.extsResolved) return;
    st.extsResolved = true;
    ensureTables();

    for (uint8_t rank = 2; rank <= kActiveTier; ++rank) {
        for (uint8_t i = 0; i < st.tierOverlayCount; ++i) {
            const KernelTierOverlay* t = st.tierOverlays[i];
            if (!t || static_cast<uint8_t>(t->tierLevel) != rank) continue;
            if (!isExtensionActive(t->requiresExt)) continue;

            st.localTier = t->tierLevel;
            if (t->coreName) st.coreName = t->coreName;
            if (t->defaultName && t->defaultName[0] != '\0') {
                std::strncpy(st.deviceName, t->defaultName, sizeof(st.deviceName) - 1);
                st.deviceName[sizeof(st.deviceName) - 1] = '\0';
            }
            if (t->apply) t->apply(s_ops, s_ctxOps);
        }
    }

    bool progress = true;
    while (progress) {
        progress = false;
        for (uint8_t i = 0; i < st.extCount; ++i) {
            const KernelExtension* e = st.exts[i].ext;
            if (!e || st.exts[i].active) continue;
            if (!isExtensionActive(e->requiresExt)) continue;
            st.exts[i].active = true;
            if (e->onActivate) e->onActivate();
            progress = true;
        }
    }

    for (uint8_t i = 0; i < st.extCount; ++i) {
        const KernelExtension* e = st.exts[i].ext;
        if (!e || st.exts[i].active) continue;
        writeLog("WARN", e->name ? e->name : "ext", "Parked: missing %s",
                 e->requiresExt ? e->requiresExt : "base");
    }
}

bool isTierName(const char* name) {
    return name && (std::strcmp(name, "pico") == 0 ||
                    std::strcmp(name, "nano") == 0 ||
                    std::strcmp(name, "edge") == 0 ||
                    std::strcmp(name, "lite") == 0 ||
                    std::strcmp(name, "hub")  == 0);
}

} // namespace

bool registerKernelTier(const KernelTierOverlay& tier) {
    if (!tier.name || tier.name[0] == '\0') return false;
    PicoState& st = state();
    if (st.tierOverlayCount >= 4) return false;
    st.tierOverlays[st.tierOverlayCount++] = &tier;
    return true;
}

bool registerKernelExtension(const KernelExtension& ext) {
    if (!ext.name || ext.name[0] == '\0') return false;
    if (isTierName(ext.name)) {
        writeLog("WARN", "PK", "Reserved tier name: %s", ext.name);
        return false;
    }
    PicoState& st = state();
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].ext && std::strcmp(st.exts[i].ext->name, ext.name) == 0) {
            writeLog("WARN", "PK", "Duplicate extension: %s", ext.name);
            return false;
        }
    }
    if (st.extCount >= kMaxKernelExts) {
        writeLog("WARN", "PK", "Extension table full (%u)", static_cast<unsigned>(kMaxKernelExts));
        return false;
    }
    st.exts[st.extCount++] = ExtSlot{&ext, false};
    return true;
}

bool isExtensionActive(const char* extName) {
    if (!extName || extName[0] == '\0') return true;
    const uint8_t cur = static_cast<uint8_t>(state().localTier);
    if (std::strcmp(extName, "pico") == 0) return cur >= 1;
    if (std::strcmp(extName, "nano") == 0) return cur >= 2;
    if (std::strcmp(extName, "edge") == 0) return cur >= 3;
    if (std::strcmp(extName, "lite") == 0) return cur >= 4;
    if (std::strcmp(extName, "hub")  == 0) return cur >= 5;
    PicoState& st = state();
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].active && st.exts[i].ext && std::strcmp(st.exts[i].ext->name, extName) == 0) {
            return true;
        }
    }
    return false;
}

bool addEventPolicy(EventPolicyFn fn) {
    if (!fn) return false;
    PicoState& st = state();
    if (st.eventPolicyCount >= kMaxEventPolicies) {
        writeLog("WARN", "PK", "Event policy table full");
        return false;
    }
    st.eventPolicies[st.eventPolicyCount++] = fn;
    return true;
}

bool addSettingPolicy(SettingPolicyFn fn) {
    if (!fn || kMaxSettingPolicies == 0) return false;
    PicoState& st = state();
    if (st.settingPolicyCount >= kMaxSettingPolicies) {
        writeLog("WARN", "PK", "Setting policy table full");
        return false;
    }
    st.settingPolicies[st.settingPolicyCount++] = fn;
    return true;
}

bool checkEventPolicies(const Event& evt) {
    PicoState& st = state();
    for (uint8_t i = 0; i < st.eventPolicyCount; ++i) {
        if (st.eventPolicies[i] && st.eventPolicies[i](evt) == PolicyVerdict::DENY) return false;
    }
    return true;
}

bool checkSettingPolicies(const char* fullKey, const String& rawVal) {
    if (!fullKey) return false;
    PicoState& st = state();
    for (uint8_t i = 0; i < st.settingPolicyCount; ++i) {
        if (st.settingPolicies[i] &&
            st.settingPolicies[i](fullKey, rawVal) == PolicyVerdict::DENY) {
            return false;
        }
    }
    return true;
}

void notifyEventExtensions(const Event& evt) {
    PicoState& st = state();
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].active && st.exts[i].ext && st.exts[i].ext->onEvent) {
            st.exts[i].ext->onEvent(evt);
        }
    }
}

void initExtensions() {
    PicoState& st = state();
    if (st.extsInited) return;
    st.extsInited = true;
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].active && st.exts[i].ext && st.exts[i].ext->onInit) {
            st.exts[i].ext->onInit();
        }
    }
}

void beginExtensions() {
    PicoState& st = state();
    if (st.extsBegun) return;
    st.extsBegun = true;
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].active && st.exts[i].ext && st.exts[i].ext->onBegin) {
            st.exts[i].ext->onBegin();
        }
    }
}

void endExtensions() {
    PicoState& st = state();
    if (!st.extsBegun) return;
    st.extsBegun = false;
    for (uint8_t i = st.extCount; i > 0; --i) {
        if (st.exts[i - 1].active && st.exts[i - 1].ext && st.exts[i - 1].ext->onEnd) {
            st.exts[i - 1].ext->onEnd();
        }
    }
}

void markCapsDirty() {
    state().capsDirty = true;
}

} // namespace pk
namespace pk {
namespace {

bool picoRegisterPlugin(PluginManifest& manifest) {
    PicoState& st = state();
    if (st.pluginCount >= kMaxPlugins) {
        writeLog("WARN", "PK", "Plugin table full (%u)", static_cast<unsigned>(kMaxPlugins));
        return false;
    }
    char unique[24];
    std::strncpy(unique, manifest.name, sizeof(unique) - 1);
    unique[sizeof(unique) - 1] = '\0';

    uint8_t suffix = 2;
    while (true) {
        bool clash = false;
        for (uint8_t i = 0; i < st.pluginCount; ++i) {
            if (std::strcmp(st.plugins[i].uniqueName, unique) == 0) { clash = true; break; }
        }
        if (!clash) break;
        std::snprintf(unique, sizeof(unique), "%.19s_%u", manifest.name, static_cast<unsigned>(suffix++));
    }

    PicoPlugin& rec = st.plugins[st.pluginCount++];
    rec.manifest = &manifest;
    std::strncpy(rec.uniqueName, unique, sizeof(rec.uniqueName) - 1);
    rec.uniqueName[sizeof(rec.uniqueName) - 1] = '\0';
    manifest.name = rec.uniqueName;
    return true;
}

/**
 * @brief Runs `onRegister` once per buffered manifest; boot-skips impossible `minLocalTier`.
 */
esp_err_t picoInitAll() {
    PicoState& st = state();
    esp_err_t overall = ESP_OK;

    for (uint8_t i = 0; i < st.rawCount; ++i) {
        PluginManifest* m = st.rawManifests[i];
        if (!m || !s_ops.registerPlugin(*m)) continue;
        const uint8_t idx = findPluginIdx(m);
        PluginContext ctx(m);
        const esp_err_t err = m->onRegister(ctx);

        if (idx < st.pluginCount) {
            PicoPlugin& rec = st.plugins[idx];
            if (static_cast<uint8_t>(localTier()) < static_cast<uint8_t>(rec.minLocalTier)) {
                writeLog("WARN", rec.uniqueName, "Boot-skip: requires local tier %u",
                         static_cast<unsigned>(rec.minLocalTier));
                for (uint8_t k = idx + 1; k < st.pluginCount; ++k) st.plugins[k - 1] = st.plugins[k];
                st.plugins[--st.pluginCount] = PicoPlugin{};
                continue;
            }
            if (err == ESP_OK) rec.registered = true;
            else if (overall == ESP_OK) overall = err;
        }
    }

    initExtensions();
    return overall;
}

/**
 * @brief Starts active extensions once, then plugins whose tier and `dependsOn(...)` pass.
 */
esp_err_t picoBeginAll() {
    PicoState& st = state();
    esp_err_t overall = ESP_OK;
    bool failed[kMaxPlugins] = {};
    bool progress = true;

    beginExtensions();

    while (progress) {
        progress = false;
        for (uint8_t i = 0; i < st.pluginCount; ++i) {
            PicoPlugin& rec = st.plugins[i];
            if (!rec.registered || rec.started || failed[i]) continue;
            if (static_cast<uint8_t>(effectiveTier()) < static_cast<uint8_t>(rec.minReachableTier)) continue;

            const char* miss = findMissingDep(rec);
            if (miss != nullptr) { rec.missingDep = miss; continue; }
            rec.missingDep = nullptr;

            PluginContext ctx(rec.manifest);
            const esp_err_t err = rec.manifest->begin(ctx);
            if (err == ESP_OK) {
                rec.started = true;
                st.capsDirty = true;
                progress = true;
            } else {
                failed[i] = true;
                if (overall == ESP_OK) overall = err;
            }
        }
    }
    return overall;
}

/**
 * @brief Stops dependants before providers, then runs extension `onEnd` in reverse order.
 */
esp_err_t picoEndAll() {
    PicoState& st = state();
    esp_err_t overall = ESP_OK;
    bool progress = true;

    while (progress) {
        progress = false;
        for (uint8_t i = st.pluginCount; i > 0; --i) {
            PicoPlugin& rec = st.plugins[i - 1];
            if (!rec.started) continue;

            bool hasRunningDependant = false;
            for (uint8_t j = 0; j < st.pluginCount; ++j) {
                if (!st.plugins[j].started) continue;
                for (uint8_t d = 0; d < st.plugins[j].depCount; ++d) {
                    if (matchesDepName(rec.uniqueName, st.plugins[j].deps[d])) {
                        hasRunningDependant = true;
                        break;
                    }
                }
                if (hasRunningDependant) break;
            }
            if (hasRunningDependant) continue;

            PluginContext ctx(rec.manifest);
            const esp_err_t err = rec.manifest->end(ctx);
            if (err != ESP_OK) {
                writeLog("WARN", rec.uniqueName, "end() returned %d", static_cast<int>(err));
                if (overall == ESP_OK) overall = err;
            }
            rec.started = false;
            st.capsDirty = true;
            progress = true;
        }
    }

    endExtensions();
    return overall;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

void picoWriteLog(const char* level, const char* tag, const char* msg) {
    PicoState& st = state();
    const char* lvl = level ? level : "INFO";
    const char* tg  = tag ? tag : "PK";
    const char* txt = msg ? msg : "";

    if (st.logSinkCount == 0) {
        if (!st.bootLogsFlushed && st.bootLogCount < kBootLogSlots) {
            BootLogEntry& e = st.bootLogs[st.bootLogCount++];
            std::strncpy(e.level, lvl, sizeof(e.level) - 1);
            std::strncpy(e.tag, tg, sizeof(e.tag) - 1);
            std::strncpy(e.msg, txt, sizeof(e.msg) - 1);
        }
        return;
    }
    for (uint8_t i = 0; i < st.logSinkCount; ++i) {
        if (st.logSinks[i]) st.logSinks[i](lvl, tg, txt);
    }
}

bool picoSubscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t tag, uint8_t ownerIdx) {
    const EventId id = findEventId(eventName);
    if (id == kInvalidEvent || !handler) return false;
    PicoState& st = state();
    if (st.subCount >= kMaxEventSubs) {
        writeLog("WARN", "PK", "Subscriber table full (%u)", static_cast<unsigned>(kMaxEventSubs));
        return false;
    }
    st.subs[st.subCount++] = PicoSub{id, handler, tag, ownerIdx};
    return true;
}

bool picoSubscribeAllEvents(EventHandlerFn handler, uint16_t tag, uint8_t ownerIdx) {
    if (!handler) return false;
    PicoState& st = state();
    if (st.subCount >= kMaxEventSubs) {
        writeLog("WARN", "PK", "Subscriber table full (%u)", static_cast<unsigned>(kMaxEventSubs));
        return false;
    }
    st.subs[st.subCount++] = PicoSub{kInvalidEvent, handler, tag, ownerIdx};
    return true;
}

bool picoPostEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if (id == kInvalidEvent) return false;
    PicoState& st = state();
    const Event evt{id, durationMs, param, sourceTag};
    if (!checkEventPolicies(evt)) return false;

    for (uint8_t i = 0; i < st.subCount; ++i) {
        const PicoSub& sub = st.subs[i];
        if (!sub.handler || !isOwnerActive(sub.ownerIdx)) continue;
        if (sourceTag != 0 && sub.subscriberTag == sourceTag) continue;
        if (sub.eventId == kInvalidEvent || sub.eventId == id) sub.handler(evt);
    }
    notifyEventExtensions(evt);
    return true;
}

bool picoPostEventByName(const char* eventName, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    const EventId id = findEventId(eventName);
    if (id == kInvalidEvent) return false;
    state().lastEvtName = eventName;
    return postEvent(id, durationMs, param, sourceTag);
}

/** @brief Honest Pico default: ISR queueing requires Lite (`G15`). */
bool IRAM_ATTR picoPostEventFromISR(EventId, uint32_t, uintptr_t, uint16_t) { return false; }

bool picoHasFunction(const char* name) {
    if (!name || name[0] == '\0') return false;
    PicoState& st = state();
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (st.hooks[i].fn && isOwnerActive(st.hooks[i].ownerIdx) &&
            std::strcmp(st.hooks[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

uintptr_t picoCallFunction(const char* name, uintptr_t a1, uintptr_t a2, uintptr_t fallback) {
    if (!name || name[0] == '\0') return fallback;
    PicoState& st = state();
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (st.hooks[i].fn && isOwnerActive(st.hooks[i].ownerIdx) &&
            std::strcmp(st.hooks[i].name, name) == 0) {
            return st.hooks[i].fn(a1, a2);
        }
    }
    return fallback;
}

void picoSyncCapabilities(CapabilitySinkFn sink) {
    if (!sink) return;
    PicoState& st = state();
    st.lastCapSink = sink;
    char line[72];
    std::snprintf(line, sizeof(line), "H|%s|%s|%d|%u",
                  st.deviceName, kernel.version.str, static_cast<int>(portNUM_PROCESSORS),
                  static_cast<unsigned>(effectiveTier()));
    sink(line);
    for (uint8_t i = 0; i < st.extCount; ++i) {
        if (st.exts[i].active && st.exts[i].ext && st.exts[i].ext->onSyncCaps) {
            st.exts[i].ext->onSyncCaps(sink);
        }
    }
}

/** @brief Core keeps `Q` and `C|`; GPIO opcodes live in `plugin_remote_gpio.cpp`. */
bool picoHandleRemoteLine(const char* line, CapabilitySinkFn sink) {
    if (!line || line[0] == '\0') return false;
    if (line[0] == 'Q' && line[1] == '\0') { syncCapabilities(sink); return true; }
    if (line[0] == 'C' && line[1] == '|') {
        char* endPtr = nullptr;
        const long arg1 = std::strtol(line + 2, &endPtr, 10);
        if (!endPtr || *endPtr != '|') return false;
        const long arg2 = std::strtol(endPtr + 1, nullptr, 10);
        callFunction("onCmd", static_cast<uintptr_t>(arg1), static_cast<uintptr_t>(arg2));
        return true;
    }
    return false;
}

} // namespace
} // namespace pk
namespace pk {
namespace {

bool ctxRequireLocalTier(PluginManifest* m, KernelTier tier) {
    const uint8_t idx = findPluginIdx(m);
    if (idx >= state().pluginCount) return false;
    const KernelTier norm = normalizeTier(tier);
    if (static_cast<uint8_t>(norm) > static_cast<uint8_t>(state().plugins[idx].minLocalTier)) {
        state().plugins[idx].minLocalTier = norm;
    }
    return true;
}

bool ctxRequireReachableTier(PluginManifest* m, KernelTier tier) {
    const uint8_t idx = findPluginIdx(m);
    if (idx >= state().pluginCount) return false;
    const KernelTier norm = normalizeTier(tier);
    if (static_cast<uint8_t>(norm) > static_cast<uint8_t>(state().plugins[idx].minReachableTier)) {
        state().plugins[idx].minReachableTier = norm;
    }
    return true;
}

bool ctxDependsOn(PluginManifest* m, const char* depName) {
    const uint8_t idx = findPluginIdx(m);
    if (idx >= state().pluginCount || !depName || depName[0] == '\0') return false;
    PicoPlugin& rec = state().plugins[idx];
    for (uint8_t i = 0; i < rec.depCount; ++i) {
        if (std::strcmp(rec.deps[i], depName) == 0) return true;
    }
    if (rec.depCount >= kMaxPluginDeps) return false;
    rec.deps[rec.depCount++] = depName;
    return true;
}

bool ctxExposeFunction(PluginManifest* m, const char* funcName, HookFn fn) {
    if (!funcName || funcName[0] == '\0' || !fn) return false;
    PicoState& st = state();
    const uint8_t owner = findPluginIdx(m);
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (std::strcmp(st.hooks[i].name, funcName) == 0) {
            st.hooks[i].fn = fn;
            st.hooks[i].ownerIdx = owner;
            return true;
        }
    }
    if (st.hookCount >= kMaxHooks) {
        writeLog("WARN", "PK", "Hook table full (%u)", static_cast<unsigned>(kMaxHooks));
        return false;
    }
    st.hooks[st.hookCount++] = PicoHook{funcName, fn, owner};
    return true;
}

bool ctxFalseSetting(PluginManifest*, const char*, const char*, const char*,
                     SettingType, void*, const String&, float, float, bool) { return false; }
bool ctxFalseTelemetry(PluginManifest*, const char*, const char*, const char*,
                       TelemetryFn, TelemetryWarnFn) { return false; }
bool ctxClaimPin(PluginManifest*, int16_t gpio, const char*, bool) { return isValidGpio(gpio, false); }
void ctxNoopPin(PluginManifest*, int16_t) {}
void ctxNoopAllPins(PluginManifest*) {}
bool ctxAttachIsr(PluginManifest*, int16_t gpio, int mode, PinIsrFn fn, void* arg, const char*) {
    if (!isValidGpio(gpio, false) || !fn) return false;
    attachInterruptArg(static_cast<uint8_t>(gpio), fn, arg, mode);
    return true;
}
void ctxDetachIsr(PluginManifest*, int16_t gpio) {
    if (isValidGpio(gpio, false)) detachInterrupt(static_cast<uint8_t>(gpio));
}
bool ctxFalseTaskStack(const char*, BaseType_t, TaskHandle_t) { return false; }

size_t picoPluginCount() { return state().pluginCount; }
bool picoPluginInfo(size_t idx, PluginInfo& out) {
    PicoState& st = state();
    if (idx >= st.pluginCount) return false;
    const PicoPlugin& rec = st.plugins[idx];
    std::strncpy(out.name, rec.uniqueName, sizeof(out.name) - 1);
    out.name[sizeof(out.name) - 1] = '\0';
    out.version          = rec.manifest->version;
    out.minLocalTier     = rec.minLocalTier;
    out.minReachableTier = rec.minReachableTier;
    out.registered       = rec.registered;
    out.started          = rec.started;
    out.missingDep       = (rec.missingDep != nullptr);
    out.missingDepName   = rec.missingDep;
    return true;
}

void initBaseTables() {
    s_ops.registerPlugin          = &picoRegisterPlugin;
    s_ops.initAllPlugins          = &picoInitAll;
    s_ops.beginAllPlugins         = &picoBeginAll;
    s_ops.endAllPlugins           = &picoEndAll;
    s_ops.writeLog                = &picoWriteLog;
    s_ops.getPluginCount          = &picoPluginCount;
    s_ops.getPluginInfo           = &picoPluginInfo;
    s_ops.setPluginEnabled        = [](const char*, bool) { return false; };
    s_ops.registerEventEmitter    = [](const char* n, bool) { return hashEventName(n); };
    s_ops.subscribeEvent          = &picoSubscribeEvent;
    s_ops.subscribeAllEvents      = &picoSubscribeAllEvents;
    s_ops.findEventId             = &hashEventName;
    s_ops.getEventName            = [](EventId) { return state().lastEvtName; };
    s_ops.getEventCount           = []() -> size_t { return 0; };
    s_ops.getEventNameByIndex     = [](size_t) { return "UNKNOWN"; };
    s_ops.isEventRemoteOnly       = [](EventId) { return false; };
    s_ops.postEvent               = &picoPostEvent;
    s_ops.postEventByName         = &picoPostEventByName;
    s_ops.postEventFromISR        = &picoPostEventFromISR;
    s_ops.hasFunction             = &picoHasFunction;
    s_ops.callFunction            = &picoCallFunction;
    s_ops.getSettingCount         = []() -> size_t { return 0; };
    s_ops.getSetting              = [](size_t, SettingDescriptor&) { return false; };
    s_ops.setSettingFromString    = [](const char*, const String&) { return false; };
    s_ops.resetAllSettings        = []() {};
    s_ops.getTelemetryCount       = []() -> size_t { return 0; };
    s_ops.getTelemetry            = [](size_t, TelemetryDescriptor&) { return false; };
    s_ops.updateTelemetry         = [](const char*, const String&, bool) { return false; };
    s_ops.lockBusPin              = [](int16_t, TickType_t) { return true; };
    s_ops.unlockBusPin            = [](int16_t) {};
    s_ops.getTaskStackCount       = []() -> size_t { return 0; };
    s_ops.getTaskStackInfo        = [](size_t, TaskStackInfo&) { return false; };
    s_ops.syncCapabilities        = &picoSyncCapabilities;
    s_ops.handleRemoteLine        = &picoHandleRemoteLine;
    s_ops.registerRemoteSetting   = [](const ChildId&, const char*, const char*, const char*,
                                       SettingType, const String&, float, float, bool) { return false; };
    s_ops.ackRemoteSetting        = [](const char*) { return false; };
    s_ops.registerRemoteTelemetry = [](const ChildId&, const char*, const char*, const char*) { return false; };
    s_ops.touchRemoteChild        = [](const ChildId&) { return false; };
    s_ops.isChildOnline           = [](const ChildId&, uint32_t) { return false; };
    s_ops.markChildStale          = [](const ChildId&) { return false; };
    s_ops.pruneRemoteChild        = [](const ChildId&) { return false; };
    s_ops.forgetRemoteChild       = [](const ChildId&) { return false; };
    s_ops.getFleetSummary         = [](uint32_t) { return FleetSummary{}; };

    s_ctxOps.requireLocalTier     = &ctxRequireLocalTier;
    s_ctxOps.requireReachableTier = &ctxRequireReachableTier;
    s_ctxOps.dependsOn            = &ctxDependsOn;
    s_ctxOps.exposeFunction       = &ctxExposeFunction;
    s_ctxOps.exposeSetting        = &ctxFalseSetting;
    s_ctxOps.exposeTelemetry      = &ctxFalseTelemetry;
    s_ctxOps.claimPin             = &ctxClaimPin;
    s_ctxOps.releasePin           = &ctxNoopPin;
    s_ctxOps.releaseAllPins       = &ctxNoopAllPins;
    s_ctxOps.attachPinISR         = &ctxAttachIsr;
    s_ctxOps.detachPinISR         = &ctxDetachIsr;
    s_ctxOps.registerTaskStack    = &ctxFalseTaskStack;
}

} // namespace
} // namespace pk
namespace pk {

bool PluginContext::requireLocalTier(KernelTier tier)     { ensureTables(); return s_ctxOps.requireLocalTier(m_manifest, tier); }
bool PluginContext::requireReachableTier(KernelTier tier) { ensureTables(); return s_ctxOps.requireReachableTier(m_manifest, tier); }
bool PluginContext::dependsOn(const char* pluginName)     { ensureTables(); return s_ctxOps.dependsOn(m_manifest, pluginName); }
EventId PluginContext::registerEventEmitter(const char* n, bool r) { ensureTables(); return s_ops.registerEventEmitter(n, r); }
bool PluginContext::subscribeEvent(const char* n, EventHandlerFn h, uint16_t t) { ensureTables(); return s_ops.subscribeEvent(n, h, t, findPluginIdx(m_manifest)); }
bool PluginContext::subscribeAllEvents(EventHandlerFn h, uint16_t t)            { ensureTables(); return s_ops.subscribeAllEvents(h, t, findPluginIdx(m_manifest)); }
bool PluginContext::exposeFunction(const char* n, HookFn fn)                    { ensureTables(); return s_ctxOps.exposeFunction(m_manifest, n, fn); }
bool PluginContext::exposeSetting(const char* g, const char* l, const char* k, SettingType ty, void* p, const String& d, float mn, float mx, bool az) {
    ensureTables(); return s_ctxOps.exposeSetting(m_manifest, g, l, k, ty, p, d, mn, mx, az);
}
bool PluginContext::exposeTelemetry(const char* s, const char* k, const char* l, TelemetryFn g, TelemetryWarnFn w) {
    ensureTables(); return s_ctxOps.exposeTelemetry(m_manifest, s, k, l, g, w);
}
bool PluginContext::claimPin(int16_t g, const char* p, bool sb) { ensureTables(); return s_ctxOps.claimPin(m_manifest, g, p, sb); }
void PluginContext::releasePin(int16_t g)                       { ensureTables(); s_ctxOps.releasePin(m_manifest, g); }
void PluginContext::releaseAllPins()                            { ensureTables(); s_ctxOps.releaseAllPins(m_manifest); }
bool PluginContext::lockPin(int16_t g, TickType_t to)           { return lockBusPin(g, to); }
void PluginContext::unlockPin(int16_t g)                        { unlockBusPin(g); }
bool PluginContext::attachPinISR(int16_t g, int m, PinIsrFn fn, void* a, const char* p) { ensureTables(); return s_ctxOps.attachPinISR(m_manifest, g, m, fn, a, p); }
void PluginContext::detachPinISR(int16_t g)                     { ensureTables(); s_ctxOps.detachPinISR(m_manifest, g); }
bool PluginContext::registerTaskStack(const char* n, BaseType_t c, TaskHandle_t h)      { ensureTables(); return s_ctxOps.registerTaskStack(n, c, h); }

bool PluginContext::registerLogSink(LogSinkFn sink) {
    if (!sink) return false;
    PicoState& st = state();
    if (st.logSinkCount >= kMaxLogSinks) {
        writeLog("WARN", "PK", "Log sink table full (%u)", static_cast<unsigned>(kMaxLogSinks));
        return false;
    }
    st.logSinks[st.logSinkCount++] = sink;
    if (!st.bootLogsFlushed) {
        st.bootLogsFlushed = true;
        for (uint8_t i = 0; i < st.bootLogCount; ++i) {
            sink(st.bootLogs[i].level, st.bootLogs[i].tag, st.bootLogs[i].msg);
        }
        st.bootLogCount = 0;
    }
    return true;
}

bool PluginContext::spawnTask(TaskFunction_t fn, uint32_t stack, UBaseType_t prio,
                              TaskHandle_t* out, void* arg, BaseType_t core) {
    if (!fn) return false;
    const BaseType_t target = (core == tskNO_AFFINITY) ? resolveCore(1) : resolveCore(core);
    const char* name = (m_manifest && m_manifest->name) ? m_manifest->name : "pk_task";
    TaskHandle_t h = nullptr;
    const BaseType_t rc = xTaskCreatePinnedToCore(fn, name, stack, arg, prio, &h, target);
    if (out) *out = (rc == pdPASS) ? h : nullptr;
    if (rc == pdPASS && h) registerTaskStack(name, target, h);
    return rc == pdPASS;
}

KernelTimer PluginContext::everyMs(uint32_t ms, TimerFn cb, void* arg) {
    if (!cb || ms == 0) return nullptr;
    esp_timer_create_args_t a = {};
    a.callback = cb; a.arg = arg;
    a.name = (m_manifest && m_manifest->name) ? m_manifest->name : "pk_tmr";
    KernelTimer t = nullptr;
    if (esp_timer_create(&a, &t) != ESP_OK) return nullptr;
    if (esp_timer_start_periodic(t, static_cast<uint64_t>(ms) * 1000ULL) != ESP_OK) { esp_timer_delete(t); return nullptr; }
    return t;
}

KernelTimer PluginContext::onceMs(uint32_t ms, TimerFn cb, void* arg) {
    if (!cb) return nullptr;
    esp_timer_create_args_t a = {};
    a.callback = cb; a.arg = arg;
    a.name = (m_manifest && m_manifest->name) ? m_manifest->name : "pk_once";
    KernelTimer t = nullptr;
    if (esp_timer_create(&a, &t) != ESP_OK) return nullptr;
    if (esp_timer_start_once(t, static_cast<uint64_t>(ms) * 1000ULL) != ESP_OK) { esp_timer_delete(t); return nullptr; }
    return t;
}

void PluginContext::cancelTimer(KernelTimer& timer) {
    if (timer) { esp_timer_stop(timer); esp_timer_delete(timer); timer = nullptr; }
}

KernelTier localTier()     { return state().localTier; }
KernelTier networkTier()   { return state().networkTier; }
KernelTier effectiveTier() {
    const uint8_t l = static_cast<uint8_t>(state().localTier);
    const uint8_t n = static_cast<uint8_t>(state().networkTier);
    return static_cast<KernelTier>((n > l) ? n : l);
}

void reportNetworkTier(KernelTier tier) {
    const uint8_t raw = static_cast<uint8_t>(tier);
    const KernelTier next = (raw == 0) ? static_cast<KernelTier>(0) : normalizeTier(tier);
    if (state().networkTier != next) {
        state().networkTier = next;
        state().tierDirty = true;
    }
}

bool hasLocalSettings()  { return static_cast<uint8_t>(localTier()) >= static_cast<uint8_t>(KernelTier::EDGE); }
bool hasLocalTelemetry() { return static_cast<uint8_t>(localTier()) >= static_cast<uint8_t>(KernelTier::EDGE); }
bool hasAsyncEvents()    { return static_cast<uint8_t>(localTier()) >= static_cast<uint8_t>(KernelTier::LITE); }
bool canRelayUpstream()  { return state().upstreamRelay != nullptr; }

void setUpstreamRelay(RelayOutFn fn) { state().upstreamRelay = fn; }
RelayStatus relayToUpstream(uint8_t fromLink, const char* line, uint8_t hopsLeft) {
    if (!line || line[0] == '\0') return RelayStatus::REJECTED;
    if (hopsLeft == 0) return RelayStatus::HOP_LIMIT;
    if (!state().upstreamRelay) return RelayStatus::NO_UPSTREAM;
    return state().upstreamRelay(RelayFrame{fromLink, static_cast<uint8_t>(hopsLeft - 1), line});
}

bool makeChildId(const char* transportTag, const char* localAddr, ChildId& out) {
    out = ChildId{};
    if (!transportTag || !localAddr || !transportTag[0] || !localAddr[0]) return false;
    auto bad = [](const char* s) {
        for (const char* p = s; *p; ++p) {
            if (*p == '.' || *p == '|' || *p <= ' ') return true;
        }
        return false;
    };
    if (bad(transportTag) || bad(localAddr)) return false;
    const int n = std::snprintf(out.prefix, sizeof(out.prefix), "%s_%s", transportTag, localAddr);
    return (n > 0) && (static_cast<size_t>(n) < sizeof(out.prefix));
}

bool formatChildKey(const ChildId& child, const char* localKey, char* out, size_t outLen) {
    if (!child.valid() || !localKey || !localKey[0] || !out || outLen == 0) return false;
    const int n = std::snprintf(out, outLen, "%s.%s", child.prefix, localKey);
    return (n > 0) && (static_cast<size_t>(n) < outLen);
}

bool matchChildKey(const ChildId& child, const char* fullKey) {
    if (!child.valid() || !fullKey) return false;
    const size_t len = std::strlen(child.prefix);
    return std::strncmp(fullKey, child.prefix, len) == 0 && fullKey[len] == '.';
}

bool isLocalHubOwner(const ChildId& child, const HubPeer* sortedHubs, size_t hubCount, const char* localHubId) {
    if (!child.valid() || !sortedHubs || hubCount == 0 || !localHubId || !localHubId[0]) return false;
    const size_t ownerIdx = static_cast<size_t>(hashEventName(child.prefix)) % hubCount;
    return std::strcmp(sortedHubs[ownerIdx].id, localHubId) == 0;
}

} // namespace pk
namespace pk {

bool registerPlugin(PluginManifest& manifest) {
    if (!manifest.name || !manifest.name[0] || !manifest.onRegister || !manifest.begin || !manifest.end) return false;
    PicoState& st = state();
    if (st.rawCount >= kMaxPlugins) {
        writeLog("WARN", "PK", "Plugin table full (%u)", static_cast<unsigned>(kMaxPlugins));
        return false;
    }
    st.rawManifests[st.rawCount++] = &manifest;
    return true;
}

esp_err_t initAllPlugins()  { resolveExtensionsOnce(); return s_ops.initAllPlugins(); }
esp_err_t beginAllPlugins() { ensureTables(); return s_ops.beginAllPlugins(); }
esp_err_t endAllPlugins()   { ensureTables(); return s_ops.endAllPlugins(); }

void writeLog(const char* level, const char* tag, const char* fmt, ...) {
    if (!fmt) return;
    ensureTables();
    char msg[kLogLineLen];
    va_list args; va_start(args, fmt); std::vsnprintf(msg, sizeof(msg), fmt, args); va_end(args);
    s_ops.writeLog(level, tag, msg);
}

const char* getCoreName()   { return state().coreName; }
const char* getDeviceName() { return state().deviceName; }
bool setDeviceName(const char* newName) {
    if (!newName || newName[0] == '\0') return false;
    std::strncpy(state().deviceName, newName, sizeof(state().deviceName) - 1);
    state().deviceName[sizeof(state().deviceName) - 1] = '\0';
    return true;
}

size_t getPluginCount()                         { ensureTables(); return s_ops.getPluginCount(); }
bool getPluginInfo(size_t i, PluginInfo& o)     { ensureTables(); return s_ops.getPluginInfo(i, o); }
bool setPluginEnabled(const char* n, bool en)   { ensureTables(); return s_ops.setPluginEnabled(n, en); }
EventId findEventId(const char* n)              { ensureTables(); return s_ops.findEventId(n); }
const char* getEventName(EventId id)            { ensureTables(); return s_ops.getEventName(id); }
size_t getEventCount()                          { ensureTables(); return s_ops.getEventCount(); }
const char* getEventNameByIndex(size_t i)       { ensureTables(); return s_ops.getEventNameByIndex(i); }
bool isEventRemoteOnly(EventId id)              { ensureTables(); return s_ops.isEventRemoteOnly(id); }
bool postEvent(EventId id, uint32_t d, uintptr_t p, uint16_t t)          { ensureTables(); return s_ops.postEvent(id, d, p, t); }
bool postEventByName(const char* n, uint32_t d, uintptr_t p, uint16_t t) { ensureTables(); return s_ops.postEventByName(n, d, p, t); }
bool IRAM_ATTR postEventFromISR(EventId id, uint32_t d, uintptr_t p, uint16_t t) {
    return (s_tablesReady && s_ops.postEventFromISR) ? s_ops.postEventFromISR(id, d, p, t) : false;
}
bool hasFunction(const char* n)                 { ensureTables(); return s_ops.hasFunction(n); }
uintptr_t callFunction(const char* n, uintptr_t a1, uintptr_t a2, uintptr_t fb) { ensureTables(); return s_ops.callFunction(n, a1, a2, fb); }
uintptr_t callFormattedFunction(const char* n, const char* fmt, ...) {
    if (!n || !fmt || !hasFunction(n)) return 0;
    char buf[kLogLineLen];
    va_list args; va_start(args, fmt); std::vsnprintf(buf, sizeof(buf), fmt, args); va_end(args);
    return callFunction(n, reinterpret_cast<uintptr_t>(buf));
}

size_t getSettingCount()                        { ensureTables(); return s_ops.getSettingCount(); }
bool getSetting(size_t i, SettingDescriptor& o) { ensureTables(); return s_ops.getSetting(i, o); }
bool setSettingFromString(const char* k, const String& v) { ensureTables(); return s_ops.setSettingFromString(k, v); }
void resetAllSettings()                         { ensureTables(); s_ops.resetAllSettings(); }
String getSettingValueString(const SettingDescriptor& d) {
    if (d.varPtr) {
        switch (d.type) {
            case SettingType::BOOL:    return (*static_cast<const bool*>(d.varPtr)) ? "1" : "0";
            case SettingType::U8:      return String(*static_cast<const uint8_t*>(d.varPtr));
            case SettingType::U16:     return String(*static_cast<const uint16_t*>(d.varPtr));
            case SettingType::U32:     return String(*static_cast<const uint32_t*>(d.varPtr));
            case SettingType::FLOAT:
            case SettingType::SECONDS: return String(*static_cast<const float*>(d.varPtr), 3);
            case SettingType::STRING:  return *static_cast<const String*>(d.varPtr);
        }
    }
    return d.shadowVal[0] ? String(d.shadowVal) : String(d.defVal);
}
bool getSettingBool(const char* k, bool fb) {
    SettingDescriptor d;
    for (size_t i = 0, n = getSettingCount(); i < n; ++i) {
        if (getSetting(i, d) && std::strcmp(d.fullKey, k) == 0) {
            String v = getSettingValueString(d); v.trim(); v.toLowerCase();
            return (v == "1" || v == "true" || v == "on" || v == "yes");
        }
    }
    return fb;
}
float getSettingFloat(const char* k, float fb) {
    SettingDescriptor d;
    for (size_t i = 0, n = getSettingCount(); i < n; ++i) {
        if (getSetting(i, d) && std::strcmp(d.fullKey, k) == 0) return getSettingValueString(d).toFloat();
    }
    return fb;
}
uint8_t getSettingU8(const char* k, uint8_t fb) {
    SettingDescriptor d;
    for (size_t i = 0, n = getSettingCount(); i < n; ++i) {
        if (getSetting(i, d) && std::strcmp(d.fullKey, k) == 0) return static_cast<uint8_t>(getSettingValueString(d).toInt());
    }
    return fb;
}
String getSettingString(const char* k, const String& fb) {
    SettingDescriptor d;
    for (size_t i = 0, n = getSettingCount(); i < n; ++i) {
        if (getSetting(i, d) && std::strcmp(d.fullKey, k) == 0) return getSettingValueString(d);
    }
    return fb;
}

size_t getTelemetryCount()                          { ensureTables(); return s_ops.getTelemetryCount(); }
bool getTelemetry(size_t i, TelemetryDescriptor& o) { ensureTables(); return s_ops.getTelemetry(i, o); }
bool updateTelemetry(const char* k, const String& v, bool w) { ensureTables(); return s_ops.updateTelemetry(k, v, w); }
bool lockBusPin(int16_t g, TickType_t to)           { ensureTables(); return s_ops.lockBusPin(g, to); }
void unlockBusPin(int16_t g)                        { ensureTables(); s_ops.unlockBusPin(g); }
size_t getTaskStackCount()                          { ensureTables(); return s_ops.getTaskStackCount(); }
bool getTaskStackInfo(size_t i, TaskStackInfo& o)   { ensureTables(); return s_ops.getTaskStackInfo(i, o); }
void syncCapabilities(CapabilitySinkFn s)           { ensureTables(); s_ops.syncCapabilities(s); }
bool handleRemoteLine(const char* l, CapabilitySinkFn s) { ensureTables(); return s_ops.handleRemoteLine(l, s); }

bool registerRemoteSetting(const ChildId& c, const char* g, const char* l, const char* k,
                           SettingType t, const String& v, float mn, float mx, bool az) {
    ensureTables();
    return s_ops.registerRemoteSetting(c, g, l, k, t, v, mn, mx, az);
}
bool ackRemoteSetting(const char* k)             { ensureTables(); return s_ops.ackRemoteSetting(k); }
bool registerRemoteTelemetry(const ChildId& c, const char* s, const char* k, const char* l) {
    ensureTables();
    return s_ops.registerRemoteTelemetry(c, s, k, l);
}
bool touchRemoteChild(const ChildId& c)          { ensureTables(); return s_ops.touchRemoteChild(c); }
bool isChildOnline(const ChildId& c, uint32_t ms){ ensureTables(); return s_ops.isChildOnline(c, ms); }
bool markChildStale(const ChildId& c)            { ensureTables(); return s_ops.markChildStale(c); }
bool pruneRemoteChild(const ChildId& c)          { ensureTables(); return s_ops.pruneRemoteChild(c); }
bool forgetRemoteChild(const ChildId& c)         { ensureTables(); return s_ops.forgetRemoteChild(c); }
FleetSummary getFleetSummary(uint32_t lowBytes)  { ensureTables(); return s_ops.getFleetSummary(lowBytes); }

esp_err_t PluginKernel::start() const {
    const esp_err_t err  = initAllPlugins();
    const esp_err_t bErr = beginAllPlugins();
    return (err != ESP_OK) ? err : bErr;
}

esp_err_t PluginKernel::stop() const { return endAllPlugins(); }

/**
 * @brief Drains `tierDirty` (wake/stop `minReachableTier` plugins) and emits one `syncCapabilities`.
 */
void PluginKernel::reconcile() const {
    PicoState& st = state();
    if (st.tierDirty) {
        st.tierDirty = false;
        bool stopMore = true;
        while (stopMore) {
            stopMore = false;
            for (uint8_t i = st.pluginCount; i > 0; --i) {
                PicoPlugin& rec = st.plugins[i - 1];
                if (!rec.started) continue;
                const bool tierLost = static_cast<uint8_t>(effectiveTier()) < static_cast<uint8_t>(rec.minReachableTier);
                const bool depLost  = (findMissingDep(rec) != nullptr);
                if (!tierLost && !depLost) continue;
                PluginContext ctx(rec.manifest);
                rec.manifest->end(ctx);
                ctx.releaseAllPins();
                rec.started = false;
                st.capsDirty = true;
                stopMore = true;
            }
        }
        beginAllPlugins();
    }
    if (st.capsDirty) {
        st.capsDirty = false;
        if (st.lastCapSink) syncCapabilities(st.lastCapSink);
    }
}

} // namespace pk

pk::PluginKernel kernel;
