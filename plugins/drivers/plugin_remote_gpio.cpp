/**
 * @file plugin_remote_gpio.cpp
 * @brief Save 3 plugin handling remote GPIO opcodes (`P|`, `W|`, `A|`, `R|`, `D|`).
 *
 * @details
 * Moved out of `plugin_kernel_pico.cpp` so wire commands cannot bypass `Edge` pin claims:
 * - Defaults to `PICO` for both `minLocalTier` and `minReachableTier` (runs on any board).
 * - Exposes `"remote_gpio.line"` (`arg1 = const char* line`, `arg2 = pk::CapabilitySinkFn`).
 * - Claims each touched GPIO via `PluginContext::claimPin(...)` and releases all on `end()`.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS** — Edit claim limits, labels, and hook name here.
 * - **SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS** — None; plugins never patch
 *   `KernelOps` or `ContextOps`.
 * - **SECTION 3: NEW CAPABILITIES ADDED HERE** — Local state, claim guard, opcode parser,
 *   and re-entrant 3-phase lifecycle.
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS (Edit These Defaults If Desired)
// ============================================================================

/** @brief Maximum distinct GPIOs this plugin may hold at the same time. */
constexpr size_t      kMaxRemoteGpioClaims = 8;

/** @brief Diagnostic purpose label passed to `ctx.claimPin(...)` on `Edge`+. */
constexpr const char* kRemoteGpioPurpose   = "remote_gpio";

/** @brief Hook name called by transport plugins for `P|`, `W|`, `A|`, `R|`, and `D|`. */
constexpr const char* kRemoteGpioHookName  = "remote_gpio.line";

/** @brief Buffer size for `V|<pin>|<val>` replies emitted by `R|` and `D|`. */
constexpr size_t      kRemoteGpioReplyLen  = 24;

} // namespace
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS
// ============================================================================

/**
 * @note Intentionally empty. Only contiguous kernel tiers (`nano`..`hub`) call
 *       `replaceOp(...)`. Core keeps `Q` and `C|`; this plugin adds GPIO opcodes
 *       through a normal `ownerIdx`-gated hook instead of replacing `handleRemoteLine`.
 */

} // namespace
namespace {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED HERE (State, Claim Guard, Parser, Lifecycle)
// ============================================================================

/** @brief Active manifest pointer captured in `begin(ctx)` and cleared in `end(ctx)`. */
pk::PluginManifest* s_manifest = nullptr;

/** @brief GPIOs currently claimed by this plugin (`-1` = unused slot). */
int16_t s_claimed[kMaxRemoteGpioClaims] = {};

/**
 * @brief Marks every local claim slot unused (`-1`).
 * @details Safe even when `kMaxRemoteGpioClaims` is edited in Section 1.
 */
void clearClaimedSlots() {
    for (int16_t& pin : s_claimed) {
        pin = -1;
    }
}
namespace {

/**
 * @brief Validates `gpio` and claims it once before touching Arduino pin functions.
 * @param ctx Active plugin capability handle.
 * @param gpio Physical GPIO pin number.
 * @param needsOutput True for `OUTPUT`, `digitalWrite`, or `analogWrite`.
 * @return True if valid and owned by this plugin; false if invalid, busy, or full.
 */
bool ensureClaimed(pk::PluginContext& ctx, int16_t gpio, bool needsOutput) {
    if (!pk::isValidGpio(gpio, needsOutput)) return false;

    for (int16_t pin : s_claimed) {
        if (pin == gpio) return true;
    }

    int freeIdx = -1;
    for (size_t i = 0; i < kMaxRemoteGpioClaims; ++i) {
        if (s_claimed[i] < 0) {
            freeIdx = static_cast<int>(i);
            break;
        }
    }
    if (freeIdx < 0) {
        kernel.log("WARN", kRemoteGpioPurpose, "Claim limit reached (%u)",
                   static_cast<unsigned>(kMaxRemoteGpioClaims));
        return false;
    }

    if (!ctx.claimPin(gpio, kRemoteGpioPurpose, false)) {
        kernel.log("WARN", kRemoteGpioPurpose, "GPIO %d busy", static_cast<int>(gpio));
        return false;
    }

    s_claimed[freeIdx] = gpio;
    return true;
}

} // namespace

} // namespace
namespace {

/**
 * @brief Executes one remote GPIO opcode (`P|`, `W|`, `A|`, `R|`, `D|`).
 * @details Gated automatically by `ownerIdx`: unreachable while this plugin is stopped.
 * @param arg1 Pointer to a null-terminated `const char*` line.
 * @param arg2 Optional `pk::CapabilitySinkFn` for `V|<pin>|<val>` replies (`R|` and `D|`).
 * @return `1` if handled; `0` if malformed, unsupported, or blocked by pin ownership.
 */
uintptr_t handleRemoteGpioHook(uintptr_t arg1, uintptr_t arg2) {
    const char* line = reinterpret_cast<const char*>(arg1);
    auto sink        = reinterpret_cast<pk::CapabilitySinkFn>(arg2);
    if (!s_manifest || !line || !line[0] || line[1] != '|') return 0;

    const char op      = line[0];
    char* endPtr       = nullptr;
    const long rawPin  = std::strtol(line + 2, &endPtr, 10);
    const int16_t gpio = static_cast<int16_t>(rawPin);
    pk::PluginContext ctx(s_manifest);

    switch (op) {
        case 'P': {
            if (!endPtr || *endPtr != '|') return 0;
            const long mode = std::strtol(endPtr + 1, nullptr, 10);
            if (!ensureClaimed(ctx, gpio, mode == 1)) return 0;
            const uint8_t pin = static_cast<uint8_t>(gpio);
            if (mode == 1) pinMode(pin, OUTPUT);
            else if (mode == 2) pinMode(pin, INPUT_PULLUP);
            else if (mode == 3) pinMode(pin, INPUT_PULLDOWN);
            else pinMode(pin, INPUT);
            return 1;
        }
        case 'W': {
            if (!endPtr || *endPtr != '|') return 0;
            const long val = std::strtol(endPtr + 1, nullptr, 10);
            if (!ensureClaimed(ctx, gpio, true)) return 0;
            digitalWrite(static_cast<uint8_t>(gpio), val ? HIGH : LOW);
            return 1;
        }
        case 'A': {
            if (!endPtr || *endPtr != '|') return 0;
            const long duty = std::strtol(endPtr + 1, nullptr, 10);
            if (!ensureClaimed(ctx, gpio, true)) return 0;
            analogWrite(static_cast<uint8_t>(gpio), static_cast<int>(duty));
            return 1;
        }
        case 'R': {
            if (!ensureClaimed(ctx, gpio, false)) return 0;
            if (sink) {
                char out[kRemoteGpioReplyLen];
                std::snprintf(out, sizeof(out), "V|%ld|%d",
                              rawPin, digitalRead(static_cast<uint8_t>(gpio)));
                sink(out);
            }
            return 1;
        }
        case 'D': {
            if (!ensureClaimed(ctx, gpio, false)) return 0;
            if (sink) {
                char out[kRemoteGpioReplyLen];
                std::snprintf(out, sizeof(out), "V|%ld|%d",
                              rawPin, analogRead(static_cast<uint8_t>(gpio)));
                sink(out);
            }
            return 1;
        }
        default:
            return 0;
    }
}

} // namespace
namespace {

/**
 * @brief Phase 1: exposes the opcode hook once at boot.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK` on success; `ESP_FAIL` if the hook table is full.
 */
esp_err_t remoteGpioRegister(pk::PluginContext& ctx) {
    return ctx.exposeFunction(kRemoteGpioHookName, &handleRemoteGpioHook) ? ESP_OK : ESP_FAIL;
}

/**
 * @brief Phase 2 (re-entrant): resets local claim slots and stores the manifest handle.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK` when `ctx.manifest()` is non-null.
 */
esp_err_t remoteGpioBegin(pk::PluginContext& ctx) {
    clearClaimedSlots();
    s_manifest = ctx.manifest();
    return s_manifest ? ESP_OK : ESP_FAIL;
}

/**
 * @brief Phase 3 (re-entrant): releases claimed pins and clears local state.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK`.
 */
esp_err_t remoteGpioEnd(pk::PluginContext& ctx) {
    ctx.releaseAllPins();
    clearClaimedSlots();
    s_manifest = nullptr;
    return ESP_OK;
}

} // namespace

DEFINE_PLUGIN("remote_gpio", 3, 0, 0, remoteGpioRegister, remoteGpioBegin, remoteGpioEnd);
