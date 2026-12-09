/**
 * @file plugin_uart.cpp
 * @brief Save 3 point-to-point UART transport plugin.
 *
 * @details
 * Works on any tier (`Pico` through `Hub`) with no `#ifdef` tier forks:
 * - Includes only `"plugin_kernel.hpp"` and declares `ctx.dependsOn("pk_wire")`.
 * - Exposes `uart_down.<kUartLinkSlot>` so upstream `@hop` return frames pop one hop at a time.
 * - Parses peer tier from `H|...|tier` or `CAP_NODE|...|tier` and calls `reportNetworkTier(...)`.
 * - Runs core `Q` / `C|` first, then `remote_gpio.line`, then relays unhandled frames upstream
 *   only when `kUartIsUpstreamLink == true` (leave `false` between equal `Pico` peers).
 * - Drains `kernel.reconcile()` in task context, never inside an ISR.
 *
 * File Organization (Designed for Easy Learning):
 * - **SECTION 1: USER-CONFIGURABLE SETTINGS** — Edit pins, baud rate, link ID, and lease timeout.
 * - **SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS** — None; plugins never patch
 *   `KernelOps` or `ContextOps`.
 * - **SECTION 3: NEW CAPABILITIES ADDED HERE** — Framing, `@hop` return routing, handshake
 *   parsing, upstream relay, worker task, and re-entrant 3-phase lifecycle.
 */

#include "plugin_kernel.hpp"
#include <cstdlib>

namespace {

// ============================================================================
// SECTION 1: USER-CONFIGURABLE SETTINGS (Edit These Defaults If Desired)
// ============================================================================

/** @brief Hardware UART port (`Serial1` or `Serial2`; avoid `Serial0` if used for USB logs). */
HardwareSerial&       kUartPort           = Serial1;
/** @brief Baud rate shared by both ends of the wire. */
constexpr uint32_t    kUartBaud           = 115200;
/** @brief ESP32 RX GPIO pin (`-1` keeps the core's default pin). */
constexpr int8_t      kUartRxPin          = 16;
/** @brief ESP32 TX GPIO pin (`-1` keeps the core's default pin). */
constexpr int8_t      kUartTxPin          = 17;

/** @brief Unique per-link slot used by `pk::pushHop(...)` and `uart_down.<slot>`. */
constexpr uint8_t     kUartLinkSlot       = 1;
/** @brief Short address text combined with `"uart"` into a `ChildId` (`"uart_1"`). */
constexpr const char* kUartPeerAddr       = "1";
/** @brief Set `true` only when this wire leads toward a higher tier (never Pico <-> Pico). */
constexpr bool        kUartIsUpstreamLink = false;
/** @brief Silent-link timeout (ms) before clearing `networkTier()` back to `0`. */
constexpr uint32_t    kUartPeerLeaseMs    = 15000;

/** @brief Worker task stack size in bytes. */
constexpr uint32_t    kUartTaskStack      = 3072;
/** @brief Worker task FreeRTOS priority. */
constexpr UBaseType_t kUartTaskPrio       = 4;
/** @brief Poll interval (ms) between RX drains and lease checks. */
constexpr uint32_t    kUartPollMs         = 10;

} // namespace
namespace {

// ============================================================================
// SECTION 2: OVERRIDES OF EARLIER TIER FUNCTIONS
// ============================================================================

/**
 * @note Intentionally empty. Only contiguous kernel tiers (`nano`..`hub`) call
 *       `replaceOp(...)`. Transports plug into `setUpstreamRelay(...)`,
 *       `reportNetworkTier(...)`, and `handleRemoteLine(...)`.
 */

} // namespace
namespace {

// ============================================================================
// SECTION 3: NEW CAPABILITIES ADDED HERE (Framing, Handshake, Task, Lifecycle)
// ============================================================================

volatile bool s_running                  = false;
TaskHandle_t  s_task                     = nullptr;
char          s_rxBuf[pk::kRelayLineLen] = {};
size_t        s_rxLen                    = 0;
uint64_t      s_lastRxMs                 = 0;
bool          s_peerAlive                = false;
pk::ChildId   s_peerChild                = {};
char          s_downHookName[20]         = {};

/** @brief Monotonic uptime in milliseconds (`esp_timer_get_time() / 1000`). */
uint64_t uartUptimeMs() {
    return static_cast<uint64_t>(esp_timer_get_time() / 1000LL);
}

/**
 * @brief Sends one `\n`-terminated line over `kUartPort`.
 * @param line Null-terminated payload without trailing newline.
 */
void uartSendLine(const char* line) {
    if (!s_running || !line || !line[0]) return;
    kUartPort.print(line);
    kUartPort.print('\n');
}

} // namespace
namespace {

/**
 * @brief Pushes `frame.fromLink` onto `frame.line` and writes it upstream.
 * @details Registered only when `kUartIsUpstreamLink == true`.
 * @param frame Raw one-hop relay frame from `pk::relayToUpstream(...)`.
 * @return `HANDLED_UPSTREAM` when sent; `NO_UPSTREAM`, `HOP_LIMIT`, or `REJECTED` otherwise.
 */
pk::RelayStatus uartRelayUpstream(const pk::RelayFrame& frame) {
    if (!s_running || !s_peerAlive) return pk::RelayStatus::NO_UPSTREAM;
    if (frame.hopsLeft == 0) return pk::RelayStatus::HOP_LIMIT;

    char routed[pk::kRelayLineLen];
    if (!pk::pushHop(frame.fromLink, frame.line, routed, sizeof(routed))) {
        return pk::RelayStatus::REJECTED;
    }
    uartSendLine(routed);
    return pk::RelayStatus::HANDLED_UPSTREAM;
}

/**
 * @brief Writes a return-path payload out this link (`arg1 = const char* line`).
 * @param arg1 Null-terminated line with one `@<link>` hop already stripped.
 * @param arg2 Unused.
 * @return `1` if sent; `0` if link is stopped or `line` is empty.
 */
uintptr_t uartSendDownstreamHook(uintptr_t arg1, uintptr_t arg2) {
    (void)arg2;
    const char* line = reinterpret_cast<const char*>(arg1);
    if (!s_running || !line || !line[0]) return 0;
    uartSendLine(line);
    return 1;
}

/**
 * @brief Formats `"uart_down.<kUartLinkSlot>"` into `out`.
 * @param out Destination buffer.
 * @param outLen Size of `out` in bytes.
 */
void formatDownstreamHookName(char* out, size_t outLen) {
    std::snprintf(out, outLen, "uart_down.%u", static_cast<unsigned>(kUartLinkSlot));
}

} // namespace
namespace {

/**
 * @brief Extracts the trailing `|<tier>` field from `H|...` or `CAP_NODE|...`.
 * @param line Incoming handshake line.
 * @param outTier Receives normalized `KernelTier` (`PICO`..`HUB`).
 * @return True if `line` carried a tier field.
 */
bool parsePeerTier(const char* line, pk::KernelTier& outTier) {
    if (!line) return false;
    const bool isHello = (std::strncmp(line, "H|", 2) == 0);
    const bool isCap   = (std::strncmp(line, "CAP_NODE|", 9) == 0);
    if (!isHello && !isCap) return false;

    const char* lastBar = std::strrchr(line, '|');
    if (!lastBar || lastBar[1] == '\0') return false;
    const long raw = std::strtol(lastBar + 1, nullptr, 10);
    if (raw < 1 || raw > 5) return false;

    outTier = pk::normalizeTier(static_cast<pk::KernelTier>(raw));
    return true;
}

} // namespace
namespace {

/**
 * @brief Routes one complete line received from `kUartPort`.
 * @details Order: `@hop` return -> lease refresh -> handshake -> `Q`/`C|` -> `remote_gpio` -> relay.
 * @param line Null-terminated line with `\r` and `\n` stripped.
 */
void handleIncomingLine(const char* line) {
    if (!line || !line[0]) return;
    s_lastRxMs  = uartUptimeMs();
    s_peerAlive = true;

    if (line[0] == '@') {
        uint8_t nextLink = 0;
        char nextLine[pk::kRelayLineLen];
        if (!pk::popHop(line, nextLink, nextLine, sizeof(nextLine))) {
            kernel.log("WARN", "uart", "Malformed @hop frame");
            return;
        }
        char hookName[20];
        std::snprintf(hookName, sizeof(hookName), "uart_down.%u", static_cast<unsigned>(nextLink));
        if (pk::callFunction(hookName, reinterpret_cast<uintptr_t>(nextLine), 0, 0) == 0) {
            kernel.log("WARN", "uart", "No downstream link %u", static_cast<unsigned>(nextLink));
        }
        return;
    }

    if (s_peerChild.valid()) {
        pk::touchRemoteChild(s_peerChild); // no-op below Hub
    }

    pk::KernelTier peerTier = pk::KernelTier::PICO;
    if (parsePeerTier(line, peerTier)) {
        pk::reportNetworkTier(peerTier);
        return;
    }

    if (pk::handleRemoteLine(line, &uartSendLine)) return;

    if (pk::callFunction("remote_gpio.line",
                         reinterpret_cast<uintptr_t>(line),
                         reinterpret_cast<uintptr_t>(&uartSendLine), 0) != 0) {
        return;
    }

    pk::relayToUpstream(kUartLinkSlot, line);
}

} // namespace
namespace {

/**
 * @brief Drains UART bytes, expires silent peers, and runs `kernel.reconcile()`.
 * @param arg Unused task parameter (`nullptr`).
 */
void uartWorkerTask(void* arg) {
    (void)arg;
    while (s_running) {
        while (kUartPort.available() > 0) {
            const int ch = kUartPort.read();
            if (ch < 0 || ch == '\r') continue;
            if (ch == '\n') {
                s_rxBuf[s_rxLen] = '\0';
                handleIncomingLine(s_rxBuf);
                s_rxLen = 0;
                continue;
            }
            if (s_rxLen + 1 < sizeof(s_rxBuf)) {
                s_rxBuf[s_rxLen++] = static_cast<char>(ch);
            } else {
                s_rxLen = 0;
                kernel.log("WARN", "uart", "RX line overflow; dropped");
            }
        }

        if (s_peerAlive && (uartUptimeMs() - s_lastRxMs) > kUartPeerLeaseMs) {
            s_peerAlive = false;
            pk::reportNetworkTier(static_cast<pk::KernelTier>(0));
            if (s_peerChild.valid()) pk::markChildStale(s_peerChild);
        }

        kernel.reconcile();
        vTaskDelay(pdMS_TO_TICKS(kUartPollMs));
    }

    s_task = nullptr;
    vTaskDelete(nullptr);
}

} // namespace
namespace {

/**
 * @brief Phase 1: requires `"pk_wire"`, exposes `uart_down.<slot>`, builds `ChildId`.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK` on success; `ESP_FAIL` if hook table is full or `ChildId` is invalid.
 */
esp_err_t uartRegister(pk::PluginContext& ctx) {
    ctx.dependsOn("pk_wire");
    formatDownstreamHookName(s_downHookName, sizeof(s_downHookName));
    if (!ctx.exposeFunction(s_downHookName, &uartSendDownstreamHook)) return ESP_FAIL;
    return pk::makeChildId("uart", kUartPeerAddr, s_peerChild) ? ESP_OK : ESP_FAIL;
}

/**
 * @brief Phase 2 (re-entrant): claims UART pins, opens port, and starts worker task.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK` on success; `ESP_FAIL` if pins are busy or task creation fails.
 */
esp_err_t uartBegin(pk::PluginContext& ctx) {
    if (kUartRxPin >= 0 && !ctx.claimPin(kUartRxPin, "uart_rx", false)) return ESP_FAIL;
    if (kUartTxPin >= 0 && !ctx.claimPin(kUartTxPin, "uart_tx", false)) {
        ctx.releaseAllPins();
        return ESP_FAIL;
    }

    kUartPort.begin(kUartBaud, SERIAL_8N1, kUartRxPin, kUartTxPin);
    s_rxLen     = 0;
    s_lastRxMs  = uartUptimeMs();
    s_peerAlive = false;
    s_running   = true;

    if (kUartIsUpstreamLink) {
        pk::setUpstreamRelay(&uartRelayUpstream);
    }

    if (!ctx.spawnTask(uartWorkerTask, kUartTaskStack, kUartTaskPrio, &s_task)) {
        if (kUartIsUpstreamLink) pk::setUpstreamRelay(nullptr);
        s_running = false;
        kUartPort.end();
        ctx.releaseAllPins();
        return ESP_FAIL;
    }

    uartSendLine("Q");
    return ESP_OK;
}

/**
 * @brief Phase 3 (re-entrant): detaches relay, stops worker, closes port, releases pins.
 * @param ctx Plugin capability handle.
 * @return `ESP_OK`.
 */
esp_err_t uartEnd(pk::PluginContext& ctx) {
    if (kUartIsUpstreamLink) pk::setUpstreamRelay(nullptr);
    s_running   = false;
    s_peerAlive = false;
    vTaskDelay(pdMS_TO_TICKS(kUartPollMs * 2));
    ctx.stopTask(s_task);
    kUartPort.end();
    ctx.releaseAllPins();
    return ESP_OK;
}

} // namespace

DEFINE_PLUGIN("uart", 3, 0, 0, uartRegister, uartBegin, uartEnd);
