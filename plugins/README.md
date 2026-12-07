# Tier 1 Plugin Catalog (`plugins/`)

All plugins in this directory follow the **[PLUGIN_RULES.md](../PLUGIN_RULES.md)** contract:
* **Drop-In Simplicity:** Copy any `.cpp` file into your active kernel sketch folder (`kernels/ESP32_PluginKernel*/`) and compile—zero `#ifdef` branches or core edits required.
* **Automatic Boot Ordering:** On `Edge`, `Lite`, and `Main`, the kernel inspects each plugin's registered capabilities during `initAllPlugins()` and sorts startup automatically (`STORAGE 10` → `LOGGING 20` → `DRIVER 30` → `FEATURE 40` → `INTERFACE 50`).
* **Duplicate Auto-Numbering:** Copy any plugin `.cpp` file twice (e.g., `uart_lite.cpp` + `uart_lite_2.cpp`) to run multiple instances; the kernel automatically suffixes `plugin.name` (`name_2`, `name_3`) before `onRegister` runs.

---

## 1. Core System & Bus Arbiters (`plugins/core/`)

| Plugin File | Auto Boot Tier | Recommended Kernel | Purpose & Exposed Hooks / Events |
| :--- | :--- | :--- | :--- |
| **`storage.cpp`** | `STORAGE (10)` | `Main` | NVS/Flash key-value persistence backing automatic setting load/save (`storage.load`, `storage.save`, `storage.erase`). |
| **`logging.cpp`** | `LOGGING (20)` | `Edge`, `Lite`, `Main` *(Serial sink works on all 5)* | Multi-sink log router (Serial, ring buffer, dynamic severity levels via `logging.addLevel`, `logging.dump`). |
| **`i2c_bus.cpp`** | `DRIVER (30)` | `Edge`, `Lite`, `Main` | Shared `Wire` I2C master arbiter (`sharedBus = true`) with 7-bit address collision tracking (`i2c_bus.claimAddr`, `i2c_bus.lock`, `i2c_bus.unlock`). |
| **`spi_bus.cpp`** | `DRIVER (30)` | `Edge`, `Lite`, `Main` | Shared `SPI` bus arbiter (`sharedBus = true`) with per-transaction mutex locking (`spi_bus.lock`, `spi_bus.unlock`). |

---

## 2. Inter-Node Communication Bridges (`plugins/comms/`)

Aligned 1-to-1 with the **`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`** superset escalation ladder:

| Plugin File | Auto Boot Tier | Recommended Kernel | Purpose & Wire Protocol |
| :--- | :--- | :--- | :--- |
| **`uart_pico.cpp`** | `FEATURE (40)` | **`Pico`** *(or any tier)* | Level 1 pure event bridge (`EVT\|<name>\|<dur>\|<param>`) with `sourceTag` anti-echo filtering and `<plugin>.send` hook. |
| **`uart_nano.cpp`** | `FEATURE (40)` | **`Nano`** *(or higher)* | Level 2 bridge: everything in `uart_pico` **+** executes remote GPIO/command opcodes (`Q`, `P\|`, `W\|`, `A\|`, `R\|`, `D\|`, `C\|`) and exposes `emitEvent` / `emitFault` (`E\|`, `F\|`). |
| **`uart_edge.cpp`** | `FEATURE (40)` | **`Edge`** | Level 3 satellite bridge: everything in `uart_nano` **+** streams full `CAP_*` manifests (`SYNC_CAPS`), applies `SET\|<key>\|<val>`, runs `CALL\|` hooks, and pushes `TEL\|` telemetry. |
| **`uart_lite.cpp`** | `FEATURE (40)` | **`Lite`** | Level 4 autonomous satellite & multi-hop relay bridge: everything in `uart_edge` **+** upstream log streaming (`LOG\|`) and multi-hop frame relay across sibling `uart_lite*` ports. |
| **`uart_hub.cpp`** | `FEATURE (40)` | **`Main`** | Level 5 primary controller federation hub: discovers downstream `CAP_*` and `H\|` nodes, registers remote settings/telemetry in Web UI, syncs `SET\|` changes, and exposes `nanoPinMode` / `nanoDigitalWrite` / `nanoAnalogWrite` / `nanoDigitalRead` / `nanoAnalogRead` / `nanoCmd`. |

---

## 3. Hardware & Sensor Drivers (`plugins/drivers/`)

| Plugin File | Auto Boot Tier | Recommended Kernel | Purpose & Exposed Assets |
| :--- | :--- | :--- | :--- |
| **`mpu6050.cpp`** | `DRIVER (30)` | `Pico`, `Nano`, `Edge`, `Lite`, `Main` | 6-axis IMU accelerometer/gyroscope driver (uses `i2c_bus` if present, or standalone `Wire` on `Pico`/`Nano`); emits `IMU_MOTION` / `IMU_TILT` events and pitch/roll telemetry. |
| **`can_node.cpp`** | `DRIVER (30)` | `Pico`, `Nano`, `Edge`, `Lite`, `Main` | ESP32 TWAI / MCP2515 CAN bus transceiver driver; emits `CAN_RX` events and exposes `<plugin>.sendFrame` hook. |
| **`gpio_input.cpp`** | `DRIVER (30)` | `Pico`, `Nano`, `Edge`, `Lite`, `Main` | Debounced digital button / limit-switch / rotary encoder driver using `postEventFromISR`; emits `BTN_PRESS`, `BTN_HOLD`, `ENC_STEP`. |
| **`relay_out.cpp`** | `FEATURE (40)` | `Nano`, `Edge`, `Lite`, `Main` | Safe digital relay / solenoid / PWM output controller with optional auto-off `durationMs` timer; subscribes to trigger events and exposes `<plugin>.set`. |

---

## 4. Automation & State Machines (`plugins/features/`)

| Plugin File | Auto Boot Tier | Recommended Kernel | Purpose & Exposed Assets |
| :--- | :--- | :--- | :--- |
| **`state_machine.cpp`** | `FEATURE (40)` | `Edge`, `Lite`, `Main` | Deterministic event-driven state machine and safety interlock controller; reacts to sensor/CAN/UART events without blocking Core 1. |
| **`heartbeat.cpp`** | `FEATURE (40)` | `Pico`, `Nano`, `Edge`, `Lite`, `Main` | Periodic status LED blinker and uptime/reset-reason telemetry reporter (`HEARTBEAT` event). |

---

## 5. Network & User Interfaces (`plugins/interfaces/`)

| Plugin File | Auto Boot Tier | Recommended Kernel | Purpose & Exposed Assets |
| :--- | :--- | :--- | :--- |
| **`wifi_manager.cpp`** | `INTERFACE (50)` | `Lite`, `Main` | Station + fallback AP Wi-Fi manager pinned to Core 0; emits `WIFI_CONNECTED` / `WIFI_LOST` and exposes IP/RSSI telemetry. |
| **`web_ui.cpp`** | `INTERFACE (50)` | **`Main`** | Responsive HTTP/WebSocket control panel auto-rendering all local and remote `CAP_SET` settings, `CAP_TEL` telemetry cards, GPIO pin map, and task stack watermarks. |
| **`mqtt_bridge.cpp`** | `INTERFACE (50)` | `Lite`, `Main` | Bidirectional MQTT client publishing local/satellite events and telemetry and accepting remote `SET\|` commands. |
| **`ota_update.cpp`** | `INTERFACE (50)` | `Lite`, `Main` | Over-the-Air firmware update endpoint pinned to Core 0. |

---

## Quick Recipe Guide

* **Single-Sensor Micro-Node (`Pico`):** `ESP32_PluginKernelPico` + `mpu6050.cpp` + `uart_pico.cpp`
* **Remote I/O Expander (`Nano`):** `ESP32_PluginKernalNano` + `uart_nano.cpp` *(controlled directly by `uart_hub.nano*` hooks)*
* **Multi-Sensor Zero-Task Satellite (`Edge`):** `ESP32_PluginKernelEdge` + `i2c_bus.cpp` + `mpu6050.cpp` + `gpio_input.cpp` + `uart_edge.cpp`
* **Autonomous Satellite / Multi-UART Relay (`Lite`):** `ESP32_PluginKernelLite` + `state_machine.cpp` + `uart_lite.cpp` + `uart_lite_2.cpp`
* **Full Primary Controller (`Main`):** `ESP32_PluginKernel` + `storage.cpp` + `logging.cpp` + `uart_hub.cpp` + `wifi_manager.cpp` + `web_ui.cpp`
