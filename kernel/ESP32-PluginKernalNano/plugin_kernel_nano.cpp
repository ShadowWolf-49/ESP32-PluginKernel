/**
 * @file plugin_kernel_nano.cpp
 * @brief Ultra-Minimal Hardware Proxy & Multi-Subscriber Kernel Implementation (< 350 Bytes Static SRAM).
 *
 * Strict superset of `ESP32-PluginKernelPico`:
 * - Zero-SRAM FNV-1a 16-bit event hashing (`hashEventName`).
 * - 4 synchronous event subscriber slots (`kMaxNanoSubs`) with `sourceTag` anti-echo filtering.
 * - 8 function hooks (`kMaxNanoHooks`), 2 log sinks (`kMaxNanoLogSinks`), duplicate plugin name
 *   auto-numbering (`name_2`, `name_3`), compact opcodes (`H|P|W|A|R|D|C|`), and `E|` / `F|` reports.
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace pk {
namespace {

/**
 * @brief Compact function hook slot referencing Flash strings directly.
 */
struct NanoHook {
    const char* name = nullptr; ///< Flash pointer to unprefixed hook name
    HookFn      fn   = nullptr; ///< Callback function pointer
};

/**
 * @brief Compact synchronous event subscription slot with anti-echo `subscriberTag`.
 */
struct NanoSub {
    EventId        eventId       = kInvalidEvent; ///< Target FNV-1a hashed event ID (`kInvalidEvent` = wildcard)
    EventHandlerFn handler       = nullptr;       ///< Synchronous callback pointer
    uint16_t       subscriberTag = 0;             ///< Non-zero origin tag to suppress echo
};

/**
 * @brief Complete static SRAM state of the Nano kernel (< 350 bytes total).
 */
struct NanoState {
    String                deviceName                       = kDefaultDeviceName; ///< Editable node name
    char                  deviceNameBuf[kMaxDeviceNameLen] = {};                 ///< C-string return buffer
    const PluginManifest* plugins[kMaxNanoPlugins]         = {};                 ///< Static plugin pointer table
    char                  namePool[kMaxNanoPlugins][20]    = {};                 ///< Static pool for auto-numbered names
    uint8_t               pluginCount                      = 0;                  ///< Registered plugin count
    NanoSub               subs[kMaxNanoSubs]               = {};                 ///< Multi-slot sync event subscribers
    uint8_t               subCount                         = 0;                  ///< Subscriber count
    const char*           lastEvtName                      = "NANO_EVT";         ///< Last posted event name pointer
    NanoHook              hooks[kMaxNanoHooks]             = {};                 ///< Exposed hook table
    uint8_t               hookCount                        = 0;                  ///< Hook count
    LogSinkFn             logSinks[kMaxNanoLogSinks]       = {};                 ///< Attached log sinks
    uint8_t               logSinkCount                     = 0;                  ///< Log sink count
};

/**
 * @brief Returns the singleton static Nano kernel state instance.
 * @return Reference to `NanoState`.
 */
NanoState& state() {
    static NanoState s;
    return s;
}

/**
 * @brief Computes a deterministic 16-bit FNV-1a hash as a zero-SRAM `EventId`.
 * @param str Null-terminated event name string.
 * @return Non-sentinel `EventId` (`kInvalidEvent` if `str` is null or empty).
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

} // namespace

// ============================================================================
// PluginContext Implementation
// ============================================================================

/**
 * @brief Computes and returns the deterministic 16-bit FNV-1a `EventId` for `eventName`.
 * @param eventName Uppercase event name string.
 * @return Non-sentinel `EventId` or `kInvalidEvent`.
 */
EventId PluginContext::registerEventEmitter(const char* eventName, bool) {
    return hashEventName(eventName);
}

/**
 * @brief Subscribes a synchronous handler for a specific hashed `eventName` with optional anti-echo tag.
 * @param eventName Target event name string.
 * @param handler Callback invoked synchronously when `eventName` is posted.
 * @param subscriberTag Optional non-zero origin tag used to suppress echo back to sender.
 * @return True if bound; false if invalid or table full.
 */
bool PluginContext::subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag) {
    if (!eventName || !handler) return false;
    NanoState& st = state();
    if (st.subCount >= kMaxNanoSubs) return false;
    const EventId id = hashEventName(eventName);
    if (id == kInvalidEvent) return false;
    st.subs[st.subCount++] = NanoSub{id, handler, subscriberTag};
    return true;
}

/**
 * @brief Subscribes a wildcard synchronous handler for all posted events with optional anti-echo tag.
 * @param handler Callback invoked synchronously for every posted event.
 * @param subscriberTag Optional non-zero origin tag used to suppress echo back to sender.
 * @return True if bound; false if invalid or table full.
 */
bool PluginContext::subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag) {
    if (!handler) return false;
    NanoState& st = state();
    if (st.subCount >= kMaxNanoSubs) return false;
    st.subs[st.subCount++] = NanoSub{kInvalidEvent, handler, subscriberTag};
    return true;
}

/**
 * @brief Registers a log sink callback on Nano (up to `kMaxNanoLogSinks` sinks).
 * @param sink Callback receiving `(level, tag, msg)`.
 * @return True if registered successfully.
 */
bool PluginContext::registerLogSink(LogSinkFn sink) {
    if (!sink) return false;
    NanoState& st = state();
    if (st.logSinkCount >= kMaxNanoLogSinks) return false;
    st.logSinks[st.logSinkCount++] = sink;
    return true;
}

/**
 * @brief Exposes a named function hook in Nano's compact hook table.
 * @param funcName Local unprefixed function name.
 * @param fn Callback function pointer.
 * @return True if registered or updated successfully.
 */
bool PluginContext::exposeFunction(const char* funcName, HookFn fn) {
    if (!funcName || funcName[0] == '\0' || !fn) return false;
    NanoState& st = state();
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (std::strcmp(st.hooks[i].name, funcName) == 0) {
            st.hooks[i].fn = fn;
            return true;
        }
    }
    if (st.hookCount >= kMaxNanoHooks) return false;
    st.hooks[st.hookCount++] = NanoHook{funcName, fn};
    return true;
}

// ============================================================================
// Auto-Numbering Plugin Registration
// ============================================================================

/**
 * @brief Registers a `PluginManifest` in Nano's compact table, auto-suffixing duplicate names (`name_2`, `name_3`).
 * @param manifest Static manifest constructed by `DEFINE_PLUGIN(...)`.
 * @return True if registered successfully.
 */
bool registerPlugin(PluginManifest& manifest) {
    if (!manifest.name || manifest.name[0] == '\0' || !manifest.onRegister || !manifest.begin || !manifest.end) {
        return false;
    }
    NanoState& st = state();
    if (st.pluginCount >= kMaxNanoPlugins) return false;

    char uniqueName[20];
    std::strncpy(uniqueName, manifest.name, sizeof(uniqueName) - 1);
    uniqueName[sizeof(uniqueName) - 1] = '\0';

    uint8_t suffix = 2;
    while (true) {
        bool exists = false;
        for (uint8_t i = 0; i < st.pluginCount; ++i) {
            if (std::strcmp(st.plugins[i]->name, uniqueName) == 0) { exists = true; break; }
        }
        if (!exists) break;
        std::snprintf(uniqueName, sizeof(uniqueName), "%.15s_%u", manifest.name, static_cast<unsigned>(suffix++));
    }

    std::strncpy(st.namePool[st.pluginCount], uniqueName, sizeof(st.namePool[0]) - 1);
    st.namePool[st.pluginCount][sizeof(st.namePool[0]) - 1] = '\0';
    manifest.name = st.namePool[st.pluginCount];
    st.plugins[st.pluginCount++] = &manifest;
    return true;
}
// ============================================================================
// Lifecycle, Logging, Inventory, Multi-Slot Anti-Echo Events & Hooks
// ============================================================================

/**
 * @brief Runs Phase 1 (`onRegister`) across all registered plugins.
 * @return `ESP_OK` if all plugins registered cleanly, or first error code.
 */
esp_err_t initAllPlugins() {
    NanoState& st = state();
    esp_err_t overall = ESP_OK;
    for (uint8_t i = 0; i < st.pluginCount; ++i) {
        PluginContext ctx(i);
        const esp_err_t err = st.plugins[i]->onRegister(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Runs Phase 2 (`onBegin`) across all registered plugins.
 * @return `ESP_OK` if all plugins started cleanly, or first error code.
 */
esp_err_t beginAllPlugins() {
    NanoState& st = state();
    esp_err_t overall = ESP_OK;
    for (uint8_t i = 0; i < st.pluginCount; ++i) {
        PluginContext ctx(i);
        const esp_err_t err = st.plugins[i]->begin(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Runs Phase 3 (`onEnd`) in reverse registration order.
 * @return `ESP_OK` if all plugins stopped cleanly, or first error code.
 */
esp_err_t endAllPlugins() {
    NanoState& st = state();
    esp_err_t overall = ESP_OK;
    for (uint8_t i = st.pluginCount; i > 0; --i) {
        const uint8_t idx = i - 1;
        PluginContext ctx(idx);
        const esp_err_t err = st.plugins[idx]->end(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Formats a log line onto the stack and forwards it to all registered log sinks.
 * @param level Severity tag (e.g., `"INFO"`, `"WARN"`, `"ERR"`).
 * @param tag Source module tag.
 * @param fmt `printf`-style format string.
 */
void writeLog(const char* level, const char* tag, const char* fmt, ...) {
    NanoState& st = state();
    if (!fmt || st.logSinkCount == 0) return;
    char msg[kLogLineLen];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    const char* lvlStr = level ? level : "INFO";
    const char* tagStr = tag ? tag : "NANO";
    for (uint8_t i = 0; i < st.logSinkCount; ++i) {
        if (st.logSinks[i] != nullptr) st.logSinks[i](lvlStr, tagStr, msg);
    }
}

/**
 * @brief Returns the active friendly name of this Nano node.
 * @return Null-terminated friendly name string.
 */
const char* getDeviceName() {
    NanoState& st = state();
    std::strncpy(st.deviceNameBuf, st.deviceName.c_str(), sizeof(st.deviceNameBuf) - 1);
    st.deviceNameBuf[sizeof(st.deviceNameBuf) - 1] = '\0';
    return st.deviceNameBuf;
}

/**
 * @brief Updates the active friendly name of this Nano node.
 * @param newName New null-terminated friendly name.
 * @return True if updated successfully.
 */
bool setDeviceName(const char* newName) {
    if (!newName || newName[0] == '\0') return false;
    state().deviceName = newName;
    return true;
}

/**
 * @brief Returns total number of registered plugins on Nano.
 * @return Registered plugin count.
 */
size_t getPluginCount() { return state().pluginCount; }

/**
 * @brief Retrieves name and version metadata for plugin index `idx`.
 * @param idx Zero-based plugin index.
 * @param outInfo Destination `PluginInfo` struct.
 * @return True if `idx` is valid.
 */
bool getPluginInfo(size_t idx, PluginInfo& outInfo) {
    NanoState& st = state();
    if (idx >= st.pluginCount) return false;
    std::strncpy(outInfo.name, st.plugins[idx]->name, sizeof(outInfo.name) - 1);
    outInfo.name[sizeof(outInfo.name) - 1] = '\0';
    outInfo.version = st.plugins[idx]->version;
    return true;
}

/**
 * @brief Computes the deterministic 16-bit FNV-1a `EventId` for `eventName`.
 * @param eventName Uppercase event name string.
 * @return Matching `EventId` or `kInvalidEvent`.
 */
EventId findEventId(const char* eventName) { return hashEventName(eventName); }

/**
 * @brief Returns the most recently posted event name string.
 * @return Event name string pointer.
 */
const char* getEventName(EventId) { return state().lastEvtName; }

/**
 * @brief Synchronously invokes matching subscribers if `id` matches and `sourceTag` differs.
 * @param id Numeric FNV-1a `EventId`.
 * @param durationMs Optional duration parameter in milliseconds.
 * @param param Optional generic integer or pointer payload.
 * @param sourceTag 0 for local events; non-zero origin tag to skip matching subscriber.
 * @return True if `id` is valid.
 */
bool postEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if (id == kInvalidEvent) return false;
    NanoState& st = state();
    const Event evt{id, durationMs, param, sourceTag};
    for (uint8_t i = 0; i < st.subCount; ++i) {
        const NanoSub& sub = st.subs[i];
        if (sub.handler != nullptr &&
            (sub.eventId == kInvalidEvent || sub.eventId == id) &&
            (sourceTag == 0 || sub.subscriberTag != sourceTag)) {
            sub.handler(evt);
        }
    }
    return true;
}

/**
 * @brief Hashes `eventName` and synchronously dispatches it with optional anti-echo `sourceTag`.
 * @param eventName Uppercase event name string.
 * @param durationMs Optional duration parameter in milliseconds.
 * @param param Optional generic integer or pointer payload.
 * @param sourceTag 0 for local events; non-zero origin tag to skip matching subscriber.
 * @return True if `eventName` is valid.
 */
bool postEventByName(const char* eventName, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    const EventId id = hashEventName(eventName);
    if (id == kInvalidEvent) return false;
    state().lastEvtName = eventName;
    return postEvent(id, durationMs, param, sourceTag);
}

/**
 * @brief Returns true if a hook matching `fullFuncName` (or its local suffix) is registered.
 * @param fullFuncName Prefixed or unprefixed function name.
 * @return True if hook exists.
 */
bool hasFunction(const char* fullFuncName) {
    if (!fullFuncName || fullFuncName[0] == '\0') return false;
    const char* local = std::strchr(fullFuncName, '.');
    local = local ? (local + 1) : fullFuncName;
    NanoState& st = state();
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (std::strcmp(st.hooks[i].name, local) == 0 && st.hooks[i].fn != nullptr) return true;
    }
    return false;
}

/**
 * @brief Invokes a registered hook by full or local name, returning `fallback` if absent.
 * @param fullFuncName Prefixed or unprefixed function name.
 * @param arg1 First generic argument.
 * @param arg2 Second generic argument.
 * @param fallback Return value if hook is not registered.
 * @return Hook return value or `fallback`.
 */
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1, uintptr_t arg2, uintptr_t fallback) {
    if (!fullFuncName || fullFuncName[0] == '\0') return fallback;
    const char* local = std::strchr(fullFuncName, '.');
    local = local ? (local + 1) : fullFuncName;
    NanoState& st = state();
    for (uint8_t i = 0; i < st.hookCount; ++i) {
        if (std::strcmp(st.hooks[i].name, local) == 0 && st.hooks[i].fn != nullptr) {
            return st.hooks[i].fn(arg1, arg2);
        }
    }
    return fallback;
}

/**
 * @brief Formats a stack string and passes it as `arg1` to `callFunction(...)`.
 * @param fullFuncName Prefixed or unprefixed function name.
 * @param fmt `printf`-style format string.
 * @return Hook return value or `0` if hook is absent.
 */
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...) {
    if (!fullFuncName || !fmt || !hasFunction(fullFuncName)) return 0;
    char buf[kLogLineLen];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return callFunction(fullFuncName, reinterpret_cast<uintptr_t>(buf));
}
// ============================================================================
// Edge Opcodes, Event/Fault Reports & Kernel Start/Stop
// ============================================================================

/**
 * @brief Emits the compact Nano handshake (`H|<name>|<version>|<cores>`) to `sink`.
 * @param sink Line-transmission callback.
 */
void syncCapabilities(CapabilitySinkFn sink) {
    if (sink == nullptr) return;
    char line[64];
    std::snprintf(line, sizeof(line), "H|%s|%s|%d",
                  getDeviceName(), kernel.version.str, static_cast<int>(portNUM_PROCESSORS));
    sink(line);
}

/**
 * @brief Parses and executes compact Nano edge opcodes (`Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|`).
 * @param line Incoming null-terminated command line.
 * @param sink Line-transmission callback for `H|` and `V|` responses.
 * @return True if `line` matched a Nano opcode and was executed.
 */
bool handleRemoteLine(const char* line, CapabilitySinkFn sink) {
    if (!line || line[0] == '\0') return false;
    const char op = line[0];
    if (op == 'Q' && line[1] == '\0') {
        syncCapabilities(sink);
        return true;
    }
    if (line[1] != '|') return false;

    char* endPtr = nullptr;
    const long arg1 = std::strtol(line + 2, &endPtr, 10);

    switch (op) {
        case 'P': { // P|<gpio>|<mode>
            if (!endPtr || *endPtr != '|') return false;
            const long mode = std::strtol(endPtr + 1, nullptr, 10);
            const uint8_t pin = static_cast<uint8_t>(arg1);
            if (mode == 1) pinMode(pin, OUTPUT);
            else if (mode == 2) pinMode(pin, INPUT_PULLUP);
            else if (mode == 3) pinMode(pin, INPUT_PULLDOWN);
            else pinMode(pin, INPUT);
            return true;
        }
        case 'W': { // W|<gpio>|<0|1>
            if (!endPtr || *endPtr != '|') return false;
            const long val = std::strtol(endPtr + 1, nullptr, 10);
            digitalWrite(static_cast<uint8_t>(arg1), val ? HIGH : LOW);
            return true;
        }
        case 'A': { // A|<gpio>|<0..255>
            if (!endPtr || *endPtr != '|') return false;
            const long duty = std::strtol(endPtr + 1, nullptr, 10);
            analogWrite(static_cast<uint8_t>(arg1), static_cast<int>(duty));
            return true;
        }
        case 'R': { // R|<gpio> -> V|<gpio>|<0|1>
            if (sink != nullptr) {
                char out[24];
                std::snprintf(out, sizeof(out), "V|%ld|%d", arg1, digitalRead(static_cast<uint8_t>(arg1)));
                sink(out);
            }
            return true;
        }
        case 'D': { // D|<gpio> -> V|<gpio>|<0..4095>
            if (sink != nullptr) {
                char out[24];
                std::snprintf(out, sizeof(out), "V|%ld|%d", arg1, analogRead(static_cast<uint8_t>(arg1)));
                sink(out);
            }
            return true;
        }
        case 'C': { // C|<cmdId>|<arg>
            if (!endPtr || *endPtr != '|') return false;
            const long arg2 = std::strtol(endPtr + 1, nullptr, 10);
            callFunction("onCmd", static_cast<uintptr_t>(arg1), static_cast<uintptr_t>(arg2));
            return true;
        }
        default:
            return false;
    }
}

/**
 * @brief Formats and emits a compact event report (`E|<evtId>|<val>`) to `sink`.
 * @param sink Line-transmission callback.
 * @param evtId Numeric event identifier.
 * @param val Optional 32-bit event payload.
 */
void emitNanoEvent(CapabilitySinkFn sink, uint16_t evtId, int32_t val) {
    if (sink == nullptr) return;
    char out[28];
    std::snprintf(out, sizeof(out), "E|%u|%ld", static_cast<unsigned>(evtId), static_cast<long>(val));
    sink(out);
}

/**
 * @brief Formats and emits a compact fault report (`F|<faultCode>|<arg>`) to `sink`.
 * @param sink Line-transmission callback.
 * @param faultCode Numeric fault code.
 * @param arg Optional fault context value.
 */
void emitNanoFault(CapabilitySinkFn sink, uint16_t faultCode, int32_t arg) {
    if (sink == nullptr) return;
    char out[28];
    std::snprintf(out, sizeof(out), "F|%u|%ld", static_cast<unsigned>(faultCode), static_cast<long>(arg));
    sink(out);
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
