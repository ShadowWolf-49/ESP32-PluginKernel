/**
 * @file uart_lite.cpp
 * @brief Ultra-simplistic point-to-point UART event bridge (`uart_lite`).
 *
 * Compiles unchanged across all kernel variants (`Main`, `Lite`, `Edge`, `Nano`, `Pico`).
 * Forwards local kernel events (`EVT|<name>|<durationMs>|<param>`) over hardware UART
 * to a peer running `uart_lite` and injects received events into the local kernel using
 * kernel-level `sourceTag` anti-echo filtering.
 *
 * To run multiple UART links on a relay/hub ESP32, duplicate this file (e.g., `uart_lite_2.cpp`);
 * the kernel automatically suffixes `plugin.name` (`uart_lite_2`) so settings, logs, and
 * `linkTag()` stay completely isolated without needing to edit `kPluginName`.
 */

#include "plugin_kernel.hpp"
#include <HardwareSerial.h>
#include <cstdlib>

namespace {

// ============================================================================
// Plugin Identity & Compile-Time Hardware Configuration
// ============================================================================

constexpr const char* kPluginName     = "uart_lite"; ///< Base plugin identifier (auto-suffixed if duplicated)
constexpr uint8_t     kVerMain        = 1;           ///< Semantic major version
constexpr uint8_t     kVerMinor       = 0;           ///< Semantic minor version
constexpr uint8_t     kVerStep        = 0;           ///< Semantic patch/step version

constexpr uint8_t     kDefaultUartNum = 1;           ///< Hardware UART index (0, 1, or 2)
constexpr uint8_t     kDefaultRxPin   = 16;          ///< Default UART RX GPIO
constexpr uint8_t     kDefaultTxPin   = 17;          ///< Default UART TX GPIO
constexpr uint32_t    kDefaultBaud    = 115200;      ///< Default UART baud rate
constexpr BaseType_t  kTaskCore       = 1;           ///< Preferred FreeRTOS core (clamped safely)
constexpr UBaseType_t kTaskPriority   = 5;           ///< RX worker task priority
constexpr uint32_t    kTaskStack      = 2048;        ///< RX worker stack bytes
constexpr size_t      kLineMax        = 96;          ///< Maximum ASCII line buffer length

/**
 * @brief Minimal runtime state for a single `uart_lite` link.
 */
struct UartLiteState {
    HardwareSerial*   serial          = nullptr;         ///< Active UART peripheral
    SemaphoreHandle_t txMutex         = nullptr;         ///< Thread-safe TX line mutex
    TaskHandle_t      taskHandle      = nullptr;         ///< RX worker task handle
    volatile bool     running         = false;           ///< Worker loop run flag

    bool              enabled         = true;            ///< Runtime enable setting
    uint8_t           uartNum         = kDefaultUartNum; ///< Hardware UART index (0, 1, or 2)
    uint8_t           rxPin           = kDefaultRxPin;   ///< Active RX GPIO pin
    uint8_t           txPin           = kDefaultTxPin;   ///< Active TX GPIO pin
    uint32_t          baud            = kDefaultBaud;    ///< Active UART baud rate

    char              rxBuf[kLineMax] = {};              ///< Incoming line assembly buffer
    size_t            rxLen           = 0;               ///< Current bytes in `rxBuf`
};

/**
 * @brief Returns the singleton `uart_lite` state for this translation unit.
 * @return Reference to `UartLiteState`.
 */
UartLiteState& state() {
    static UartLiteState s;
    return s;
}

/**
 * @brief Computes a non-zero 16-bit anti-echo origin tag unique to `plugin.name`.
 * @return Non-zero 16-bit origin tag (`1..65535`).
 */
uint16_t linkTag() {
    uint16_t h = 0x811Cu;
    for (const char* p = plugin.name; p && *p != '\0'; ++p) {
        h ^= static_cast<uint8_t>(*p);
        h = static_cast<uint16_t>(h * 0x0193u);
    }
    return (h == 0) ? 1u : h;
}

/**
 * @brief Resolves `uartNum` (`0`, `1`, or `2`) to the corresponding `HardwareSerial` instance.
 * @param num Hardware UART number (`0`, `1`, or `2`).
 * @return Pointer to `Serial`, `Serial1`, or `Serial2`.
 */
HardwareSerial* resolveSerial(uint8_t num) {
    if (num == 0) return &Serial;
    if (num == 2) return &Serial2;
    return &Serial1;
}

/**
 * @brief Sends a single newline-terminated ASCII line over UART with mutex protection.
 * @param line Null-terminated line string (without trailing newline).
 */
void sendLine(const char* line) {
    if (!line || line[0] == '\0') return;
    UartLiteState& st = state();
    if (!st.running || st.serial == nullptr) return;

    if (st.txMutex != nullptr) xSemaphoreTake(st.txMutex, portMAX_DELAY);
    st.serial->print(line);
    st.serial->print('\n');
    if (st.txMutex != nullptr) xSemaphoreGive(st.txMutex);
}
// ============================================================================
// Event Forwarding, RX Worker Task & Tier 1 Plugin Lifecycle
// ============================================================================

/**
 * @brief Forwards local or relayed kernel events out this UART port (`EVT|<name>|<dur>|<param>`).
 * @param evt Dispatched kernel event (skipped automatically by kernel if `evt.sourceTag == linkTag()`).
 */
void onLocalEvent(const pk::Event& evt) {
    UartLiteState& st = state();
    if (!st.running) return;

    const char* name = pk::getEventName(evt.id);
    if (!name || name[0] == '\0' || std::strcmp(name, "UNKNOWN") == 0) return;

    char buf[kLineMax];
    std::snprintf(buf, sizeof(buf), "EVT|%s|%lu|%lu",
                  name,
                  static_cast<unsigned long>(evt.durationMs),
                  static_cast<unsigned long>(evt.param));
    sendLine(buf);
}

/**
 * @brief Parses an incoming `EVT|<name>|<dur>|<param>` line and injects it tagged with `linkTag()`.
 * @param line Mutable null-terminated ASCII line buffer.
 */
void handleRxLine(char* line) {
    if (std::strncmp(line, "EVT|", 4) != 0) return;

    char* name = line + 4;
    char* sep1 = std::strchr(name, '|');
    if (!sep1) return;
    *sep1 = '\0';

    char* durStr = sep1 + 1;
    char* sep2 = std::strchr(durStr, '|');
    if (!sep2) return;
    *sep2 = '\0';

    const uint32_t  dur   = static_cast<uint32_t>(std::strtoul(durStr, nullptr, 10));
    const uintptr_t param = static_cast<uintptr_t>(std::strtoul(sep2 + 1, nullptr, 10));

    pk::postEventByName(name, dur, param, linkTag());
}

/**
 * @brief Hook `"<plugin.name>.send"`: transmits a raw null-terminated line out this UART port.
 * @param arg1 `const char*` line pointer.
 * @return `1` if transmitted, `0` otherwise.
 */
uintptr_t hookSend(uintptr_t arg1, uintptr_t) {
    const char* line = reinterpret_cast<const char*>(arg1);
    if (!line || line[0] == '\0') return 0;
    sendLine(line);
    return 1;
}

/**
 * @brief FreeRTOS task reading incoming UART bytes and dispatching complete lines.
 * @param arg Unused task parameter.
 */
void rxTask(void* arg) {
    (void)arg;
    UartLiteState& st = state();

    while (st.running) {
        while (st.serial != nullptr && st.serial->available() > 0) {
            const int ch = st.serial->read();
            if (ch < 0) break;
            if (ch == '\r') continue;
            if (ch == '\n') {
                st.rxBuf[st.rxLen] = '\0';
                if (st.rxLen > 0) {
                    handleRxLine(st.rxBuf);
                    st.rxLen = 0;
                }
            } else if (st.rxLen < sizeof(st.rxBuf) - 1) {
                st.rxBuf[st.rxLen++] = static_cast<char>(ch);
            } else {
                st.rxLen = 0;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    st.taskHandle = nullptr;
    vTaskDelete(nullptr);
}

/**
 * @brief Phase 1 (`onRegister`): exposes settings, raw send hook, and tagged wildcard event forwarder.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` on successful registration.
 */
esp_err_t onRegister(pk::PluginContext& ctx) {
    UartLiteState& st = state();

    ctx.exposeSetting(plugin.name, "Enable UART Lite", "enabled",
                      pk::SettingType::BOOL, &st.enabled, "1");
    ctx.exposeSetting(plugin.name, "UART Port (0, 1, or 2)", "uartNum",
                      pk::SettingType::U8, &st.uartNum, String(kDefaultUartNum), 0, 2);
    ctx.exposeSetting(plugin.name, "RX GPIO", "rxPin",
                      pk::SettingType::U8, &st.rxPin, String(kDefaultRxPin), 0, 48);
    ctx.exposeSetting(plugin.name, "TX GPIO", "txPin",
                      pk::SettingType::U8, &st.txPin, String(kDefaultTxPin), 0, 48);
    ctx.exposeSetting(plugin.name, "Baud Rate", "baud",
                      pk::SettingType::U32, &st.baud, String(kDefaultBaud), 9600, 2000000);

    ctx.exposeFunction("send", &hookSend);
    ctx.subscribeAllEvents(&onLocalEvent, linkTag());
    return ESP_OK;
}

/**
 * @brief Phase 2 (`onBegin`): claims RX/TX pins, opens HardwareSerial, and starts `rxTask`.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` if started or disabled, `ESP_ERR_INVALID_STATE` on pin conflict.
 */
esp_err_t onBegin(pk::PluginContext& ctx) {
    UartLiteState& st = state();
    if (!st.enabled) return ESP_OK;

    const int16_t rxGpio = static_cast<int16_t>(st.rxPin);
    const int16_t txGpio = static_cast<int16_t>(st.txPin);
    if (!ctx.claimPin(rxGpio, "UART Lite RX", false) ||
        !ctx.claimPin(txGpio, "UART Lite TX", false)) {
        ctx.releaseAllPins();
        return ESP_ERR_INVALID_STATE;
    }

    if (st.txMutex == nullptr) {
        st.txMutex = xSemaphoreCreateMutex();
    }

    st.serial = resolveSerial(st.uartNum);
    st.serial->begin(st.baud, SERIAL_8N1, rxGpio, txGpio);
    st.running = true;

    const BaseType_t core = kernel.resolveCore(kTaskCore);
    xTaskCreatePinnedToCore(&rxTask, plugin.name, kTaskStack,
                            nullptr, kTaskPriority, &st.taskHandle, core);
    ctx.registerTaskStack(plugin.name, core, st.taskHandle);

    kernel.log("INFO", plugin.name) << "Started UART" << st.uartNum
                                    << " RX=" << st.rxPin << " TX=" << st.txPin
                                    << " @ " << st.baud;
    return ESP_OK;
}

/**
 * @brief Phase 3 (`onEnd`): stops `rxTask`, closes UART, and releases claimed pins.
 * @param ctx Plugin capability context.
 * @return `ESP_OK` on clean shutdown.
 */
esp_err_t onEnd(pk::PluginContext& ctx) {
    UartLiteState& st = state();
    st.running = false;

    for (int i = 0; i < 20 && st.taskHandle != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (st.serial != nullptr) {
        st.serial->end();
        st.serial = nullptr;
    }
    ctx.releaseAllPins();
    return ESP_OK;
}

} // namespace

DEFINE_PLUGIN(kPluginName, kVerMain, kVerMinor, kVerStep, onRegister, onBegin, onEnd);
