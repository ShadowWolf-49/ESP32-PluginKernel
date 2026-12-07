# Tier 1 Plugin Rules & Architecture Contract (`ESP32-PluginKernel` Family)

Every plugin added to this firmware **must** adhere to the following architectural, lifecycle, hardware-pin arbitration, concurrency, Doxygen documentation, and cross-kernel portability rules so that any plugin can be added, removed, or dropped unchanged into **`ESP32-PluginKernel` (Main)**, **`ESP32-PluginKernelLite` (Lite)**, **`ESP32-PluginKernelEdge` (Edge)**, **`ESP32-PluginKernalNano` (Nano)**, or **`ESP32-PluginKernelPico` (Pico)** without modifying any Tier 0 kernel files.

---

## 1. File, Cross-Kernel Portability & Isolation Rules
1. **Self-Contained Modules:** Each plugin lives in its own `.cpp` file (plus an optional `.hpp` **only** if a specific external caller needs direct typed wrappers).
2. **Zero Core Edits:** Adding, removing, or replacing a plugin must **never** require changes to `ESP32_PluginKernel*.ino`, `plugin_kernel.hpp`, or `plugin_kernel*.cpp`.
3. **Uniform `#include "plugin_kernel.hpp"` (Zero `#ifdef`s):** Every Tier 1 plugin **must** simply write `#include "plugin_kernel.hpp"` at the top of the file. Each kernel project folder (`ESP32-PluginKernel`, `ESP32-PluginKernelLite`, `ESP32-PluginKernelEdge`, `ESP32-PluginKernalNano`, `ESP32-PluginKernelPico`) provides its own `plugin_kernel.hpp` exposing the exact same `pk::*`, `kernel.*`, and `DEFINE_PLUGIN(...)` contract, so plugins require zero `#if` / `#ifdef` directives and automatically adapt to whichever kernel folder they are dropped into.
4. **Zero Cross-Plugin Coupling:**
   - A plugin must **never** `#include` another plugin's `.hpp` file.
   - A plugin must **never** reference another plugin's C++ symbols, structs, or globals directly.
   - All inter-plugin and cross-node communication must go through the Tier 0 kernel (`postEvent`, `subscribeEvent`, `callFunction`, `getSetting*`, `updateTelemetry`, `kernel.log`).
5. **Private File Scope:** Keep all plugin variables, helper functions, tasks, and lifecycle callbacks inside an anonymous `namespace { ... }` so nothing leaks into the global linker namespace.
6. **Full Doxygen Documentation:** Every file, struct, constant, helper function, hook, telemetry callback, and lifecycle function **must** include Doxygen comments (`/** @file ... */`, `@brief`, `@param`, `@return`, `///<`). Comments are completely stripped at compile time and add zero Flash or SRAM overhead.
---

## 2. Mandatory Plugin Definition & Metadata
1. **Top-of-File Constants:** Define the plugin's identity constants at the top of the file:
   - `constexpr const char* kPluginName = "my_plugin"; ///< Base plugin identifier`
   - `constexpr uint8_t     kVerMain    = 1;           ///< Semantic major version`
   - `constexpr uint8_t     kVerMinor   = 0;           ///< Semantic minor version`
   - `constexpr uint8_t     kVerStep    = 0;           ///< Semantic patch/step version`
2. **Mandatory `DEFINE_PLUGIN` Macro:** Every plugin must register at file scope (outside `namespace { ... }`) using:
   - `DEFINE_PLUGIN(kPluginName, kVerMain, kVerMinor, kVerStep, onRegister, onBegin, onEnd);`
   - Omitting `name`, `version` (`main.minor.step`), `onRegister`, `onBegin`, or `onEnd` is forbidden.
   - Always use the local `plugin.name` and `plugin.version` fields provided by `DEFINE_PLUGIN` rather than repeating hardcoded strings.
3. **Duplicate Plugin Name Auto-Numbering:**
   - If multiple `.cpp` files in the same sketch share the same `kPluginName` (for example, duplicating `uart_lite.cpp` as `uart_lite_2.cpp` to run two UART links on one ESP32), the kernel automatically suffixes `plugin.name` (`"uart_lite_2"`, `"uart_lite_3"`, etc.) before `onRegister` runs.
   - Always reference `plugin.name` dynamically at runtime rather than hardcoding `kPluginName` inside callbacks or tag hashes.
4. **No Manual Boot-Order Numbers:** Plugins must **never** hardcode boot priorities. Main, Lite, and Edge automatically classify and sort boot order during Phase 1 (`initAllPlugins`) based on capabilities declared in `onRegister(ctx)`:
   - **`STORAGE` (`10`)**: Exposes `storage.load` / `storage.save` hooks
   - **`LOGGING` (`20`)**: Calls `ctx.registerLogSink(...)`
   - **`DRIVER` (`30`)**: Emits local events or exposes settings/functions/telemetry without subscribing to events
   - **`FEATURE` (`40`)**: Both produces data/events and subscribes to events
   - **`INTERFACE` (`50`)**: Subscribes to events/telemetry without emitting local events
   - *(Plugins within the same tier are sorted alphabetically by `plugin.name`; Nano and Pico execute in registration order with zero sorting overhead.)*

---

## 3. Strict 3-Phase Lifecycle Rules
1. **Phase 1 — `esp_err_t onRegister(pk::PluginContext& ctx)`:**
   - **Allowed:** Declare settings (`exposeSetting`), events (`registerEventEmitter`, `subscribeEvent`, `subscribeAllEvents`), hooks (`exposeFunction`), telemetry (`exposeTelemetry`), and log sinks (`registerLogSink`).
   - **Forbidden:** Do **not** claim GPIO pins, initialize hardware buses, start Wi-Fi, spawn FreeRTOS tasks, or read NVS-persisted settings here (NVS values have not loaded yet).
   - **Log Sinks Only:** If the plugin is a `LOGGING` sink, allocate its internal queue/mutex in `onRegister` so the kernel's one-shot early-boot log flush at the end of `initAllPlugins()` is captured immediately.
2. **Phase 2 — `esp_err_t onBegin(pk::PluginContext& ctx)`:**
   - **Allowed:** Claim GPIO/bus pins (`ctx.claimPin(...)`), claim shared-bus addresses (e.g., `"i2c_bus.claimAddr"`), initialize hardware peripherals, read NVS-loaded settings, register custom log severities via `"logging.addLevel"`, and spawn FreeRTOS tasks.
   - **Conflict Handling (Registered-But-Disabled):** If `ctx.claimPin(...)` or a bus address claim fails, **return `ESP_ERR_INVALID_STATE` immediately** without spawning tasks. The kernel automatically rolls back any partial pin claims, keeps the plugin registered (so NVS and Web UI can still edit its pins/addresses), and marks it disabled (`started = false`, `hasConflict = true`).
   - **Self-Healing Auto-Recovery:** Whenever a setting changes at runtime (via Web UI, NVS, or `SET|...` federation), Main, Lite, and Edge automatically re-run `onBegin(ctx)` on all conflicted plugins and enable them the instant the collision is resolved.
   - **Task Tracking:** Every FreeRTOS task created in `onBegin(ctx)` **must** clamp its core via `kernel.resolveCore(desiredCore)` and register via `ctx.registerTaskStack("Descriptive Stack Name", coreId, taskHandle)`.
3. **Phase 3 — `esp_err_t onEnd(pk::PluginContext& ctx)`:**
   - **Mandatory Cleanup:** Stop and delete any FreeRTOS tasks spawned by the plugin (`vTaskDelete`), delete queues/mutexes, detach interrupts, drive hardware outputs to a safe/off state, and call `ctx.releaseAllPins()` (the kernel also enforces `ctx.releaseAllPins()` automatically after `onEnd(ctx)`).
   - Reset all task/queue handles to `nullptr` so `onBegin(ctx)` can cleanly restart the plugin later.
---

## 4. Hardware GPIO Pin & Shared Bus Rules
1. **Claim Every Hardware Pin:** Never call `pinMode()`, `Wire.begin()`, `SPI.begin()`, or `Serial1/2.begin()` before claiming all required GPIO pins via `ctx.claimPin(gpio, purpose, sharedBus)`.
   - Pass `gpio < 0` (e.g., `-1`, or `255` mapped to `-1` when using `uint8_t` settings) to represent a disabled/unassigned pin (`claimPin` treats `< 0` as a valid no-op and returns `true`).
2. **Exclusive vs. Shared Bus Pins:**
   - **Exclusive Pins (`sharedBus = false`, default):** Used for digital outputs, PWM, dedicated inputs, UART `RX`/`TX`, and SPI Chip Select (`CS`) pins. Only one plugin may own an exclusive pin at a time.
   - **Shared Bus Pins (`sharedBus = true`):** Used for multi-device buses (`I2C SDA/SCL`, `SPI MOSI/MISO/SCK`). Multiple plugins may claim the same pin only when **all** claimants specify `sharedBus = true`.
3. **Bus Locking (`ctx.lockPin` / `ctx.unlockPin`):**
   - When multiple plugins share a bus pin (`sharedBus = true`), wrap hardware bus transactions with `ctx.lockPin(busGpio)` and `ctx.unlockPin(busGpio)` (or the bus arbiter's `"i2c_bus.lock"` / `"spi_bus.lock"` hooks) so Core 0 and Core 1 tasks never collide mid-transfer.
4. **Bus-Arbiter Plugins (`i2c_bus`, `spi_bus`):**
   - Multi-device buses should use a dedicated `DRIVER` plugin (`i2c_bus.cpp`, `spi_bus.cpp`) to initialize `Wire` / `SPI` once and arbitrate device addresses (e.g., 7-bit I2C addresses) via hooks so individual sensor plugins (`mpu6050.cpp`, `ina219.cpp`) remain completely decoupled.

---

## 5. Naming, Type Matching & Auto-Prefixing Rules
1. **Exact `SettingType` Pointer Matching:** The C++ variable passed to `ctx.exposeSetting(...)` **must** match the `SettingType` enum (`BOOL` -> `bool`, `U8` -> `uint8_t`, `U16` -> `uint16_t`, `U32` -> `uint32_t`, `FLOAT`/`SECONDS` -> `float`, `STRING` -> `String`).
2. **Local Keys Only:** Pass **unprefixed** local names to `ctx.exposeSetting(...)`, `ctx.exposeFunction(...)`, and `ctx.exposeTelemetry(...)` (e.g., `"enabled"`, `"pin"`). Main, Lite, and Edge automatically prefix them as `"<plugin.name>.<localKey>"`.
3. **External Calls Use Full Prefixed Keys:** When reading another plugin's setting, calling a hook, or updating telemetry, always use `"<pluginName>.<localKey>"` (e.g., `"kernel.deviceName"`, `"logging.addLevel"`, `"uart_bridge.nanoDigitalWrite"`).
4. **Device Identity:** Never hardcode board/device names or kernel names. Always read **`kernel.name`** (editable friendly name), **`kernel.coreName`** (variant identifier), and **`kernel.version`**.
---

## 6. Concurrency, Core Pinning, Anti-Echo & Memory Rules
1. **Single-Core & Dual-Core Safe Pinning:**
   - **Core 0 (`PRO_CPU`)**: Wi-Fi, HTTP/WebSocket servers, async logging I/O, and slow UART/network tasks.
   - **Core 1 (`APP_CPU`)**: Real-time deterministic control, GPIO/PWM outputs, sensor sampling, and event handlers.
   - Always pass `kernel.resolveCore(desiredCore)` to `xTaskCreatePinnedToCore(...)` so tasks targeting Core 1 automatically clamp to Core 0 on single-core chips (`ESP32-C3`, `ESP32-C6`, `ESP32-S2`) without panicking.
2. **Non-Blocking Event Handlers:** Callbacks passed to `subscribeEvent` / `subscribeAllEvents` execute on the shared event dispatcher (or synchronously on Edge and Pico). They must **never** call `delay()`, block on network/flash I/O, or spin-wait.
3. **Anti-Echo Event Tagging (`sourceTag`):**
   - Transport or bridge plugins that both subscribe to local events (`subscribeEvent` / `subscribeAllEvents`) and inject incoming remote events (`postEvent` / `postEventByName`) **must** register with a non-zero `subscriberTag` (derived from `plugin.name`) and pass that exact same `sourceTag` when posting received remote events.
   - The kernel automatically skips any subscriber whose `subscriberTag == evt.sourceTag`, preventing infinite ping-pong loops while still forwarding events across multi-hop hubs.
4. **Safe Cross-Plugin Hooks:** Always check `pk::hasFunction("target.func")` or supply a safe `fallback` to `pk::callFunction(...)` so the plugin works cleanly even if the target plugin is removed or running on a slim kernel variant.
5. **Zero-Heap Hot Paths:** Avoid dynamic heap allocation (`new`, `malloc`, `String` concatenation loops) inside high-frequency sensor loops or event handlers. Use fixed-size `char` buffers and stack-allocated `kernel.log(...)` streams.

---

## 7. Multi-Node Federation & Nano Proxy Rules
1. **Automatic Capability Discovery:** On Main, Lite, and Edge, `uart_bridge` streams `CAP_NODE`, `CAP_PLG`, `CAP_PIN`, `CAP_EVT`, `CAP_SET`, `CAP_TEL`, `CAP_FN`, and `CAP_END` automatically via `kernel.syncCapabilities(...)`. Plugins do not need custom discovery code.
2. **Remote Nano GPIO & Command Hooks:** Primary plugins can control any connected `ESP32-PluginKernalNano` or `ESP32-PluginKernelPico` satellite without custom UART parsing by calling `uart_bridge` hooks:
   - `pk::callFunction("uart_bridge.nanoPinMode", gpio, mode)` (`0`=INPUT, `1`=OUTPUT, `2`=INPUT_PULLUP, `3`=INPUT_PULLDOWN)
   - `pk::callFunction("uart_bridge.nanoDigitalWrite", gpio, level)` (`0` or `1`)
   - `pk::callFunction("uart_bridge.nanoAnalogWrite", gpio, duty)` (`0..255`)
   - `pk::callFunction("uart_bridge.nanoDigitalRead", gpio)` / `pk::callFunction("uart_bridge.nanoAnalogRead", gpio)` (triggers readback and returns latest cached value; also emits `"NANO_PIN_VALUE"`)
   - `pk::callFunction("uart_bridge.nanoCmd", cmdId, arg)` (invokes `"onCmd"` hook on Nano/Pico)
3. **Nano/Pico-Resident Plugins:** Plugins compiled into `ESP32-PluginKernalNano` or `ESP32-PluginKernelPico` should expose at most one local `"onCmd"` hook for `C|cmdId|arg` commands and report events/faults via `pk::emitNanoEvent(sink, evtId, val)` and `pk::emitNanoFault(sink, code, arg)`.

---

## 8. Logging Rules
1. **Unified Kernel Logger:** Always emit logs through `kernel.log(level, plugin.name) << ...` (or `printf`-style `kernel.log(level, plugin.name, fmt, ...)`). Never call `Serial.print()` directly outside a `LOGGING` sink plugin.
2. **Domain Severity Registration:** Plugins may define custom severity tags (e.g., `"FAULT"`, `"CAN"`, `"AUDIT"`) during `onBegin(ctx)` using the `0–255` scale (`0` = critical, `255` = verbose):
   - `if (pk::hasFunction("logging.addLevel")) { pk::callFunction("logging.addLevel", reinterpret_cast<uintptr_t>("FAULT"), 10); }`
---

## 9. Copy-Paste Tier 1 Plugin Template

```cpp
/**
 * @file template_plugin.cpp
 * @brief Cross-kernel Tier 1 plugin template compliant with `PLUGIN_RULES.md`.
 */

#include "plugin_kernel.hpp"

namespace {

constexpr const char* kPluginName  = "example"; ///< Base plugin identifier (auto-suffixed if duplicated)
constexpr uint8_t     kVerMain     = 1;         ///< Semantic major version
constexpr uint8_t     kVerMinor    = 0;         ///< Semantic minor version
constexpr uint8_t     kVerStep     = 0;         ///< Semantic patch/step version
constexpr uint8_t     kPinDisabled = 255;       ///< Sentinel for disabled GPIO in U8 settings

bool    s_enabled = true; ///< Runtime enable flag
uint8_t s_outPin  = 2;    ///< Configurable output GPIO pin

/**
 * @brief Phase 1 (`onRegister`): exposes settings, telemetry, events, and hooks.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` on successful registration.
 */
esp_err_t onRegister(pk::PluginContext& ctx) {
    ctx.exposeSetting("Feature", "Enable Example", "enabled",
                      pk::SettingType::BOOL, &s_enabled, "1");
    ctx.exposeSetting("Hardware Pins", "Example Output GPIO (255=Off)", "pin",
                      pk::SettingType::U8, &s_outPin, "2", 0, 255, "1");
    kernel.log("INFO", plugin.name) << "Registered " << plugin.version;
    return ESP_OK;
}

/**
 * @brief Phase 2 (`onBegin`): claims GPIO pins, initializes hardware, and starts tasks.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` if started or disabled, `ESP_ERR_INVALID_STATE` on pin conflict.
 */
esp_err_t onBegin(pk::PluginContext& ctx) {
    if (!s_enabled || s_outPin == kPinDisabled) {
        return ESP_OK;
    }
    const int16_t gpio = static_cast<int16_t>(s_outPin);
    if (!ctx.claimPin(gpio, "Example Output")) {
        return ESP_ERR_INVALID_STATE; // Stays registered & auto-retries when pin setting changes
    }
    pinMode(gpio, OUTPUT);
    digitalWrite(gpio, LOW);

    kernel.log("INFO", plugin.name) << "Started " << plugin.version << " on " << kernel.name;
    return ESP_OK;
}

/**
 * @brief Phase 3 (`onEnd`): drives hardware outputs safe and releases claimed pins.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` on clean shutdown.
 */
esp_err_t onEnd(pk::PluginContext& ctx) {
    if (s_outPin != kPinDisabled) {
        digitalWrite(s_outPin, LOW);
    }
    ctx.releaseAllPins();
    kernel.log("INFO", plugin.name) << "Stopped";
    return ESP_OK;
}

} // namespace

DEFINE_PLUGIN(kPluginName, kVerMain, kVerMinor, kVerStep, onRegister, onBegin, onEnd);
```
