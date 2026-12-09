# Tier 1 Plugin Architectural & Coding Contract (`PLUGIN_RULES.md`)

Every `.cpp` plugin in **`plugins/`** (`core/`, `comms/`, `drivers/`, `features/`, `interfaces/`) drops directly into `ESP32_PluginKernel/` and compiles across **any** of the 5 contiguous kernel tiers (`Pico`, `Nano`, `Edge`, `Lite`, or `Hub`) and **any** ESP32 silicon family without editing kernel code.

Follow these **8 mandatory rules** so your plugin compiles, boots, keeps safe defaults, or parks honestly on every board.

---

## 1. Zero Cross-Includes & Single Header Contract
* **Include Only `"plugin_kernel.hpp"` and Standard/ESP-IDF/Arduino Libraries:** Never `#include` another plugin's `.cpp` or `.hpp`. (Wire framing helpers like `pk_wire.hpp` are shared utilities, not plugins.)
* **Communicate Through the Kernel Only:**
  * Use **Events** (`ctx.registerEventEmitter(...)`, `ctx.subscribeEvent(...)`, `pk::postEvent(...)`) for decoupled notifications.
  * Use **Function Hooks** (`ctx.exposeFunction(...)`, `pk::hasFunction(...)`, `pk::callFunction(...)`) for optional calls (for example, checking `pk::hasFunction("i2c_bus.lock")` with a standalone fallback).
* **Never Pass Raw `fromLink` Integers to `Hub`:** Transports normalize peer identity once via `pk::makeChildId(transportTag, localAddr, out)`.

### `ctx.dependsOn(...)` vs. `pk::hasFunction(...)`
* **Default to `pk::hasFunction(...)`:** Keeps a plugin runnable from `Pico` to `Hub` with a fallback.
* **Use `ctx.dependsOn("base_name")` only for hard requirements:** Call it in `onRegister(ctx)` with a base name literal (matches `"base_name"` and auto-numbered `"base_name_2"`). Do **not** rely on `Edge`'s 5-tier boot sort—`Pico` and `Nano` run registration order.
* **Slot limits:** `Pico` and `Nano` hold `2` dependencies per plugin; `Edge`, `Lite`, and `Hub` hold `4`. `dependsOn(...)` returns `false` when full instead of overwriting slot `0`.
* **Avoid cycles:** `A -> B -> A` leaves both plugins parked.

## 2. Zero Preprocessor `#ifdef` Directives
* **Never use `#ifdef CONFIG_IDF_TARGET_*`, `#ifdef ARDUINO_*`, or tier `#ifdef`s inside plugins.**
* Use the kernel's `constexpr` / `if constexpr` helpers and capability queries instead:
  * **CPU Cores:** Pass preferred cores through `kernel.resolveCore(1)` (or `ctx.spawnTask(...)`, which clamps automatically) so single-core chips (`ESP32-C3`, `C6`, `C2`, `H2`, `S2`) never fault.
  * **UART Ports:** `resolveSerial(...)` is not in core. Configure `HardwareSerial&` + RX/TX pins in Section 1 of your transport plugin (or an optional board-helper header).
  * **GPIO Validation:** Validate pins with `kernel.isValidGpio(pin, needsOutput)` or `ctx.claimPin(pin, purpose, sharedBus)`.
  * **Capability Queries:** Prefer `pk::hasLocalSettings()`, `pk::hasLocalTelemetry()`, `pk::hasAsyncEvents()`, and `pk::canRelayUpstream()` over branching on tier names.

## 3. Learner-Friendly File Layout (User Settings at Top)
* Every plugin `.cpp` follows the same 3-section layout inside an anonymous `namespace { ... }`:
  1. **Section 1: User-Configurable Settings** — Editable `constexpr` defaults at the top.
  2. **Section 2: Overrides of Earlier Tier Functions** — Explicitly empty (only contiguous tiers call `replaceOp(...)`).
  3. **Section 3: New Capabilities Added Here** — State, helpers, and lifecycle callbacks.
* Keep plugin state and helpers `static` or inside the anonymous `namespace` to avoid linker collisions.

## 4. Duplicate-Plugin Safe Naming & Direct C++ Defaults
* **Use the registered name, not a hardcoded string:** Capture `ctx.manifest()` in `begin(ctx)` (or use `ctx.manifest()->name` when non-null) for logs and hooks. When a plugin is copied twice, the kernel renames the second instance (`name_2`, `name_3`) before `onRegister(ctx)` runs.
* **Initialize bound C++ variables directly:** On `Pico` and `Nano`, `exposeSetting(...)` returns `false` and leaves your variable untouched. Match the C++ initializer to `defaultVal` and keep the matching `SettingType` (`uint8_t` for `U8`, `uint16_t` for `U16`, `float` for `FLOAT`).
## 5. Split Tier Gates & Re-Entrant 3-Phase Lifecycle
Both tier gates default to `pk::KernelTier::PICO` (omitting either is identical to `PICO`) and tighten monotonically via `max(...)`:
* **`ctx.requireLocalTier(tier)`:** Minimum on-chip tier (`localTier() >= minLocalTier`). Call this **first** in `onRegister(ctx)`. If `localTier() < minLocalTier` at boot, the kernel logs `WARN` and boot-skips the plugin without burning a `kMaxPlugins` slot.
* **`ctx.requireReachableTier(tier)`:** Minimum `effectiveTier() = max(localTier(), networkTier())`. Reserve it for plugins with no standalone job.

Implement three non-blocking callbacks and register them with `DEFINE_PLUGIN(...)`:

1. **`onRegister(pk::PluginContext& ctx)` (Runs Once at Boot):**
   * Call `requireLocalTier(...)` / `requireReachableTier(...)` / `dependsOn(...)`, then register settings, telemetry, events, hooks, and log sinks.
   * **Do not touch GPIOs, `Wire`, `SPI`, `Serial`, or spawn tasks here.**
2. **`begin(pk::PluginContext& ctx)` (Re-Entrant Start):**
   * Capture `ctx.manifest()`, claim pins, attach ISRs, initialize peripherals, and start timers or tasks.
   * Return `ESP_FAIL` if a required pin or resource fails.
3. **`end(pk::PluginContext& ctx)` (Re-Entrant Stop):**
   * Cancel timers (`ctx.cancelTimer`), stop tasks (`ctx.stopTask`), detach ISRs (`ctx.detachPinISR`), call `ctx.releaseAllPins()`, and reset local handles.
   * Event subscribers and hooks are gated by `ownerIdx` (`0xFF` = core/non-plugin): parked plugins stop receiving callbacks without unsubscribing and resume on the next `begin()`.
   * Shutdown stops dependants before providers.

## 6. GPIO Ownership, Shared Buses & ISR Safety
* **Claim Before Driving:** Claim every GPIO via `ctx.claimPin(gpio, "Human Label", sharedBus)` before calling `pinMode`, `digitalWrite`, or `.begin(...)`.
* **Shared I2C/SPI Buses:** Pass `sharedBus = true` and wrap transactions in `ctx.lockPin(gpio)` / `ctx.unlockPin(gpio)` (or `pk::ScopedBusLock` on `Nano`+).
* **Interrupt Handlers (`IRAM_ATTR`):**
  * Keep ISRs short, mark them `IRAM_ATTR`, and never log, allocate, or take blocking mutexes inside an ISR.
  * Call `pk::postEventFromISR(...)` inside ISRs (returns `false` below `Lite`; drains in `pk_lite_evt` on `Lite` and `Hub`).

## 7. Anti-Echo Event Tagging (`sourceTag`) & `remoteOnly`
* Transport plugins injecting remote events must pass a per-link non-zero `sourceTag` to `pk::postEvent(...)` / `pk::postEventByName(...)` and pass that same `subscriberTag` to `ctx.subscribeEvent(...)` / `ctx.subscribeAllEvents(...)`.
* Mark local-only events with `ctx.registerEventEmitter("NAME", true)` so bridges on `Nano`+ can suppress upstream forwarding (`pk::isEventRemoteOnly(id)`).
* Never point two equal `Pico` peers' `setUpstreamRelay(...)` at each other.

## 8. Full Doxygen Documentation Standard
* Include a top-of-file `@file`, `@brief`, and `@details` block listing minimum local/reachable tiers, settings (`<plugin>.<key>`), telemetry (`<plugin>.<key>`), events, and hooks.
* Add `@brief`, `@param`, and `@return` tags to helpers and lifecycle callbacks.

## 9. Complete Reference Plugin Template (`plugins/drivers/example_sensor.cpp`)

```cpp
/**
 * @file example_sensor.cpp
 * @brief Tier 1 Driver Plugin: Periodic threshold sensor with configurable pin and interval.
 *
 * @details
 * Runs on any tier (`Pico` through `Hub`); settings and telemetry activate on `Edge`+.
 * - **Tier Gates:** `minLocalTier = PICO`, `minReachableTier = PICO`
 * - **Settings (`Edge`+):** `<plugin>.gpio`, `<plugin>.pollMs`, `<plugin>.threshold`
 * - **Telemetry (`Edge`+):** `<plugin>.raw`
 * - **Events Emitted:** `SENSOR_HIGH` (when reading >= threshold)
 * - **Hooks Exposed:** `<plugin>.readNow`
 */

#include "plugin_kernel.hpp"

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS (Edit These Defaults If Desired)
// ============================================================================

constexpr const char* kDefaultPluginName = "example_sensor"; ///< Base plugin name
constexpr uint8_t     kDefaultSensorPin  = 4;                ///< ADC1-safe GPIO pin
constexpr uint16_t    kDefaultPollMs     = 1000;             ///< Sampling interval (ms)
constexpr uint16_t    kDefaultThreshold  = 2048;             ///< Trigger threshold (0..4095)

// ============================================================================
// SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS
// ============================================================================

/**
 * @note Intentionally empty. Only contiguous kernel tiers (`nano`..`hub`) call
 *       `replaceOp(...)`. Plugins keep compiled defaults when optional APIs return `false`.
 */

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED HERE (State, Helpers, Lifecycle)
// ============================================================================

uint8_t             s_pin       = kDefaultSensorPin;
uint16_t            s_pollMs    = kDefaultPollMs;
uint16_t            s_threshold = kDefaultThreshold;
uint16_t            s_lastRaw   = 0;
pk::EventId         s_evtHigh   = pk::kInvalidEvent;
pk::KernelTimer     s_timer     = nullptr;
pk::PluginManifest* s_manifest  = nullptr;

/**
 * @brief Reads the analog sensor pin and stores the latest 12-bit sample.
 * @return Raw ADC reading (`0..4095`).
 */
uint16_t sampleSensor() {
    s_lastRaw = static_cast<uint16_t>(analogRead(s_pin));
    return s_lastRaw;
}

/**
 * @brief Periodic timer callback that samples the pin and emits `SENSOR_HIGH`.
 * @param arg Unused timer context pointer.
 */
void onPollTimer(void* arg) {
    (void)arg;
    const uint16_t val = sampleSensor();
    if (val >= s_threshold && s_evtHigh != pk::kInvalidEvent) {
        pk::postEvent(s_evtHigh, 0, static_cast<uintptr_t>(val));
    }
}

/**
 * @brief Callable hook (`<plugin>.readNow`), gated automatically by `ownerIdx`.
 * @param arg1 Unused.
 * @param arg2 Unused.
 * @return Current raw reading (`0..4095`).
 */
uintptr_t hookReadNow(uintptr_t arg1, uintptr_t arg2) {
    (void)arg1;
    (void)arg2;
    return static_cast<uintptr_t>(sampleSensor());
}

/**
 * @brief Formats the latest sensor reading for `Edge`+ telemetry.
 * @return Decimal string (for example, `"2140"`).
 */
String getTelemetryRaw() {
    return String(s_lastRaw);
}

/**
 * @brief Flags a telemetry warning when `s_lastRaw` reaches `s_threshold`.
 * @return True if `s_lastRaw >= s_threshold`.
 */
bool warnTelemetryRaw() {
    return s_lastRaw >= s_threshold;
}

/**
 * @brief Phase 1: declares tier gates, optional settings/telemetry, events, and hooks.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK`.
 */
esp_err_t onRegister(pk::PluginContext& ctx) {
    ctx.requireLocalTier(pk::KernelTier::PICO);
    ctx.requireReachableTier(pk::KernelTier::PICO);

    ctx.exposeSetting("Example Sensor", "Analog GPIO Pin", "gpio",
                      pk::SettingType::U8, &s_pin, String(kDefaultSensorPin), 0.0f, 48.0f, true);
    ctx.exposeSetting("Example Sensor", "Poll Interval (ms)", "pollMs",
                      pk::SettingType::U16, &s_pollMs, String(kDefaultPollMs), 50.0f, 60000.0f);
    ctx.exposeSetting("Example Sensor", "High Threshold", "threshold",
                      pk::SettingType::U16, &s_threshold, String(kDefaultThreshold), 0.0f, 4095.0f, true);

    ctx.exposeTelemetry("Example Sensor", "raw", "Raw Reading", getTelemetryRaw, warnTelemetryRaw);
    s_evtHigh = ctx.registerEventEmitter("SENSOR_HIGH");
    ctx.exposeFunction("readNow", hookReadNow);
    return ESP_OK;
}

/**
 * @brief Phase 2 (re-entrant): claims the GPIO pin and starts the sampling timer.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK` on start, or `ESP_FAIL` if claiming or timer creation fails.
 */
esp_err_t onBegin(pk::PluginContext& ctx) {
    s_manifest = ctx.manifest();
    const char* tag = (s_manifest && s_manifest->name) ? s_manifest->name : kDefaultPluginName;

    if (!ctx.claimPin(static_cast<int16_t>(s_pin), "Example Analog Sensor")) {
        kernel.log("ERROR", tag, "Failed to claim GPIO %u", static_cast<unsigned>(s_pin));
        return ESP_FAIL;
    }
    pinMode(s_pin, INPUT);
    s_timer = ctx.everyMs(s_pollMs, onPollTimer);
    if (!s_timer) {
        ctx.releaseAllPins();
        return ESP_FAIL;
    }
    kernel.log("INFO", tag, "Sampling GPIO %u every %u ms",
               static_cast<unsigned>(s_pin), static_cast<unsigned>(s_pollMs));
    return ESP_OK;
}

/**
 * @brief Phase 3 (re-entrant): cancels the timer, releases pins, and clears handles.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK`.
 */
esp_err_t onEnd(pk::PluginContext& ctx) {
    ctx.cancelTimer(s_timer);
    ctx.releaseAllPins();
    s_manifest = nullptr;
    return ESP_OK;
}

} // namespace

DEFINE_PLUGIN(kDefaultPluginName, 3, 0, 0, onRegister, onBegin, onEnd);
```
