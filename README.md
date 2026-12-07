# ESP32-PluginKernel

A deterministic, domain-blind **2-Tier Plugin Kernel Family** built for the **Arduino IDE** and **ESP32** microcontrollers. Designed to separate real-time hardware I/O, sensor sampling, and event routing from networking, web portals, storage, and background logging across the ESP32's cores—while allowing plugins to be added, omitted, duplicated, or moved across **5 tailored kernel tiers** (`Main`, `Lite`, `Edge`, `Nano`, and `Pico`) with **zero edits to the core kernel**.

---

## Overview

Embedded projects often suffer from tight coupling when hardware drivers, state machines, NVS settings, logging, and web interfaces share global headers or block the same CPU core. `ESP32-PluginKernel` solves this with a strict **2-Tier Architecture**:

* **Tier 0 (`plugin_kernel`):** A domain-blind core holding zero hardcoded GPIO pins, domain names, or application logic. Depending on your node's role, it scales from a full multi-core NVS/Web UI host down to an **~60-byte static RAM** intrusive Flash linked-list kernel.
* **Tier 1 (Droppable Plugins):** Self-contained `.cpp` modules that include `"plugin_kernel.hpp"` and register via `DEFINE_PLUGIN(...)` with zero cross-includes and zero `#ifdef` architecture branches. Any plugin can be dropped into any of the 5 kernel project folders without modifying the Tier 0 kernel.

---

## Key Features

* **Automatic Boot-Tier Classification (`PluginTier`):**
  * Plugins never hardcode boot priorities. During Phase 1 (`initAllPlugins`), `Main`, `Lite`, and `Edge` inspect each plugin's declared capabilities and automatically sort startup order:
    `STORAGE (10)` → `LOGGING (20)` → `DRIVER (30)` → `FEATURE (40)` → `INTERFACE (50)` (sorted alphabetically within each tier).
* **Duplicate-Plugin Auto-Numbering:**
  * Drop multiple copies of the same plugin `.cpp` file onto a single ESP32 (such as `uart_lite.cpp` and `uart_lite_2.cpp` for multi-UART hub relays) without editing `kPluginName`; the kernel automatically suffixes subsequent instances (`name_2`, `name_3`) before `onRegister` runs.
* **Kernel-Level Anti-Echo Event Filtering (`sourceTag`):**
  * Transport bridges tag injected remote events with a `sourceTag` so the kernel suppresses echo back to the originating link while still routing multi-hop events across daisy-chained nodes.
* **Hardware GPIO Pin Arbitration & Self-Healing Conflict Recovery:**
  * Plugins claim exclusive pins (`sharedBus = false`) or multi-device bus pins (`sharedBus = true`, with automatic per-pin FreeRTOS mutexes via `ctx.lockPin()` / `ctx.unlockPin()`).
  * If two plugins collide on a GPIO pin, the second plugin stays **registered-but-disabled** so settings can still be edited—and automatically re-enables itself the moment the conflict is resolved, with **zero reboot required**.
* **Five Drop-In Kernel Variants (`Main`, `Lite`, `Edge`, `Nano`, `Pico`):**
  * Every project folder exposes the identical `plugin_kernel.hpp` interface (`pk::*`, `kernel.*`, `DEFINE_PLUGIN(...)`), letting you scale from a full primary controller down to an **~60-byte static RAM** hardware node with single/dual-core safety (`kernel.resolveCore()`).
* **Single-Location Core Configuration:**
  * All kernel identity constants (`kCoreName`, `kVersionMain/Minor/Step`), default device friendly name (`kDefaultDeviceName`), FreeRTOS dispatcher tuning, and static array bounds are grouped as type-safe `constexpr` variables at the top of each folder's `plugin_kernel.hpp`.
* **Runtime Friendly Name (`kernel.name`) & Unified Stream Logging (`kernel.log`):**
  * `kernel.name` exposes `"kernel.deviceName"` as a runtime-editable setting while `kernel.coreName` preserves the kernel variant identity.
  * `kernel.log("INFO", plugin.name) << ...` caches early-boot messages before logger sinks start and flushes them automatically once `initAllPlugins()` finishes.

---

## Architecture

### 2-Tier Plugin Design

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

|                    TIER 0: DOMAIN-BLIND CORE KERNEL                         |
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

For detailed ESP32 chip comparisons, board recommendations, and GPIO strapping/PSRAM wiring notes for each kernel tier, see **[HARDWARE.md](./HARDWARE.md)**.

### 1. When to Use Each Kernel Variant

* **Use `ESP32-PluginKernel` (Main Kernel) when:**
  * You are building a **primary controller** or **standalone smart device** that hosts user interfaces, Wi-Fi / HTTP / WebSockets, OTA updates, or local flash persistence.
  * You need full UI metadata (dropdown options, HTML input steps, filter tags), FreeRTOS task stack watermark diagnostics, and dynamic remote setting/telemetry hosting.
* **Use `ESP32-PluginKernelLite` (Lite Kernel) when:**
  * You are building an **autonomous satellite or secondary node** that runs its own local state machines, timers, and background FreeRTOS event queue (`lite_evt_task`) independently, **without** hosting a local UI or storage engine.
  * You want full GPIO pin arbitration, shared-bus mutexes, self-healing conflict auto-retry, and Flash-pointer `CAP_*` metadata streaming while saving ~4–5 KB of SRAM over Main.
* **Use `ESP32-PluginKernelEdge` (Edge Kernel) when:**
  * You are building a **zero-kernel-task sensor/actuator satellite** where every event can be dispatched synchronously (`postEvent` calls subscribers directly) and no dedicated kernel event task or early-boot log ring buffer is needed.
  * You still want full GPIO pin arbitration, shared-bus mutexes, self-healing conflict auto-retry, `CAP_*` discovery, and on-demand telemetry getters with minimal task stack overhead.
* **Use `ESP32-PluginKernalNano` (Nano Kernel) when:**
  * You are building a **thin remote I/O expander or proxy node** (< 250 bytes static kernel SRAM) controlled primarily via compact ASCII opcodes (`P|`, `W|`, `A|`, `R|`, `D|`, `C|`) with numeric event/fault reporting (`E|`, `F|`) and a static plugin pointer table.
* **Use `ESP32-PluginKernelPico` (Pico Kernel) when:**
  * You want the **smallest possible static SRAM footprint (~60 bytes total)** using an intrusive Flash-resident linked list (`0` bytes of SRAM per plugin), FNV-1a 16-bit event hashing (`0` bytes of event string tables), a 1-slot synchronous event callback with `sourceTag` anti-echo filtering, and a 1-slot log sink.
  * Best suited for **self-contained hardware drivers, single-purpose sensor nodes, or ultra-lean edge executors** where GPIO pin-collision tables and dynamic UI settings are not required, while still letting **any** Tier 1 plugin compile and run unchanged.

### 2. Kernel Variant Comparison

| Feature / Capability | **Main** (`ESP32-PluginKernel`) | **Lite** (`ESP32-PluginKernelLite`) | **Edge** (`ESP32-PluginKernelEdge`) | **Nano** (`ESP32-PluginKernalNano`) | **Pico** (`ESP32-PluginKernelPico`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Target Role** | Primary Host, UI & Storage Controller | Autonomous Satellite (Async Events) | Zero-Task Sensor / Actuator Satellite | Thin Remote I/O & Opcode Proxy | Ultra-Minimal Self-Contained Driver Node |
| **Static RAM Footprint** | Full (~8–10 KB) | Lean (~4–5 KB) | Minimal (~2.5–3 KB) | Ultra-Minimal (< 250 bytes) | **Extreme Minimal (~60 bytes)** |
| **Plugin Registry** | Sorted SRAM Table | Sorted SRAM Table | Sorted SRAM Table | Static Pointer Array | **Intrusive Flash Linked List (0 B/plugin)** |
| **Kernel FreeRTOS Tasks** | `pk_evt_task` + 48-Slot Queue | `lite_evt_task` + 24-Slot Queue | **0 Kernel Tasks** (Sync) | **0 Kernel Tasks** (Sync) | **0 Kernel Tasks** (Sync) |
| **Event Bus** | Multi-Subscriber Async + `sourceTag` | Multi-Subscriber Async + `sourceTag` | Multi-Subscriber Sync + `sourceTag` | Numeric `E\|` / `F\|` Reports | **FNV-1a Hash + 1-Slot Sync + `sourceTag`** |
| **GPIO Pin Arbitration** | Claim Table + Mutex + Auto-Retry | Claim Table + Mutex + Auto-Retry | Claim Table + Mutex + Auto-Retry | Offloaded to Primary | Inline No-Op (Self-Contained Drivers) |
| **Settings & Persistence** | Full UI Metadata + Storage Hooks | `varPtr` + Flash UI Pointers | `varPtr` + Flash UI Pointers | Offloaded (`P\|W\|A\|R\|D\|C\|`) | Compiled C++ Defaults |
| **Tier 1 Plugin Contract** | `#include "plugin_kernel.hpp"` | `#include "plugin_kernel.hpp"` | `#include "plugin_kernel.hpp"` | `#include "plugin_kernel.hpp"` | `#include "plugin_kernel.hpp"` |
---

## Repository Structure

Each kernel variant lives in its own standalone Arduino sketch folder containing `plugin_kernel.hpp` so Tier 1 plugins compile unchanged across all five folders:

```text
├── README.md                                        # Project overview & quick-start guide
├── PLUGIN_RULES.md                                  # Mandatory architectural & Doxygen contract for Tier 1 plugins
├── HARDWARE.md                                      # ESP32 board recommendations & GPIO/PSRAM wiring notes
├── ESP32-PluginKernel/                              # [Main] Full Primary Controller Kernel
│   ├── ESP32_PluginKernel.ino                       # Tier 0 entry point: calls kernel.start() and deletes loopTask
│   ├── plugin_kernel.hpp                            # Tier 0 Primary kernel API & configuration
│   └── plugin_kernel.cpp                            # Tier 0 Primary kernel implementation
├── ESP32-PluginKernelLite/                          # [Lite] Autonomous Satellite Kernel (Async Event Queue)
│   ├── ESP32_PluginKernelLite.ino                   # Tier 0 entry point
│   ├── plugin_kernel.hpp                            # Identical Tier 0 API contract
│   └── plugin_kernel_lite.cpp                       # Tier 0 Lite implementation
├── ESP32-PluginKernelEdge/                          # [Edge] Zero-Task Sensor/Actuator Satellite Kernel
│   ├── ESP32_PluginKernelEdge.ino                   # Tier 0 entry point
│   ├── plugin_kernel.hpp                            # Identical Tier 0 API contract
│   └── plugin_kernel_edge.cpp                       # Tier 0 Edge implementation
├── ESP32-PluginKernalNano/                          # [Nano] < 250-Byte Remote I/O Proxy Kernel
│   ├── ESP32_PluginKernalNano.ino                   # Tier 0 entry point
│   ├── plugin_kernel.hpp                            # Identical Tier 0 API contract
│   └── plugin_kernel_nano.cpp                       # Tier 0 Nano implementation
└── ESP32-PluginKernelPico/                          # [Pico] ~60-Byte Intrusive Flash Linked-List Kernel
    ├── ESP32_PluginKernelPico.ino                   # Tier 0 entry point
    ├── plugin_kernel.hpp                            # Identical Tier 0 API contract
    └── plugin_kernel_pico.cpp                       # Tier 0 Pico implementation
```

---

## Getting Started (Arduino IDE)

1. **Install ESP32 Board Support:**
   * Open **File > Preferences** in the Arduino IDE and add the Espressif ESP32 board manager URL to *Additional Boards Manager URLs*.
   * Open **Tools > Board > Boards Manager**, search for **esp32** by Espressif Systems, and install (ESP32 Arduino Core 2.x or 3.x).
2. **Choose Your Hardware & Kernel Variant:**
   * Consult **[HARDWARE.md](./HARDWARE.md)** to match your ESP32 board (`ESP32-S3`, `WROVER-E`, `WROOM-32E`, `C6`, `C3`, `C2`, `H2`, or `S2`) to the best kernel folder.
   * Open `ESP32-PluginKernel`, `ESP32-PluginKernelLite`, `ESP32-PluginKernelEdge`, `ESP32-PluginKernalNano`, or `ESP32-PluginKernelPico`.
3. **Select Your Board & Partition Scheme:**
   * Select **Tools > Board > ESP32 Arduino > ESP32 Dev Module** (for WROOM-32E/WROVER-E), **ESP32S3 Dev Module** (for ESP32-S3), or **ESP32C3 / ESP32C6 / ESP32H2 Dev Module** for RISC-V boards.
   * Choose a partition scheme with OTA support (such as *Default 4MB with spiffs* or *Minimal SPIFFS*) if using wireless OTA updates.
4. **Drop In Tier 1 Plugins:**
   * Follow **[PLUGIN_RULES.md](./PLUGIN_RULES.md)** and copy any `.cpp` Tier 1 plugin into the active sketch folder. It will auto-register via `DEFINE_PLUGIN(...)` before `setup()` runs.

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
