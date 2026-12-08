# Hardware & ESP32 Board Selection Guide

`ESP32-PluginKernel` compiles across modern ESP32 silicon families without `#ifdef` board hacks. CPU core clamping and GPIO validation adapt to the target chip, while UART port selection stays in plugin config (or an optional board helper) rather than inside core.

---

## 1. Which Board Should I Use for Each Kernel Tier?

Tiers are contiguous (`pico -> nano -> edge -> lite -> hub`): skipping a lower tier below a higher tier fails at compile time (`static_assert`).

| Kernel Tier | Required Files | Best-Match ESP32 Board(s) | Runner-Up / Compatible Boards | Why This Pairing Works |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 1: `Pico`** *(Base)* | `plugin_kernel.hpp`<br>`plugin_kernel_pico.cpp` | **ESP32-C3 SuperMini**<br>**ESP32-H2 DevKit** | ESP32-C2, ESP32-S2 Mini, Classic ESP32 | Lean static footprint (~1.1 KB estimated kernel RAM); runs standalone or peer-to-peer (`Pico <-> Pico`) with FNV-1a events and `6` static boot log lines. |
| **Tier 2: `Nano`** | + `plugin_kernel_nano.cpp` | **ESP32-C3 SuperMini**<br>**ESP32-C6 DevKitC-1** | ESP32-H2, ESP32-S2, Classic ESP32 | Adds `remoteOnly` `EventId` flags (`8`), lazy shared-bus GPIO mutexes (`4`), and tracked pin ISRs (`4`) while keeping `kMaxPins == 0`. |
| **Tier 3: `Edge`** | + `plugin_kernel_edge.cpp` | **ESP32-C6 DevKitC-1**<br>**ESP32-S2 Mini / Saola** | ESP32-C3, ESP32-WROOM-32E, ESP32-S3 | Zero kernel FreeRTOS tasks (`0`, synchronous events) with `20`-pin arbitration, `24` named events, `24` local settings, `16` telemetry items, and `CAP_*`. |
| **Tier 4: `Lite`** | + `plugin_kernel_lite.cpp` | **ESP32-WROOM-32E**<br>**ESP32-S3 (No PSRAM / N8)** | ESP32-C6, ESP32-S2, ESP32-WROVER-E | Runs `pk_lite_evt` (`24`-slot queue + `IRAM_ATTR` `postEventFromISR`) on Core `1` and opportunistic `storage.load` (once) / `storage.save` hooks without needing `Hub`. |
| **Tier 5: `Hub`** | + `plugin_kernel_hub.cpp` | **ESP32-S3 (`N8R2` or `N16R8`)**<br>**ESP32-WROVER-E** | ESP32-WROOM-32E *(smaller fleets)* | Dual cores + PSRAM handle UI/network plugins alongside `16` remote `ChildId` leases, `48` remote settings, `48` remote telemetry items, and `12` task stack watermarks. |

> **Shortcut:**
> * **One board that runs all 5 tiers:** **ESP32-S3 DevKit (`N8R2` or `N16R8`)**.
> * **Low-cost leaf or field nodes:** **ESP32-C3 SuperMini** (`Pico` / `Nano`) or **ESP32-C6 DevKitC-1** (`Edge` / `Lite`).
> * **Need more fleet capacity than one `Hub`?** Add a second `Hub` and partition children by `ChildId` (`isLocalHubOwner(...)`) instead of pooling local tables.

---

## 2. ESP32 Chip Family Comparison (Hardware Specs)

| ESP32 Chip Family | CPU Cores & Architecture | Typical SRAM / PSRAM | Wireless Radios | Recommended Kernel Tier(s) | Hardware Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **ESP32-S3** *(DevKitC-1, N8R2 / N16R8)* | Dual-Core Xtensa LX7 (240 MHz) | 512 KB SRAM + 2–8 MB PSRAM | Wi-Fi 4 + BLE 5 | **`Hub` (Tier 5)** or **`Lite` (Tier 4)** | Native USB + 3 UARTs + PSRAM headroom for UI plugins and multiple transports. |
| **ESP32-WROVER-E** *(Classic ESP32 + PSRAM)* | Dual-Core Xtensa LX6 (240 MHz) | 520 KB SRAM + 4–8 MB PSRAM | Wi-Fi 4 + Classic BT / BLE | **`Hub` (Tier 5)** or **`Lite` (Tier 4)** | `GPIO 16–17` are used by PSRAM; `GPIO 34–39` are input-only. |
| **ESP32-WROOM-32E** *(Classic ESP32)* | Dual-Core Xtensa LX6 (240 MHz) | 520 KB SRAM (No PSRAM) | Wi-Fi 4 + Classic BT / BLE | **`Lite` (Tier 4)** or **`Hub` (Tier 5)** | Good fit for `Lite` standalone nodes (with NVS hooks) and modest `Hub` setups. |
| **ESP32-C6** *(DevKitC-1)* | Single-Core RISC-V (160 MHz) | 512 KB SRAM | Wi-Fi 6 + BLE 5 + Thread/Zigbee | **`Edge` (Tier 3)** or **`Lite` (Tier 4)** | Generous SRAM for multi-sensor `Edge` nodes. |
| **ESP32-C3** *(SuperMini / DevKitM-1)* | Single-Core RISC-V (160 MHz) | 400 KB SRAM | Wi-Fi 4 + BLE 5 | **`Pico` (Tier 1)**, **`Nano` (Tier 2)**, or **`Edge` (Tier 3)** | Low-cost leaf or field node; ESP-NOW works well for small peer sets. |
| **ESP32-S2** *(S2 Mini / Saola)* | Single-Core Xtensa LX7 (240 MHz) | 320 KB SRAM (+ optional PSRAM) | Wi-Fi 4 (No Bluetooth) | **`Edge` (Tier 3)** or **`Lite` (Tier 4)** | Plenty of GPIOs + native USB for bench or wired nodes. |
| **ESP32-H2 / ESP32-C2** | Single-Core RISC-V (96–120 MHz) | 272–320 KB SRAM | BLE 5 / 802.15.4 (H2) or Wi-Fi/BLE (C2) | **`Pico` (Tier 1)** or **`Nano` (Tier 2)** | Best kept on `Pico` / `Nano` with tight plugin and listener counts. |

---

## 3. How the Kernel Adapts to Your Hardware

1. **Single-Core vs. Dual-Core Safety (`kernel.resolveCore(preferredCore)`):**
   * On dual-core chips (`ESP32`, `ESP32-S3`), `resolveCore(1)` pins real-time tasks (including `pk_lite_evt`) to Core `1`, leaving Core `0` for networking and logging.
   * On single-core chips (`ESP32-C3`, `ESP32-C6`, `ESP32-C2`, `ESP32-H2`, `ESP32-S2`), `resolveCore(1)` clamps to Core `0` so `xTaskCreatePinnedToCore` never faults.
2. **Silicon-Aware Pin Validation (`kernel.isValidGpio(pin, needsOutput)`):**
   * Uses `GPIO_IS_VALID_GPIO` and `GPIO_IS_VALID_OUTPUT_GPIO` before `claimPin(...)`, bus mutexes, tracked ISRs, or `plugin_remote_gpio.cpp` opcodes (`P|`, `W|`, `A|`, `R|`, `D|`) touch hardware.
   * On classic ESP32, `GPIO 34–39` pass `isValidGpio(pin, false)` and fail `isValidGpio(pin, true)`.
3. **Serial Ports Stay Out of Core:**
   * `resolveSerial(...)` is not part of `plugin_kernel.hpp`. Pick the port in your transport plugin (for example `kUartPort`, `kUartRxPin`, and `kUartTxPin` in `plugin_uart.cpp`) or keep a separate board-helper header.

---

## 4. Beginner GPIO Wiring Rules (Avoid Boot Loops & Glitches)

### Rule 1: Never Wire Anything to Internal SPI Flash Pins
* **Classic ESP32 (`WROOM-32E` / `WROVER-E`):** Never use **`GPIO 6, 7, 8, 9, 10, 11`**—they connect to internal flash.
* **ESP32-S3 (Octal PSRAM `R8` boards):** Avoid **`GPIO 35, 36, 37`** on 8 MB Octal PSRAM boards (`N16R8`). Quad PSRAM (`N8R2`) leaves them free.

### Rule 2: Watch Out for Boot Strapping Pins
* **Classic ESP32:** `GPIO 0` (`BOOT`), `GPIO 2`, `GPIO 12` (pulling HIGH selects the wrong flash voltage), `GPIO 15`.
* **ESP32-S3:** `GPIO 0`, `GPIO 3`, `GPIO 45`, `GPIO 46`.
* **ESP32-C3 / C6:** `GPIO 2`, `GPIO 8`, `GPIO 9` (`BOOT`).

> **Relays & MOSFETs:** Keep relay inputs off strapping pins so external pull resistors do not alter boot mode.

### Rule 3: Remember Input-Only Pins on Classic ESP32
* **`GPIO 34, 35, 36, 39`** have no output drivers and no internal pull-up or pull-down resistors. Use external `10 kΩ` resistors for switches.

### Rule 4: Respect 3.3V Logic Levels
* ESP32 GPIOs are **3.3V only** and not 5V tolerant. Level-shift 5V UARTs and sensors.

---

## 5. Recommended Safe GPIO Cheat Sheet by Board

| Board Family | Safe General I/O & PWM Pins | Safe Analog (ADC1) Pins *(Works with Wi-Fi)* | Default I2C (`SDA` / `SCL`) | Recommended Inter-Node UART (`RX` / `TX`) |
| :--- | :--- | :--- | :--- | :--- |
| **ESP32 (`WROOM-32E`)** | `4, 13, 14, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33` | `32, 33, 34, 35, 36, 39` *(ADC2 unavailable with Wi-Fi)* | `GPIO 21` (SDA)<br>`GPIO 22` (SCL) | `GPIO 16` (RX)<br>`GPIO 17` (TX) |
| **ESP32 (`WROVER-E`)** | `4, 13, 14, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33` *(Avoid `16, 17`)* | `32, 33, 34, 35, 36, 39` | `GPIO 21` (SDA)<br>`GPIO 22` (SCL) | `GPIO 25` (RX)<br>`GPIO 26` (TX) |
| **ESP32-S3 (`N8R2` / `N16R8`)** | `1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42` | `1, 2, 3, 4, 5, 6, 7, 8, 9, 10` | `GPIO 8` (SDA)<br>`GPIO 9` (SCL) | `GPIO 18` (RX)<br>`GPIO 17` (TX) |
| **ESP32-C3 (`SuperMini` / `DevKit`)** | `0, 1, 3, 4, 5, 6, 7, 10, 20, 21` *(Avoid `8, 9`)* | `0, 1, 2, 3, 4` | `GPIO 4` (SDA)<br>`GPIO 5` (SCL) | `GPIO 20` (RX)<br>`GPIO 21` (TX) |
| **ESP32-C6 (`DevKitC-1`)** | `0, 1, 2, 3, 4, 5, 6, 7, 10, 11, 18, 19, 20, 21, 22, 23` | `0, 1, 2, 3, 4, 5, 6` | `GPIO 6` (SDA)<br>`GPIO 7` (SCL) | `GPIO 4` (RX)<br>`GPIO 5` (TX) |

---

## 6. Multi-Node Link Wiring Checklist

1. **Cross `TX` and `RX`:** Connect Board A `TX` -> Board B `RX`, and Board A `RX` -> Board B `TX`.
2. **Share `GND`:** Always tie grounds together between wired boards.
3. **Keep `UART0` (`Serial`) for USB:** Set `kUartPort`, `kUartRxPin`, and `kUartTxPin` in `plugin_uart.cpp` to `Serial1` (or `Serial2` on 3-UART chips).
4. **Match link roles to topology:** Set `kUartIsUpstreamLink = true` only toward a higher tier; leave it `false` between equal `Pico` peers. For a star of multiple `Pico` nodes on one transport, use **ESP-NOW** or polled **RS-485** instead of point-to-point UART.
5. **Power stability:** Feed multi-board benches from a regulated **5V (>= 2A)** supply into each board's `5V`/`VIN` pin instead of chaining `3.3V` regulators.
