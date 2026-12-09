/**
 * @file pk_wire.cpp
 * @brief Save 3 core extension (`"pk_wire"`) for `E|`, `F|`, and `@hop` framing.
 *
 * @details
 * Implements the `pk::emitEventFrame`, `pk::emitFaultFrame`, `pk::pushHop`, and `pk::popHop`
 * declarations in `plugin_kernel.hpp`:
 * - Uses `1` `kMaxKernelExts` slot (`0` `kMaxPlugins` slots, `0` `kMaxHooks` slots).
 * - Plugins include only `"plugin_kernel.hpp"` and declare `ctx.dependsOn("pk_wire")`.
 * - `pushHop` prepends a downstream `fromLink` moving upstream (`@2|...` -> `@1.2|...`).
 * - `popHop` strips one hop moving downstream so small nodes need no route table.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS** — Edit buffer and hop limits here.
 * - **SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS** — None; core extensions never
 *   patch `KernelOps` or `ContextOps`.
 * - **SECTION 3: NEW CAPABILITIES ADDED HERE** — Numeric emitters, `@hop` helpers, and
 *   extension registration.
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS (Edit These Defaults If Desired)
// ============================================================================

/** @brief Fixed buffer size in bytes for `E|<id>|<val>` and `F|<code>|<arg>` frames. */
constexpr size_t        kWireNumericFrameLen = 28;

/** @brief Highest downstream `fromLink` slot accepted inside `@<link>` prefixes. */
constexpr unsigned long kWireMaxHopLink      = 255UL;

} // namespace
namespace pk {

// ============================================================================
// SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS
// ============================================================================

/**
 * @note Intentionally empty. Only contiguous kernel tiers (`nano`..`hub`) call
 *       `replaceOp(...)`. Core extensions add capabilities beside the base tables.
 */

} // namespace pk
namespace pk {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED HERE (`E|`, `F|`, and `@hop` Framing)
// ============================================================================

/**
 * @brief Formats and sends `E|<evtId>|<val>` (default `val = 0` is in `plugin_kernel.hpp`).
 * @param sink Line output callback provided by the active transport plugin.
 * @param evtId Numeric event identifier.
 * @param val Signed 32-bit value associated with the event.
 */
void emitEventFrame(CapabilitySinkFn sink, uint16_t evtId, int32_t val) {
    if (!sink) return;
    char out[kWireNumericFrameLen];
    std::snprintf(out, sizeof(out), "E|%u|%ld",
                  static_cast<unsigned>(evtId), static_cast<long>(val));
    sink(out);
}

/**
 * @brief Formats and sends `F|<faultCode>|<arg>` (default `arg = 0` is in `plugin_kernel.hpp`).
 * @param sink Line output callback provided by the active transport plugin.
 * @param faultCode Numeric fault identifier.
 * @param arg Optional signed 32-bit diagnostic value.
 */
void emitFaultFrame(CapabilitySinkFn sink, uint16_t faultCode, int32_t arg) {
    if (!sink) return;
    char out[kWireNumericFrameLen];
    std::snprintf(out, sizeof(out), "F|%u|%ld",
                  static_cast<unsigned>(faultCode), static_cast<long>(arg));
    sink(out);
}

} // namespace pk
namespace pk {

/**
 * @brief Prepends `fromLink` onto `line` as traffic moves upstream.
 * @details
 * - `"CAP_END"` becomes `"@2|CAP_END"`.
 * - `"@2|CAP_END"` becomes `"@1.2|CAP_END"`.
 * @param fromLink Transport-local downstream slot (`0..255`).
 * @param line Incoming payload with or without an existing `@...|` prefix.
 * @param out Destination buffer.
 * @param outLen Size of `out` in bytes.
 * @return True if formatted without truncation; false on invalid input or overflow.
 */
bool pushHop(uint8_t fromLink, const char* line, char* out, size_t outLen) {
    if (!line || !line[0] || !out || outLen == 0) return false;
    int n = 0;
    if (line[0] == '@') {
        n = std::snprintf(out, outLen, "@%u.%s", static_cast<unsigned>(fromLink), line + 1);
    } else {
        n = std::snprintf(out, outLen, "@%u|%s", static_cast<unsigned>(fromLink), line);
    }
    return (n > 0) && (static_cast<size_t>(n) < outLen);
}

} // namespace pk
namespace pk {

/**
 * @brief Strips the outermost hop from `@<link>.<rest>|<payload>` or `@<link>|<payload>`.
 * @details Used on the return path so `Pico` and `Nano` need no downstream route table.
 * @param line Routed line arriving from upstream.
 * @param outLink Receives the downstream `fromLink` slot to write to.
 * @param outRest Receives the remaining line (keeps `@<rest>|...` if more hops remain).
 * @param outRestLen Size of `outRest` in bytes.
 * @return True if `line` had a valid `@` hop prefix and fit in `outRest`.
 */
bool popHop(const char* line, uint8_t& outLink, char* outRest, size_t outRestLen) {
    if (!line || line[0] != '@' || !outRest || outRestLen == 0) return false;
    char* endPtr = nullptr;
    const unsigned long link = std::strtoul(line + 1, &endPtr, 10);
    if (!endPtr || endPtr == (line + 1) || link > kWireMaxHopLink) return false;

    outLink = static_cast<uint8_t>(link);
    int n = 0;
    if (*endPtr == '.') {
        n = std::snprintf(outRest, outRestLen, "@%s", endPtr + 1);
    } else if (*endPtr == '|') {
        n = std::snprintf(outRest, outRestLen, "%s", endPtr + 1);
    } else {
        return false;
    }
    return (n > 0) && (static_cast<size_t>(n) < outRestLen);
}

} // namespace pk

DEFINE_CORE_EXTENSION(kPkWireExt, "pk_wire", "pico", nullptr, nullptr, nullptr);
