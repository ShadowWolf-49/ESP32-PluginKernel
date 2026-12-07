# ESP32-PluginKernel

A deterministic, domain-blind **2-Tier Plugin Kernel Family** built for the **Arduino IDE** and **ESP32** microcontrollers. Designed to separate real-time hardware I/O, sensor sampling, and event routing from networking, web portals, storage, and background logging across the ESP32's cores—while allowing plugins to be added, omitted, duplicated, or moved across **5 strict superset kernel tiers** (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`) with **zero edits to the core kernel**.

---

## Overview

Embedded projects often suffer from tight coupling when hardware drivers, state machines, NVS settings, logging, and web interfaces share global headers or block the same CPU core. `ESP32-PluginKernel` solves this with a strict **2-Tier Architecture** and a **Progressive Superset Escalation Ladder**:

* **Tier 0 (`kernels/ESP32_PluginKernel*`):** A domain-blind core holding zero hardcoded GPIO pins, domain names, or application logic. Every tier is a strict functional superset of the tier below it (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`): each node handles its own local subset of responsibilities and automatically forwards higher-level capabilities (pin arbitration, settings, NVS storage, Web UI) up the link to any larger upstream kernel.
* **Tier 1 (`plugins/`):** Self-contained `.cpp` modules that include `"plugin_kernel.hpp"` and register via `DEFINE_PLUGIN(...)` with zero cross-includes and zero `#ifdef` architecture branches. Any plugin can be dropped into any of the 5 kernel project folders without modifying the Tier 0 kernel.

---

## Key Features

* **Strict Superset Escalation Ladder (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`):**
  * **`Pico` (~60 B SRAM):** Base subset—intrusive Flash linked list (`0 B/plugin`), FNV-1a 16-bit event hashing, 1-slot sync anti-echo dispatch (`postEvent` / `postEventFromISR` / `uart_pico`), 4 hooks, 1 log sink, and compact opcodes (`H|P|W|A|R|D|C|`). Offloads multi-slot events, pin arbitration, settings, storage, and UI upstream.
  * **`Nano` (< 350 B SRAM):** Everything `Pico` does, **plus** 4 synchronous event subscriber slots (local subscribers + `uart_nano` forwarding simultaneously), 8 hooks, 2 log sinks, and numeric `E|` / `F|` event/fault emitters. Offloads pin arbitration, boot sorting, settings, storage, and UI upstream.
  * **`Edge` (~2.5–3 KB SRAM):** Everything `Nano` does, **plus** 20-pin GPIO arbitration, shared-bus mutexes, self-healing pin-conflict auto-retry, automatic 5-tier boot sorting (`10 → 50`), runtime settings (`varPtr` + Flash UI pointers), and full `CAP_*` manifest streaming via `uart_edge`. Offloads async event queuing, NVS storage, and Web UI upstream.
  * **`Lite` (~4–5 KB SRAM):** Everything `Edge` does, **plus** a dedicated FreeRTOS event dispatcher task (`lite_evt_task` + 24-slot async queue), a 12-line early-boot log cache, and multi-hop satellite relay support via `uart_lite`. Offloads NVS persistence and Web UI hosting to `Main`.
  * **`Main` (~8–10 KB SRAM):** Complete primary controller—48-slot async event queue, full UI setting descriptors, NVS persistence integration (`storage.load`/`save`), dynamic remote satellite hosting (`CAP_SET` / `CAP_TEL` via `uart_hub`), runtime plugin toggle (`setPluginEnabled`), and FreeRTOS task stack watermark diagnostics.
* **Duplicate-Plugin Auto-Numbering:**
  * Drop multiple copies of the same plugin `.cpp` file onto a single ESP32 (such as `uart_lite.cpp` and `uart_lite_2.cpp` for multi-UART hub relays) without editing `kPluginName`; the kernel automatically suffixes subsequent instances (`name_2`, `name_3`) before `onRegister` runs.
* **Kernel-Level Anti-Echo Event Filtering (`sourceTag`):**
  * Transport bridges tag injected remote events with a `sourceTag` so the kernel suppresses echo back to the originating link while still routing multi-hop events across daisy-chained nodes.
* **Hardware GPIO Pin Arbitration & Self-Healing Conflict Recovery (`Edge`, `Lite`, `Main`):**
  * Plugins claim exclusive pins (`sharedBus = false`) or multi-device bus pins (`sharedBus = true`, with automatic per-pin FreeRTOS mutexes via `ctx.lockPin()` / `ctx.unlockPin()`).
  * If two plugins collide on a GPIO pin, the second plugin stays **registered-but-disabled** so settings can still be edited—and automatically re-enables itself the moment the conflict is resolved, with **zero reboot required**.
* **Runtime Friendly Name (`kernel.name`) & Unified Stream Logging (`kernel.log`):**
  * `kernel.name` exposes `"kernel.deviceName"` as a runtime-editable setting while `kernel.coreName` preserves the kernel variant identity.

---

## Architecture

### 2-Tier Plugin Design & Superset Escalation

```text
+-----------------------------------------------------------------------------+

|                    TIER 1: DROPPABLE FEATURE & HARDWARE PLUGINS             |
|    (Uniform #include "plugin_kernel.hpp"; zero cross-includes or #ifdefs)   |
|                                                                             |
|  [Tier 10: STORAGE]   Persistence & state backup plugins                    |
|  [Tier 20: LOGGING]   Serial, network, or ring-buffer log sink plugins      |
|  [Tier 30: DRIVER]    Hardware buses, GPIO, PWM, ADC & sensor drivers       |
|  [Tier 40: FEATURE]   State machines, timers & automation logic             |
|  [Tier 50: INTERFACE] User interfaces, network bridges & external endpoints |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+

|            TIER 0: STRICT SUPERSET LADDER (Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main)|
|   ESP32_PluginKernel*.ino   |   plugin_kernel.hpp   |   plugin_kernel*.cpp  |
+-----------------------------------------------------------------------------+
```

### Dual-Core FreeRTOS Allocation (`Main Kernel`)

| CPU Core | Assigned Tasks | Role |
| :--- | :--- | :--- |
| **Core 1 (`APP_CPU`)** | `pk_evt_task` (`plugin_kernel.cpp`) + Real-Time `DRIVER` / `FEATURE` tasks | Deterministic event dispatch, high-speed GPIO polling, PWM, and sensor sampling |
| **Core 0 (`PRO_CPU`)** | `INTERFACE` & Async I/O tasks (Networking, Log Workers, Supervisors) | Network traffic, flash writes, and serial output without delaying Core 1 |

*(On single-core chips such as ESP32-C3, ESP32-C6, ESP32-C2, ESP32-H2, and ESP32-S2, `kernel.resolveCore()` automatically maps tasks to Core `0`.)*
---

## Choosing the Right Kernel Variant

For detailed ESP32 chip comparisons, board recommendations, and GPIO strapping/PSRAM wiring notes for each kernel tier, see **[HARDWARE.md](./HARDWARE.md)**. For the full list of droppable Tier 1 plugins, see **[plugins/README.md](./plugins/README.md)**.

### 1. The Strict Superset Ladder (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`)

* **Use `ESP32-PluginKernelPico` (Pico — ~60 B SRAM) when:**
  * You have a **single-purpose sensor or driver node** (e.g., an MPU6050 IMU or single CAN transceiver) where pins are fixed in firmware and events are forwarded directly upstream via **`uart_pico.cpp`**.
  * **Handles locally:** Intrusive Flash linked list (`0 B/plugin`), FNV-1a 16-bit event hashing, 1-slot sync anti-echo dispatch (`postEvent` / `postEventFromISR`), 4 function hooks, 1 log sink, and compact opcodes (`H|P|W|A|R|D|C|`).
  * **Sends up to higher kernels:** Multi-slot event subscribers, GPIO pin arbitration, runtime settings, NVS persistence, and Web UI.
* **Use `ESP32-PluginKernalNano` (Nano — < 350 B SRAM) when:**
  * You need **everything `Pico` does**, plus **multiple synchronous event subscribers** (up to 4 slots so local plugins can react *and* **`uart_nano.cpp`** can forward upstream simultaneously), **8 function hooks**, **2 log sinks**, and **numeric `E|` / `F|` event/fault reporting**—or a thin remote GPIO/opcode expander.
  * **Sends up to higher kernels:** GPIO pin-collision tables, shared-bus mutexes, automatic boot-tier sorting, runtime settings, NVS persistence, and Web UI.
* **Use `ESP32-PluginKernelEdge` (Edge — ~2.5–3 KB SRAM) when:**
  * You need **everything `Nano` does**, plus **20-pin GPIO arbitration**, **shared-bus mutexes**, **self-healing pin-conflict auto-retry**, **automatic 5-tier boot sorting (`10 → 50`)**, **runtime settings (`varPtr` + Flash UI pointers)**, and **full `CAP_*` capability streaming** via **`uart_edge.cpp`**—with **0 kernel FreeRTOS tasks**.
  * **Sends up to higher kernels:** Asynchronous FreeRTOS event queuing, early-boot log buffering, NVS persistence, and Web UI hosting.
* **Use `ESP32-PluginKernelLite` (Lite — ~4–5 KB SRAM) when:**
  * You need **everything `Edge` does**, plus an **asynchronous FreeRTOS event dispatcher (`lite_evt_task` + 24-slot queue)**, a **12-line early-boot log cache**, and **multi-hop satellite pass-through** via **`uart_lite.cpp`** so autonomous state machines never block slow serial/network sinks.
  * **Sends up to `Main`:** NVS/Flash settings persistence (`storage.load`/`save`), remote satellite setting/telemetry hosting, and Web UI / stack diagnostics.
* **Use `ESP32-PluginKernel` (Main — ~8–10 KB SRAM) when:**
  * You need **everything `Lite` does**, plus **full UI metadata** (input steps, dropdown options, filter tags), **NVS storage integration**, **dynamic remote satellite hosting (`CAP_SET` / `CAP_TEL` via `uart_hub.cpp`)**, **runtime plugin enable/disable (`setPluginEnabled`)**, and **FreeRTOS task stack watermark diagnostics**.

### 2. Kernel Variant Comparison

| Feature / Capability | **Pico** (`ESP32-PluginKernelPico`) | **Nano** (`ESP32-PluginKernalNano`) | **Edge** (`ESP32-PluginKernelEdge`) | **Lite** (`ESP32-PluginKernelLite`) | **Main** (`ESP32-PluginKernel`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Superset Level** | Tier 1 (Base Subset) | Tier 2 (`Pico` + Multi-Sub & `E\|F\|`) | Tier 3 (`Nano` + Pins & `CAP_*`) | Tier 4 (`Edge` + Async Queue) | Tier 5 (`Lite` + Full Hub & NVS) |
| **Paired UART Bridge** | `uart_pico.cpp` | `uart_nano.cpp` | `uart_edge.cpp` | `uart_lite.cpp` | `uart_hub.cpp` |
| **Static RAM Footprint** | **~60 bytes** | **< 350 bytes** | **~2.5–3 KB** | **~4–5 KB** | **~8–10 KB** |
| **Plugin Registry** | Intrusive Flash List (0 B/plugin) | Static Pointer Array (6 slots) | Sorted SRAM Table (12 slots) | Sorted SRAM Table (12 slots) | Sorted SRAM Table (20 slots) |
| **Named Event Bus** | FNV-1a Hash + 1-Slot Sync + `sourceTag` | FNV-1a Hash + **4-Slot Sync** + `sourceTag` | **24-Event / 32-Sub Sync** + `sourceTag` | **24-Slot Async Queue** + `sourceTag` | **48-Slot Async Queue** + `sourceTag` |
| **Function Hooks & Log Sinks** | 4 Hooks / 1 Log Sink | **8 Hooks / 2 Log Sinks** | **16 Hooks / 2 Log Sinks** | **16 Hooks / 2 Log Sinks** + Cache | **24 Hooks / 4 Log Sinks** + Cache |
| **GPIO Pin Arbitration & Auto-Retry** | Offloaded / No-Op | Offloaded / No-Op | **20-Pin Table + Mutex + Auto-Retry** | **20-Pin Table + Mutex + Auto-Retry** | **32-Pin Table + Mutex + Auto-Retry** |
| **Settings & Persistence** | Offloaded to Upstream | Offloaded to Upstream | `varPtr` + Flash UI Pointers | `varPtr` + Flash UI Pointers | **Full UI Metadata + NVS Hooks** |
| **Remote Satellite Hosting & Diagnostics** | Offloaded to Upstream | Offloaded to Upstream | Offloaded to `Main` | Offloaded to `Main` | **Full `CAP_SET`/`CAP_TEL` + Stack Info** |
---

## Repository Structure

Each kernel variant lives in its own standalone Arduino sketch folder under `kernels/` containing `plugin_kernel.hpp` so any `.cpp` file from `plugins/` compiles unchanged across all five folders:

```text
├── README.md                                        # Project overview & strict superset ladder guide
├── PLUGIN_RULES.md                                  # Mandatory architectural & Doxygen contract for Tier 1 plugins
├── HARDWARE.md                                      # ESP32 board recommendations & GPIO/PSRAM wiring notes
├── LICENSE                                          # AGPL-3.0 license
├── kernels/                                         # Standalone Arduino sketch folders (Tier 0)
│   ├── ESP32_PluginKernelPico/                      # [Tier 1: Pico] ~60-Byte Intrusive Flash Linked-List Kernel
│   │   ├── README.md
│   │   ├── ESP32_PluginKernelPico.ino               # Tier 0 entry point
│   │   ├── plugin_kernel.hpp                        # Identical Tier 0 API contract
│   │   └── plugin_kernel_pico.cpp                   # Tier 0 Pico implementation
│   ├── ESP32_PluginKernalNano/                      # [Tier 2: Nano] < 350-Byte Multi-Sub & Proxy Kernel
│   │   ├── README.md
│   │   ├── ESP32_PluginKernalNano.ino               # Tier 0 entry point
│   │   ├── plugin_kernel.hpp                        # Identical Tier 0 API contract
│   │   └── plugin_kernel_nano.cpp                   # Tier 0 Nano implementation
│   ├── ESP32_PluginKernelEdge/                      # [Tier 3: Edge] Zero-Task Pin-Arbitrated Satellite Kernel
│   │   ├── README.md
│   │   ├── ESP32_PluginKernelEdge.ino               # Tier 0 entry point
│   │   ├── plugin_kernel.hpp                        # Identical Tier 0 API contract
│   │   └── plugin_kernel_edge.cpp                   # Tier 0 Edge implementation
│   ├── ESP32_PluginKernelLite/                      # [Tier 4: Lite] Async FreeRTOS Satellite Kernel
│   │   ├── README.md
│   │   ├── ESP32_PluginKernelLite.ino               # Tier 0 entry point
│   │   ├── plugin_kernel.hpp                        # Identical Tier 0 API contract
│   │   └── plugin_kernel_lite.cpp                   # Tier 0 Lite implementation
│   └── ESP32_PluginKernel/                          # [Tier 5: Main] Full Primary Controller & Hub Kernel
│       ├── README.md
│       ├── ESP32_PluginKernel.ino                   # Tier 0 entry point: calls kernel.start() and deletes loopTask
│       ├── plugin_kernel.hpp                        # Tier 0 Primary kernel API & configuration
│       └── plugin_kernel.cpp                        # Tier 0 Primary kernel implementation
└── plugins/                                         # Droppable Tier 1 plugin catalog
    ├── README.md                                    # Full plugin catalog, boot tiers & recipes
    ├── core/                                        # storage.cpp, logging.cpp, i2c_bus.cpp, spi_bus.cpp
    ├── comms/                                       # uart_pico.cpp, uart_nano.cpp, uart_edge.cpp, uart_lite.cpp, uart_hub.cpp
    ├── drivers/                                     # mpu6050.cpp, can_node.cpp, gpio_input.cpp, relay_out.cpp
    ├── features/                                    # state_machine.cpp, heartbeat.cpp
    └── interfaces/                                  # wifi_manager.cpp, web_ui.cpp, mqtt_bridge.cpp, ota_update.cpp
```

---

## Getting Started (Arduino IDE)

1. **Install ESP32 Board Support:**
   * Open **File > Preferences** in the Arduino IDE and add the Espressif ESP32 board manager URL to *Additional Boards Manager URLs*.
   * Open **Tools > Board > Boards Manager**, search for **esp32** by Espressif Systems, and install (ESP32 Arduino Core 2.x or 3.x).
2. **Choose Your Hardware & Kernel Variant:**
   * Consult **[HARDWARE.md](./HARDWARE.md)** to match your ESP32 board (`ESP32-S3`, `WROVER-E`, `WROOM-32E`, `C6`, `C3`, `C2`, `H2`, or `S2`) to the best kernel tier.
   * Open your chosen sketch folder inside `kernels/` (`ESP32_PluginKernelPico`, `ESP32_PluginKernalNano`, `ESP32_PluginKernelEdge`, `ESP32_PluginKernelLite`, or `ESP32_PluginKernel`).
3. **Select Your Board & Partition Scheme:**
   * Select **Tools > Board > ESP32 Arduino > ESP32 Dev Module** (for WROOM-32E/WROVER-E), **ESP32S3 Dev Module** (for ESP32-S3), or **ESP32C3 / ESP32C6 / ESP32H2 Dev Module** for RISC-V boards.
   * Choose a partition scheme with OTA support (such as *Default 4MB with spiffs* or *Minimal SPIFFS*) if using wireless OTA updates.
4. **Drop In Tier 1 Plugins:**
   * Browse **[plugins/README.md](./plugins/README.md)** (and follow **[PLUGIN_RULES.md](./PLUGIN_RULES.md)**) and copy any `.cpp` Tier 1 plugin into your active `kernels/ESP32_PluginKernel*/` folder. It will auto-register via `DEFINE_PLUGIN(...)` before `setup()` runs.

---

## Contributing

Contributions, bug reports, and new Tier 1 plugins are welcome. All contributions submitted to this repository are governed by the same **AGPL-3.0** license.

1. Fork the repository
2. Create a feature branch (`git checkout -b feature/my-plugin`)
3. Ensure your plugin complies with **[PLUGIN_RULES.md](./PLUGIN_RULES.md)**
4. Commit your changes (`git commit -m 'Add Tier 1 plugin'`)
5. Open a Pull Request

---

## License & Attribution

**ESP32-PluginKernel**  
Copyright (C) 2026 Rocky Andersen

This firmware is licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)**. See the [LICENSE](./LICENSE) file for the full legal text.

### Summary of Terms
* **Keep Source Open:** If you modify this firmware, distribute it on hardware, or connect it to a network/web interface, you must release the complete corresponding source code under the same AGPL-3.0 license.
* **No Hardware Lockdowns:** Commercial hardware running this firmware must allow end-users to flash modified versions of the code.
* **Preserve Credit:** All original copyright notices, author attributions, and license texts must remain intact in any copies or derivative works.

### Commercial Licensing
If you are a business or hardware manufacturer looking to integrate this firmware into a proprietary, closed-source commercial product without AGPL-3.0 obligations, please contact Rocky Andersen (`rlandersen@net-shadow.net`) to inquire about a private commercial license.
