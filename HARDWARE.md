# Hardware & ESP32 Board Recommendations by Kernel Variant

The **`ESP32-PluginKernel`** family scales across five drop-in Tier 0 kernel builds (`Main`, `Lite`, `Edge`, `Nano`, and `Pico`) that share the exact same `#include "plugin_kernel.hpp"` plugin contract. Choosing the right ESP32 variant depends on whether a board is hosting a full Web UI/TLS/NVS stack, running autonomous dual-core state machines, or acting as an ultra-lean single-core sensor/actuator satellite.

---

## Quick Selection Matrix

| Kernel Variant | Static Kernel SRAM | Primary Architectural Role | Top Recommended ESP32 Chips |
| :--- | :--- | :--- | :--- |
| **`ESP32-PluginKernel` (Main)** | ~8–10 KB | Primary controller, Web UI, Wi-Fi/TLS, NVS storage & multi-node hub | **ESP32-S3 (N16R8)**, **ESP32-WROVER-E**, **ESP32-WROOM-32E** |
| **`ESP32-PluginKernelLite` (Lite)** | ~4–5 KB | Autonomous satellite with async `lite_evt_task`, state machines & pin arbitration | **ESP32-WROOM-32E**, **ESP32-S3 (N8 / No-PSRAM)**, **ESP32-C6** |
| **`ESP32-PluginKernelEdge` (Edge)** | ~2.5–3 KB | Zero-kernel-task sensor/actuator satellite with sync events & pin arbitration | **ESP32-C6**, **ESP32-C3**, **ESP32-S2** |
| **`ESP32-PluginKernalNano` (Nano)** | < 250 bytes | Thin remote I/O & opcode proxy (`P\|W\|A\|R\|D\|C\|`) with numeric event/fault reports | **ESP32-C3 (SuperMini)**, **ESP32-C2 (ESP8684)**, **ESP32-S2 (Mini)** |
| **`ESP32-PluginKernelPico` (Pico)** | ~60 bytes | Extreme-minimal self-contained hardware driver / single-purpose sensor node | **ESP32-C2 (ESP8684)**, **ESP32-C3 (SuperMini)**, **ESP32-H2** |

---

## 1. `ESP32-PluginKernel` (Main Kernel)
**Role:** Standalone smart device or master hub hosting Web/HTTP/WebSocket interfaces, TLS encryption, NVS settings storage, background log workers, and multi-satellite `CAP_*` capability discovery.  
**Why Hardware Matters Here:** Main runs `pk_evt_task` alongside network/UI servers and dynamic remote setting/telemetry tables (~8–10 KB static kernel SRAM + Web/TLS buffers), benefiting heavily from **dual cores** (`Core 0` for Wi-Fi/HTTP, `Core 1` for deterministic events) and **PSRAM**.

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

## 2. `ESP32-PluginKernelLite` (Lite Kernel)
**Role:** Autonomous satellite or secondary controller running its own local state machines, timers, GPIO pin arbitration, shared-bus mutexes, and asynchronous `lite_evt_task` queue—without hosting a local Web UI or NVS engine.  
**Why Hardware Matters Here:** Lite saves ~4–5 KB of SRAM over Main while keeping a 24-slot FreeRTOS event queue and full `CAP_*` streaming, making it ideal for mid-range dual-core or fast single-core Wi-Fi/Thread nodes.

### Recommended Boards
1. **ESP32-WROOM-32E — *Best Dual-Core Autonomous Satellite***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz, 520 KB SRAM, 26 usable GPIOs, 3 hardware UARTs.
   * **Why It Fits:** Dedicated `Core 1` runs `lite_evt_task` and high-speed sensor/PWM loops while `Core 0` handles `uart_bridge` or wireless transport without jitter.
2. **ESP32-S3 (WROOM-1 / N8 — No PSRAM) — *High-GPIO Satellite / Hub Relay***
   * **Specs:** Dual-Core Xtensa LX7 @ 240 MHz, 512 KB SRAM, up to 45 usable GPIOs, 3 UARTs, 2 I2C, 4 SPI.
   * **Why It Fits:** When a satellite needs lots of GPIOs or multiple `uart_lite` relay ports (`uart_lite`, `uart_lite_2`, `uart_lite_3`) without paying for PSRAM required only by a heavy Web UI.
3. **ESP32-C6 — *Modern Wi-Fi 6 / Thread / Zigbee Autonomous Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz (+ 20 MHz LP core), 512 KB SRAM, Wi-Fi 6, BLE 5, IEEE 802.15.4.
   * **Why It Fits:** Generous 512 KB SRAM easily hosts Lite's async event queue and multiple Tier 1 plugins, while `kernel.resolveCore(1)` automatically pins `lite_evt_task` to Core `0`.

---

## 3. `ESP32-PluginKernelEdge` (Edge Kernel)
**Role:** Zero-kernel-task sensor/actuator satellite where events dispatch synchronously on the caller's thread (`0` kernel FreeRTOS tasks spawned), retaining full GPIO pin arbitration, shared-bus mutexes, self-healing conflict auto-retry, and `CAP_*` discovery.  
**Why Hardware Matters Here:** Eliminating `evt_task` saves ~3–4 KB of task stack RAM and avoids context-switch latency on single-core RISC-V and Xtensa MCUs.

### Recommended Boards
1. **ESP32-C6 (DevKitC / Mini) — *Best Multi-Protocol Zero-Task Edge Node***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 512 KB SRAM, 22–30 GPIOs, Wi-Fi 6 / Thread / Zigbee.
   * **Why It Fits:** Synchronous event dispatch avoids FreeRTOS context-switching overhead on single-core RISC-V while preserving full pin-collision safety and `CAP_*` telemetry streaming.
2. **ESP32-C3 (DevKitM / Mini) — *Best Compact Single-Core Edge Satellite***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz, 400 KB SRAM, 22 GPIOs, Wi-Fi 4 + BLE 5.
   * **Why It Fits:** Very low cost and small footprint; Edge's ~2.5–3 KB static footprint and zero kernel tasks leave maximum heap for TLS/MQTT or sensor drivers on 400 KB SRAM.
3. **ESP32-S2 (Solo / Mini) — *Best USB-Native Sensor/Actuator Edge Node***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, 320 KB SRAM, 43 GPIOs, native USB-OTG, DAC, and touch channels.
   * **Why It Fits:** With 320 KB SRAM and a single core, skipping the background kernel event task saves critical stack RAM while exposing up to 43 GPIOs for dense sensor/relay boards.
---

## 4. `ESP32-PluginKernalNano` (Nano Kernel)
**Role:** Thin remote I/O expander or opcode proxy (< 250 bytes static kernel SRAM) driven by a Primary controller via compact ASCII opcodes (`P|`, `W|`, `A|`, `R|`, `D|`, `C|`) and reporting numeric events/faults (`E|`, `F|`).  
**Why Hardware Matters Here:** Nano offloads UI, settings storage, and pin-conflict tables to the Primary host, making it ideal for tiny, low-cost, or RAM-constrained modules wired over UART (`uart_bridge` / `uart_lite`).

### Recommended Boards
1. **ESP32-C3 SuperMini — *Best Ultra-Compact UART I/O Expander***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 400 KB SRAM, 11–13 accessible castellated GPIOs, stamp-sized PCB (~22 × 18 mm).
   * **Why It Fits:** Tiny physical size and dirt-cheap cost make it ideal to embed inside switches, relays, or remote enclosures as a smart UART I/O node controlled via `uart_bridge.nanoDigitalWrite` / `nanoAnalogRead`.
2. **ESP32-C2 (ESP8684) — *Lowest-Cost / Lowest-RAM Target***
   * **Specs:** Single-Core RISC-V @ 120 MHz, **272 KB SRAM**, 2–4 MB Flash, Wi-Fi 4 + BLE 5.
   * **Why It Fits:** Built specifically for ultra-cost-sensitive applications with only 272 KB SRAM; Nano's < 250-byte kernel leaves nearly all SRAM free for application buffers.
3. **ESP32-S2 Mini (Lolin S2 Mini) — *High-Pin-Count Remote Proxy***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, 320 KB SRAM, 27 accessible GPIOs + 2 × 8-bit DACs + 18 ADC channels.
   * **Why It Fits:** Turns a single UART port on your Primary ESP32 into 27 remote digital/PWM/ADC/DAC channels without writing custom firmware protocols.

---

## 5. `ESP32-PluginKernelPico` (Pico Kernel)
**Role:** Extreme-minimal (~60 bytes static SRAM) intrusive Flash linked-list kernel with FNV-1a 16-bit event hashing (`0` bytes of event name tables), a 1-slot synchronous event callback with `sourceTag` anti-echo filtering, and a 1-slot log sink.  
**Why Hardware Matters Here:** Designed for single-purpose hardware drivers, battery/low-power endpoints, or tightly constrained chips where every byte of SRAM and every microsecond of wake/boot latency counts—while still compiling standard Tier 1 plugins unchanged.

### Recommended Boards
1. **ESP32-C2 (ESP8684-WROOM / Mini) — *Best Ultra-Constrained SRAM Target***
   * **Specs:** Single-Core RISC-V @ 120 MHz, 272 KB SRAM, 14 GPIOs, minimal BOM cost.
   * **Why It Fits:** Pico's ~60-byte static footprint and intrusive Flash linked list consume virtually zero SRAM and zero boot-sorting cycles on the smallest ESP32 SoC.
2. **ESP32-C3 SuperMini — *Best Dedicated Single-Sensor / Relay Micro-Node***
   * **Specs:** Single-Core RISC-V @ 160 MHz, 400 KB SRAM, stamp-sized PCB with USB-C.
   * **Why It Fits:** Ideal when dedicating an entire micro-board to one self-contained driver plugin (e.g., a stepper driver, rotary encoder, or `uart_lite` bridge) with instant deterministic startup.
3. **ESP32-H2 (Mini / DevKitM) — *Best Low-Power IEEE 802.15.4 / BLE Edge Actuator***
   * **Specs:** Single-Core 32-bit RISC-V @ 96 MHz, **320 KB SRAM**, BLE 5.3 + Thread / Zigbee (no Wi-Fi radio, ultra-low active power).
   * **Why It Fits:** Lower 96 MHz clock and 320 KB SRAM reward zero-overhead, zero-task execution; Pico lets a Tier 1 sensor/actuator plugin run on top of Thread/Zigbee stacks with negligible kernel overhead.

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
