# Hardware & ESP32 Board Recommendations by Kernel Variant

The **`ESP32-PluginKernel`** family follows a strict superset escalation ladder (**`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`**) sharing the exact same `#include "plugin_kernel.hpp"` plugin contract. Each tier handles its own local subset of features and offloads higher-level capabilities (pin arbitration, settings, NVS storage, Web UI) up the link to any larger upstream kernel.

---

## Quick Selection Matrix

| Superset Tier | Kernel Variant | Static SRAM | Local Capabilities + Offloaded Responsibilities | Top Recommended ESP32 Chips |
| :--- | :--- | :--- | :--- | :--- |
| **Tier 1 (Base)** | **`ESP32-PluginKernelPico` (Pico)** | ~60 bytes | Intrusive Flash list, FNV-1a events (1-slot sync), 4 hooks, 1 log sink, `H\|P\|W\|A\|R\|D\|C\|`; offloads multi-sub, pins, settings & UI | **ESP32-C2 (ESP8684)**, **ESP32-C3 (SuperMini)**, **ESP32-H2** |
| **Tier 2** | **`ESP32-PluginKernalNano` (Nano)** | < 350 bytes | Everything in `Pico` + **4 sync event subscribers**, **8 hooks**, **2 log sinks**, `E\|`/`F\|` emitters; offloads pins, settings & UI | **ESP32-C3 (SuperMini)**, **ESP32-C2 (ESP8684)**, **ESP32-S2 (Mini)** |
| **Tier 3** | **`ESP32-PluginKernelEdge` (Edge)** | ~2.5–3 KB | Everything in `Nano` + **20-pin arbitration**, **bus mutexes**, **auto-retry**, **5-tier boot sort**, `CAP_*` manifest; offloads async queue & NVS | **ESP32-C6**, **ESP32-C3**, **ESP32-S2** |
| **Tier 4** | **`ESP32-PluginKernelLite` (Lite)** | ~4–5 KB | Everything in `Edge` + **24-slot async FreeRTOS event queue (`lite_evt_task`)** + **12-line early-boot log cache**; offloads NVS & Web UI | **ESP32-WROOM-32E**, **ESP32-S3 (N8 / No-PSRAM)**, **ESP32-C6** |
| **Tier 5 (Full)** | **`ESP32-PluginKernel` (Main)** | ~8–10 KB | Everything in `Lite` + **48-slot queue**, **full UI metadata**, **NVS hooks**, **remote satellite hosting**, **task stack diagnostics** | **ESP32-S3 (N16R8)**, **ESP32-WROVER-E**, **ESP32-WROOM-32E** |

---

## 1. `ESP32-PluginKernelPico` (Tier 1 — Base Subset)
**Role:** Extreme-minimal (~60 bytes static SRAM) single-purpose hardware driver or sensor node (e.g., MPU6050 IMU or single CAN transceiver) where pins are fixed in firmware and events stream straight upstream via `uart_lite`.  
**What It Handles vs. Offloads:** Handles intrusive Flash linked-list registration (`0 B/plugin`), FNV-1a 16-bit event hashing (`postEvent` / `postEventFromISR`), 1-slot sync anti-echo dispatch, 4 hooks, 1 log sink, and compact opcodes (`H|P|W|A|R|D|C|`). Offloads multi-slot subscribers, pin-collision arbitration, runtime settings, NVS storage, and Web UI to higher kernels.

### Recommended Boards
1. **ESP32-C2 (ESP8684-WROOM / Mini) — *Best Ultra-Constrained SRAM Target***
   * **Specs:** Single-Core RISC-V @ 120 MHz, 272 KB SRAM, 14 GPIOs, minimal BOM cost.
   * **Why It Fits:** Pico's ~60-byte static footprint and intrusive Flash linked list consume virtually zero SRAM and zero boot-sorting cycles on the smallest ESP32 SoC.
2. **ESP32-C3 SuperMini — *Best Dedicated Single-Sensor / Relay Micro-Node***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 400 KB SRAM, stamp-sized PCB with USB-C.
   * **Why It Fits:** Ideal when dedicating an entire micro-board to one self-contained driver plugin (e.g., an MPU6050, CAN node, or `uart_lite` bridge) with instant deterministic startup.
3. **ESP32-H2 (Mini / DevKitM) — *Best Low-Power IEEE 802.15.4 / BLE Edge Actuator***
   * **Specs:** Single-Core 32-bit RISC-V @ 96 MHz, 320 KB SRAM, BLE 5.3 + Thread / Zigbee (no Wi-Fi radio, ultra-low active power).
   * **Why It Fits:** Lower 96 MHz clock and 320 KB SRAM reward zero-overhead, zero-task execution while forwarding events upstream.

---

## 2. `ESP32-PluginKernalNano` (Tier 2 — `Pico` + Multi-Subscriber Events & `E|`/`F|` Proxy)
**Role:** Thin hardware proxy & multi-subscriber edge node (< 350 bytes static SRAM).  
**What It Handles vs. Offloads:** Does **everything `Pico` does**, plus **4 synchronous event subscriber slots** (allowing local plugins to subscribe *while* `uart_lite` forwards upstream simultaneously), **8 function hooks**, **2 log sinks**, and **numeric `E|` / `F|` event/fault reporting**. Offloads GPIO pin-collision tables, shared-bus mutexes, runtime settings, NVS storage, and Web UI to `Edge`, `Lite`, or `Main`.

### Recommended Boards
1. **ESP32-C3 SuperMini — *Best Ultra-Compact Multi-Sub / UART I/O Node***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 400 KB SRAM, 11–13 accessible castellated GPIOs, stamp-sized PCB (~22 × 18 mm).
   * **Why It Fits:** Tiny physical size and low cost make it ideal to embed inside switches or enclosures as a smart UART I/O expander or local event-filtering bridge.
2. **ESP32-C2 (ESP8684) — *Lowest-Cost / Lowest-RAM Target***
   * **Specs:** Single-Core RISC-V @ 120 MHz, 272 KB SRAM, 2–4 MB Flash, Wi-Fi 4 + BLE 5.
   * **Why It Fits:** Fits comfortably inside 272 KB SRAM while supporting both local event reactions and upstream `uart_lite` / opcode forwarding.
3. **ESP32-S2 Mini (Lolin S2 Mini) — *High-Pin-Count Remote Proxy***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, 320 KB SRAM, 27 accessible GPIOs + 2 × 8-bit DACs + 18 ADC channels.
   * **Why It Fits:** Turns a single UART port on an upstream `Edge`, `Lite`, or `Main` board into 27 remote digital/PWM/ADC/DAC channels via `P|W|A|R|D|C|` opcodes.

---

## 3. `ESP32-PluginKernelEdge` (Tier 3 — `Nano` + Pin Arbitration, Auto-Retry & `CAP_*` Discovery)
**Role:** Zero-kernel-task sensor/actuator satellite (~2.5–3 KB static SRAM) capable of hosting multiple co-located plugins safely on the same board.  
**What It Handles vs. Offloads:** Does **everything `Nano` does**, plus **20-pin GPIO arbitration**, **shared-bus mutexes (`lockPin`/`unlockPin`)**, **self-healing pin-conflict auto-retry**, **automatic 5-tier boot sorting (`10 → 50`)**, **runtime settings (`varPtr` + Flash UI pointers)**, and **full `CAP_*` manifest streaming**. Offloads asynchronous FreeRTOS event queuing, NVS persistence, and Web UI hosting to `Lite` or `Main`.

### Recommended Boards
1. **ESP32-C6 (DevKitC / Mini) — *Best Multi-Protocol Zero-Task Edge Node***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 512 KB SRAM, 22–30 GPIOs, Wi-Fi 6 / Thread / Zigbee.
   * **Why It Fits:** Synchronous event dispatch avoids FreeRTOS context-switching overhead on single-core RISC-V while preserving full pin-collision safety and `CAP_*` telemetry streaming.
2. **ESP32-C3 (DevKitM / Mini) — *Best Compact Single-Core Edge Satellite***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz, 400 KB SRAM, 22 GPIOs, Wi-Fi 4 + BLE 5.
   * **Why It Fits:** Edge's ~2.5–3 KB static footprint and zero kernel tasks leave maximum heap for sensor drivers on 400 KB SRAM while allowing a remote `Main` Web UI to resolve pin conflicts without rebooting.
3. **ESP32-S2 (Solo / Mini) — *Best USB-Native Sensor/Actuator Edge Node***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, 320 KB SRAM, 43 GPIOs, native USB-OTG, DAC, and touch channels.
   * **Why It Fits:** Skipping the background kernel event task saves critical stack RAM on 320 KB SRAM while exposing up to 43 GPIOs with full pin-conflict arbitration.
---

## 4. `ESP32-PluginKernelLite` (Tier 4 — `Edge` + Async FreeRTOS Queue & Early-Boot Log Cache)
**Role:** Autonomous satellite or secondary controller (~4–5 KB static SRAM) running its own local state machines, timers, and background FreeRTOS event queue independently.  
**What It Handles vs. Offloads:** Does **everything `Edge` does**, plus a **dedicated FreeRTOS event dispatcher task (`lite_evt_task` + 24-slot async queue + ISR queue posting)** and a **12-line early-boot log cache** so startup messages are never lost before serial/network sinks attach. Offloads NVS persistence (`storage.load`/`save`), remote satellite hosting, and Web UI to `Main`.

### Recommended Boards
1. **ESP32-WROOM-32E — *Best Dual-Core Autonomous Satellite***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz, 520 KB SRAM, 26 usable GPIOs, 3 hardware UARTs.
   * **Why It Fits:** Dedicated `Core 1` runs `lite_evt_task` and high-speed sensor/PWM loops while `Core 0` handles `uart_bridge` or wireless transport without jitter.
2. **ESP32-S3 (WROOM-1 / N8 — No PSRAM) — *High-GPIO Satellite / Hub Relay***
   * **Specs:** Dual-Core Xtensa LX7 @ 240 MHz, 512 KB SRAM, up to 45 usable GPIOs, 3 UARTs, 2 I2C, 4 SPI.
   * **Why It Fits:** Ideal when a satellite needs lots of GPIOs or multiple `uart_lite` relay ports (`uart_lite`, `uart_lite_2`, `uart_lite_3`) without paying for PSRAM required only by a heavy Web UI.
3. **ESP32-C6 — *Modern Wi-Fi 6 / Thread / Zigbee Autonomous Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz (+ 20 MHz LP core), 512 KB SRAM, Wi-Fi 6, BLE 5, IEEE 802.15.4.
   * **Why It Fits:** Generous 512 KB SRAM easily hosts Lite's async event queue and multiple Tier 1 plugins, while `kernel.resolveCore(1)` automatically pins `lite_evt_task` to Core `0`.

---

## 5. `ESP32-PluginKernel` (Tier 5 — Full Primary Controller & Hub)
**Role:** Standalone smart device or master hub (~8–10 KB static SRAM) hosting Web/HTTP/WebSocket interfaces, TLS encryption, NVS settings persistence, background log workers, and multi-satellite `CAP_*` discovery.  
**What It Handles Locally:** Does **everything `Lite` does**, plus a **48-slot async event queue**, **full UI setting descriptors** (steps, dropdown options, filter tags), **NVS storage hooks (`storage.load`/`save`)**, **dynamic remote satellite setting/telemetry hosting (`registerRemoteSetting`/`Telemetry`)**, **runtime plugin toggle (`setPluginEnabled`)**, and **FreeRTOS task stack watermark diagnostics**.

### Recommended Boards
1. **ESP32-S3 (N16R8 — 16 MB Flash / 8 MB Octal PSRAM) — *Best Overall Primary Host***
   * **Specs:** Dual-Core Xtensa LX7 @ 240 MHz, 512 KB internal SRAM, 8 MB Octal PSRAM, 16 MB Flash, up to 45 usable GPIOs, native USB-OTG/JTAG.
   * **Why It Fits:** Massive PSRAM and Flash headroom easily absorb large Web UI assets, TLS sessions, multi-node `CAP_SET` / `CAP_TEL` registries, and ring-buffer log dumps without starving Core 1 real-time drivers.
2. **ESP32-WROVER-E (4–16 MB Flash / 8 MB PSRAM) — *Best Classic ESP32 with PSRAM***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz (ECO V3), 520 KB SRAM, 8 MB PSRAM, Wi-Fi 4 + Classic Bluetooth & BLE 4.2.
   * **Why It Fits:** Adds PSRAM to the mature classic ESP32 ecosystem, making it ideal when you need Classic Bluetooth/SPP alongside WebSockets and large log buffers.
3. **ESP32-WROOM-32E (4–16 MB Flash, No PSRAM) — *Cost-Effective Dual-Core Primary***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz (ECO V3), 520 KB SRAM, 26 usable GPIOs.
   * **Why It Fits:** Provides true dual-core separation (`Core 0` network, `Core 1` real-time events) at low cost when your Web UI and log buffers fit comfortably within internal SRAM.

---

## Hardware Design & Wiring Notes

* **Strapping Pins to Avoid for Active Outputs/Pulls:**
  * **Classic ESP32 (`WROOM-32E` / `WROVER-E`):** Avoid external pull-ups on **`GPIO 12`** (sets flash voltage; pulling HIGH prevents boot) and keep **`GPIO 0, 2, 5, 15`** clear of hard external loads at reset.
  * **ESP32-S3:** Avoid external pulls on **`GPIO 0, 3, 45, 46`** during boot.
  * **ESP32-C3 / C6:** Avoid external pulls on **`GPIO 2, 8, 9`** (`GPIO 9` enters ROM bootloader if pulled LOW at reset).
* **Input-Only Pins (Classic ESP32 Only):** **`GPIO 34, 35, 36, 39`** on `ESP32-WROOM-32E` / `WROVER-E` have **no internal pull-up/pull-down resistors** and cannot be used as `OUTPUT` or UART `TX`.
* **Internal Flash / PSRAM Pins (Never Claim):**
  * **Classic ESP32:** **`GPIO 6–11`** (and **`GPIO 16–17`** on `WROVER` boards with Quad PSRAM—use **`GPIO 18/19`** or **`GPIO 25/26`** for UART on `WROVER-E`).
  * **ESP32-S3 (N16R8 Octal PSRAM):** **`GPIO 26–37`** are reserved for internal Flash and Octal PSRAM.
