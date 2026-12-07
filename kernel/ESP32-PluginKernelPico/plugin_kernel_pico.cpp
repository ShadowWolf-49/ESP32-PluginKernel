/**
 * @file plugin_kernel_pico.cpp
 * @brief Super-Ultra-Nano Kernel Implementation (~60 Bytes Total Static SRAM).
 *
 * Uses FNV-1a 16-bit event hashing (`0` bytes of SRAM event-name tables),
 * automatic duplicate plugin name suffixing (`name_2`, `name_3`), a 1-slot
 * synchronous event callback with `sourceTag` anti-echo filtering, and a
 * 1-slot log sink.
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace pk {
namespace {

/**
 * @brief Compact function hook slot referencing Flash strings directly.
 */
struct PicoHook {
    const char* name = nullptr; ///< Flash pointer to unprefixed hook name
    HookFn      fn   = nullptr; ///< Callback function pointer
};

const PluginManifest* s_head                          = nullptr;            ///< 4B: Intrusive linked-list head
const char*           s_devName                       = kDefaultDeviceName; ///< 4B: Flash/caller friendly name pointer
EventHandlerFn        s_evtHandler                    = nullptr;            ///< 4B: 1-slot synchronous event callback
EventId               s_evtFilter                     = kInvalidEvent;      ///< 2B: Event ID filter (`kInvalidEvent` = all)
uint16_t              s_evtSubTag                     = 0;                  ///< 2B: Non-zero origin tag for anti-echo filtering
LogSinkFn             s_logSink                       = nullptr;            ///< 4B: 1-slot log sink callback
const char*           s_lastEvtName                   = "PICO_EVT";         ///< 4B: Last posted event name pointer
PicoHook              s_hooks[kMaxPicoHooks]          = {};                 ///< 32B: Compact hook table
char                  s_dupNames[kMaxPicoDupNames][16]= {};                 ///< 32B: Auto-suffixed duplicate name pool
uint8_t               s_dupCount                      = 0;                  ///< 1B: Allocated duplicate name count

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

/**
 * @brief Checks whether `candidate` already exists in the intrusive plugin linked list.
 * @param candidate Null-terminated plugin name to test.
 * @return True if already present.
 */
bool pluginNameExists(const char* candidate) {
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next) {
        if (std::strcmp(p->name, candidate) == 0) return true;
    }
    return false;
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
 * @brief Binds a synchronous handler for a specific hashed `eventName` (1-slot) with optional anti-echo tag.
 * @param eventName Target event name string.
 * @param handler Callback invoked synchronously when `eventName` is posted.
 * @param subscriberTag Optional non-zero origin tag used to suppress echo back to sender.
 * @return True if bound; false if invalid or slot already occupied.
 */
bool PluginContext::subscribeEvent(const char* eventName, EventHandlerFn handler, uint16_t subscriberTag) {
    if (!eventName || !handler || s_evtHandler != nullptr) return false;
    s_evtFilter  = hashEventName(eventName);
    s_evtHandler = handler;
    s_evtSubTag  = subscriberTag;
    return true;
}

/**
 * @brief Binds a wildcard synchronous handler for all posted events (1-slot) with optional anti-echo tag.
 * @param handler Callback invoked synchronously for every posted event.
 * @param subscriberTag Optional non-zero origin tag used to suppress echo back to sender.
 * @return True if bound; false if invalid or slot already occupied.
 */
bool PluginContext::subscribeAllEvents(EventHandlerFn handler, uint16_t subscriberTag) {
    if (!handler || s_evtHandler != nullptr) return false;
    s_evtFilter  = kInvalidEvent;
    s_evtHandler = handler;
    s_evtSubTag  = subscriberTag;
    return true;
}

/**
 * @brief Binds a log sink callback to receive `kernel.log(...)` output (1-slot).
 * @param sink Callback receiving `(level, tag, msg)`.
 * @return True if bound; false if invalid or slot already occupied.
 */
bool PluginContext::registerLogSink(LogSinkFn sink) {
    if (!sink || s_logSink != nullptr) return false;
    s_logSink = sink;
    return true;
}

/**
 * @brief Exposes a named function hook in Pico's compact hook table.
 * @param funcName Local unprefixed function name.
 * @param fn Callback function pointer.
 * @return True if stored in `s_hooks`.
 */
bool PluginContext::exposeFunction(const char* funcName, HookFn fn) {
    if (!funcName || !fn) return false;
    for (size_t i = 0; i < kMaxPicoHooks; ++i) {
        if (s_hooks[i].fn == nullptr) {
            s_hooks[i] = PicoHook{funcName, fn};
            return true;
        }
    }
    return false;
}

// ============================================================================
// Kernel Lifecycle, Auto-Numbering, Logging & Inventory
// ============================================================================

/**
 * @brief Links a `PluginManifest` onto the intrusive linked list, auto-suffixing duplicate names (`name_2`, `name_3`).
 * @param manifest Static manifest constructed by `DEFINE_PLUGIN(...)`.
 */
void registerPlugin(PluginManifest& manifest) {
    if (!manifest.name || !manifest.onRegister || !manifest.begin || !manifest.end) return;

    if (pluginNameExists(manifest.name) && s_dupCount < kMaxPicoDupNames) {
        char* buf = s_dupNames[s_dupCount++];
        uint8_t suffix = 2;
        do {
            std::snprintf(buf, 16, "%.12s_%u", manifest.name, static_cast<unsigned>(suffix++));
        } while (pluginNameExists(buf));
        manifest.name = buf;
    }

    manifest.next = s_head;
    s_head = &manifest;
}

/**
 * @brief Executes Phase 1 (`onRegister`) across all linked plugins.
 * @return `ESP_OK` if all plugins registered cleanly, or first error code.
 */
esp_err_t initAllPlugins() {
    esp_err_t overall = ESP_OK;
    PluginContext ctx;
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next) {
        const esp_err_t err = p->onRegister(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Executes Phase 2 (`onBegin`) across all linked plugins.
 * @return `ESP_OK` if all plugins started cleanly, or first error code.
 */
esp_err_t beginAllPlugins() {
    esp_err_t overall = ESP_OK;
    PluginContext ctx;
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next) {
        const esp_err_t err = p->begin(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Executes Phase 3 (`onEnd`) across all linked plugins.
 * @return `ESP_OK` if all plugins stopped cleanly, or first error code.
 */
esp_err_t endAllPlugins() {
    esp_err_t overall = ESP_OK;
    PluginContext ctx;
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next) {
        const esp_err_t err = p->end(ctx);
        if (err != ESP_OK && overall == ESP_OK) overall = err;
    }
    return overall;
}

/**
 * @brief Formats a log message onto the stack and forwards it to the 1-slot log sink.
 * @param level Severity tag (e.g., `"INFO"`, `"WARN"`, `"ERR"`).
 * @param tag Source module tag.
 * @param fmt `printf`-style format string.
 */
void writeLog(const char* level, const char* tag, const char* fmt, ...) {
    if (!fmt || s_logSink == nullptr) return;
    char msg[kMaxPicoLogLen];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    s_logSink(level ? level : "INFO", tag ? tag : "PICO", msg);
}

/**
 * @brief Returns the active friendly name pointer.
 * @return Null-terminated friendly name string.
 */
const char* getDeviceName() { return s_devName; }

/**
 * @brief Rebinds the active friendly name pointer to `newName`.
 * @param newName New null-terminated friendly name string.
 * @return True if `newName` is non-empty.
 */
bool setDeviceName(const char* newName) {
    if (!newName || newName[0] == '\0') return false;
    s_devName = newName;
    return true;
}

/**
 * @brief Counts the number of plugins in the intrusive Flash linked list.
 * @return Registered plugin count.
 */
size_t getPluginCount() {
    size_t count = 0;
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next) ++count;
    return count;
}

/**
 * @brief Retrieves name and version metadata for plugin index `idx`.
 * @param idx Zero-based plugin index.
 * @param outInfo Destination `PluginInfo` struct.
 * @return True if `idx` is valid.
 */
bool getPluginInfo(size_t idx, PluginInfo& outInfo) {
    size_t i = 0;
    for (const PluginManifest* p = s_head; p != nullptr; p = p->next, ++i) {
        if (i == idx) {
            std::strncpy(outInfo.name, p->name, sizeof(outInfo.name) - 1);
            outInfo.name[sizeof(outInfo.name) - 1] = '\0';
            outInfo.version = p->version;
            return true;
        }
    }
    return false;
}
// ============================================================================
// 1-Slot Anti-Echo Event Bus, Hooks, Opcodes & Kernel Start/Stop
// ============================================================================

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
const char* getEventName(EventId) { return s_lastEvtName; }

/**
 * @brief Synchronously invokes the 1-slot event subscriber if `id` matches and `sourceTag` differs.
 * @param id Numeric FNV-1a `EventId`.
 * @param durationMs Optional duration parameter in milliseconds.
 * @param param Optional generic integer or pointer payload.
 * @param sourceTag 0 for local events; non-zero origin tag to skip matching subscriber.
 * @return True if `id` is valid.
 */
bool postEvent(EventId id, uint32_t durationMs, uintptr_t param, uint16_t sourceTag) {
    if (id == kInvalidEvent) return false;
    if (s_evtHandler != nullptr &&
        (s_evtFilter == kInvalidEvent || s_evtFilter == id) &&
        (sourceTag == 0 || s_evtSubTag != sourceTag)) {
        s_evtHandler(Event{id, durationMs, param, sourceTag});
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
    s_lastEvtName = eventName;
    return postEvent(id, durationMs, param, sourceTag);
}

/**
 * @brief Returns true if `fullFuncName` (or its unprefixed suffix) is registered in `s_hooks`.
 * @param fullFuncName Prefixed or local function name.
 * @return True if hook exists.
 */
bool hasFunction(const char* fullFuncName) {
    if (!fullFuncName) return false;
    const char* local = std::strchr(fullFuncName, '.');
    local = local ? (local + 1) : fullFuncName;
    for (size_t i = 0; i < kMaxPicoHooks; ++i) {
        if (s_hooks[i].name && std::strcmp(s_hooks[i].name, local) == 0 && s_hooks[i].fn) return true;
    }
    return false;
}

/**
 * @brief Invokes a registered hook by name, returning `fallback` if absent.
 * @param fullFuncName Prefixed or local function name.
 * @param arg1 First generic argument.
 * @param arg2 Second generic argument.
 * @param fallback Return value if hook is not registered.
 * @return Hook return value or `fallback`.
 */
uintptr_t callFunction(const char* fullFuncName, uintptr_t arg1, uintptr_t arg2, uintptr_t fallback) {
    if (!fullFuncName) return fallback;
    const char* local = std::strchr(fullFuncName, '.');
    local = local ? (local + 1) : fullFuncName;
    for (size_t i = 0; i < kMaxPicoHooks; ++i) {
        if (s_hooks[i].name && std::strcmp(s_hooks[i].name, local) == 0 && s_hooks[i].fn) {
            return s_hooks[i].fn(arg1, arg2);
        }
    }
    return fallback;
}

/**
 * @brief Formats a stack string and passes it as `arg1` to `callFunction(...)`.
 * @param fullFuncName Prefixed or local function name.
 * @param fmt `printf`-style format string.
 * @return Hook return value or `0` if hook is absent.
 */
uintptr_t callFormattedFunction(const char* fullFuncName, const char* fmt, ...) {
    if (!fullFuncName || !fmt || !hasFunction(fullFuncName)) return 0;
    char buf[kMaxPicoLogLen];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return callFunction(fullFuncName, reinterpret_cast<uintptr_t>(buf));
}

/**
 * @brief Emits the compact Pico handshake (`H|<name>|<version>|<cores>`) to `sink`.
 * @param sink Line-transmission callback.
 */
void syncCapabilities(CapabilitySinkFn sink) {
    if (!sink) return;
    char line[48];
    std::snprintf(line, sizeof(line), "H|%s|%s|%d",
                  s_devName, kernel.version.str, static_cast<int>(portNUM_PROCESSORS));
    sink(line);
}

/**
 * @brief Parses and executes compact edge opcodes (`Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|`).
 * @param line Incoming null-terminated command line.
 * @param sink Line-transmission callback for `H|` and `V|` responses.
 * @return True if `line` matched a Pico edge opcode.
 */
bool handleRemoteLine(const char* line, CapabilitySinkFn sink) {
    if (!line || line[0] == '\0') return false;
    const char op = line[0];
    if (op == 'Q' && line[1] == '\0') { syncCapabilities(sink); return true; }
    if (line[1] != '|') return false;

    char* endPtr = nullptr;
    const long a = std::strtol(line + 2, &endPtr, 10);
    switch (op) {
        case 'P': { // P|<gpio>|<mode>
            if (!endPtr || *endPtr != '|') return false;
            const long mode = std::strtol(endPtr + 1, nullptr, 10);
            const uint8_t pin = static_cast<uint8_t>(a);
            pinMode(pin, mode == 1 ? OUTPUT : (mode == 2 ? INPUT_PULLUP : (mode == 3 ? INPUT_PULLDOWN : INPUT)));
            return true;
        }
        case 'W': { // W|<gpio>|<0|1>
            if (!endPtr || *endPtr != '|') return false;
            digitalWrite(static_cast<uint8_t>(a), std::strtol(endPtr + 1, nullptr, 10) ? HIGH : LOW);
            return true;
        }
        case 'A': { // A|<gpio>|<0..255>
            if (!endPtr || *endPtr != '|') return false;
            analogWrite(static_cast<uint8_t>(a), static_cast<int>(std::strtol(endPtr + 1, nullptr, 10)));
            return true;
        }
        case 'R': { // R|<gpio> -> V|<gpio>|<0|1>
            if (sink) { char out[20]; std::snprintf(out, sizeof(out), "V|%ld|%d", a, digitalRead(static_cast<uint8_t>(a))); sink(out); }
            return true;
        }
        case 'D': { // D|<gpio> -> V|<gpio>|<0..4095>
            if (sink) { char out[20]; std::snprintf(out, sizeof(out), "V|%ld|%d", a, analogRead(static_cast<uint8_t>(a))); sink(out); }
            return true;
        }
        case 'C': { // C|<cmdId>|<arg>
            if (!endPtr || *endPtr != '|') return false;
            callFunction("onCmd", static_cast<uintptr_t>(a), static_cast<uintptr_t>(std::strtol(endPtr + 1, nullptr, 10)));
            return true;
        }
        default:
            return false;
    }
}

/**
 * @brief Runs Phase 1 (`initAllPlugins`) and Phase 2 (`beginAllPlugins`).
 * @return `ESP_OK` on clean startup, or first error code.
 */
esp_err_t PluginKernel::start() const {
    esp_err_t e1 = initAllPlugins();
    esp_err_t e2 = beginAllPlugins();
    return (e1 != ESP_OK) ? e1 : e2;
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
