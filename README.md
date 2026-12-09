# ESP32-PluginKernel

A deterministic, domain-blind **2-Tier Plugin Kernel Family** built for the **Arduino IDE** and **ESP32** microcontrollers. It separates real-time hardware I/O, sensor sampling, and event routing from networking, web portals, storage, and background logging—while scaling across **5 contiguous kernel tiers** (`Pico`, `Nano`, `Edge`, `Lite`, and `Hub`) by adding or removing overlay `.cpp` files in your sketch folder.

---

## Overview

Embedded projects get tangled fast when hardware drivers, state machines, NVS settings, logging, and web interfaces share global headers or block the same CPU core. `ESP32-PluginKernel` splits the build into two layers:

* **Tier 0 (`plugin_kernel` — Base + Contiguous Overlays):** A domain-blind core with no hardcoded pins or application logic. Start with `plugin_kernel.hpp` + `plugin_kernel_pico.cpp`, then add `_nano.cpp`, `_edge.cpp`, `_lite.cpp`, and `_hub.cpp` in order. Missing a lower tier below a higher tier fails at compile time (`static_assert`), and higher tiers patch `KernelOps` / `ContextOps` through `replaceOp(...)` without removing a function unless they supply a typed replacement.
* **Tier 1 (Droppable Plugins & Core Extensions):** Self-contained `.cpp` modules that include only `"plugin_kernel.hpp"` with no cross-includes and no `#ifdef` tier branches. Plugins register via `DEFINE_PLUGIN(...)`; additive core extensions register via `DEFINE_CORE_EXTENSION(...)`.

---

## Key Features

* **Contiguous 5-Tier Overlay Ladder (`pico -> nano -> edge -> lite -> hub`):**
  * Leaving out `nano` when `edge`+ is present—or leaving out `edge` for `lite`+ or `lite` for `hub`—fails at compile time instead of running half-wired.
  * Each tier `.cpp` follows **3 learner sections**:
    1. **Section 1: User-Configurable Settings** — Editable `constexpr` defaults (`k*CoreName`, `k*DefaultName`, version numbers, and tier knobs).
    2. **Section 2: Overrides of Earlier Tier Functions** — Explicit `replaceOp(...)` patches (plus `prevOut` chaining where tiers layer behavior).
    3. **Section 3: New Capabilities Added in This Tier** — Features introduced at that tier.
* **Additive Core Extensions & `ALLOW` / `DENY` Policies:**
  * Tier upgrades use `registerKernelTier(...)` outside `exts[]`, so `kMaxKernelExts` (`4 / 6 / 8 / 10 / 12`) belongs to additive core extensions (`DEFINE_CORE_EXTENSION`).
  * Core extensions use `0` `kMaxPlugins` slots, declare their `pk::` helpers in `plugin_kernel.hpp`, and satisfy `ctx.dependsOn("<ext>")`.
  * `addEventPolicy(...)` and `addSettingPolicy(...)` gate events and setting writes without replacing tier code.
* **Portable Tier Gates & Honest Fallbacks:**
  * Plugins default to `PICO` for both `requireLocalTier(...)` (on-chip) and `requireReachableTier(...)` (`effectiveTier() = max(localTier(), networkTier())`).
  * Impossible `minLocalTier` plugins boot-skip with a `WARN` instead of burning a `kMaxPlugins` slot.
  * Every event subscriber and hook tracks `ownerIdx` (`0xFF` = core/non-plugin) so stopped plugins stop receiving callbacks without unsubscribing.
  * Shutdown stops dependants before providers; `kernel.reconcile()` drains deferred `tierDirty` and `capsDirty` outside ISRs and RX callbacks.
* **Duplicate-Plugin Auto-Numbering:**
  * Drop multiple copies of a plugin (such as two UART links) into one sketch; subsequent instances auto-suffix (`name_2`, `name_3`) before `onRegister` runs.
* **Anti-Echo Event Filtering (`sourceTag`) & `remoteOnly` Flags:**
  * Bridges tag injected remote events with a per-link `sourceTag` to stop echo loops; `Nano`+ adds hashed `remoteOnly` `EventId` flags.
* **Pin Arbitration & Hardware Safety (`Nano` + `Edge`):**
  * `Nano` adds lazy shared-bus GPIO mutexes (`ScopedBusLock`) and tracked ISR teardown.
  * `Edge` adds exclusive/shared pin claims (`purpose` labels) and chains `attachPinISR` onto `prevOut` so claims run first.
* **Universal ESP32 Silicon Portability (Zero `#ifdef`):**
  * Works across **ESP32, ESP32-S2, ESP32-S3, ESP32-C3, ESP32-C6, and ESP32-H2** with `resolveCore(...)` and `isValidGpio(...)` (board UART lookup lives in plugin config or an optional helper).
* **Static Early-Boot Log Cache (`6 -> 8 -> 10 -> 12 -> 14` Lines):**
  * Built into `Pico` so all 5 tiers buffer startup lines before the first `registerLogSink(...)` replays them.
---

## Architecture

### 2-Tier Plugin Design

```text
+-----------------------------------------------------------------------------+

|              TIER 1: DROPPABLE PLUGINS & CORE EXTENSIONS                    |
|    (Uniform #include "plugin_kernel.hpp"; zero cross-includes or #ifdefs)   |
|                                                                             |
|  [extensions/]        DEFINE_CORE_EXTENSION (0 plugin slots)                |
|  [Tier 10: STORAGE]   Persistence & state backup plugins                    |
|  [Tier 20: LOGGING]   Serial, network, or ring-buffer log sink plugins      |
|  [Tier 30: DRIVER]    Hardware buses, GPIO, PWM, ADC & sensor drivers       |
|  [Tier 40: FEATURE]   State machines, timers & automation logic             |
|  [Tier 50: INTERFACE] User interfaces, network bridges & external endpoints |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+

|              TIER 0: CONTIGUOUS DOMAIN-BLIND CORE KERNEL                    |
|   ESP32-PluginKernel.ino  +  plugin_kernel.hpp  +  plugin_kernel_pico.cpp   |
|   Contiguous Overlays: _nano.cpp  ->  _edge.cpp  ->  _lite.cpp  -> _hub.cpp |
+-----------------------------------------------------------------------------+
```

### Dual-Core FreeRTOS Allocation (`Lite` & `Hub` Kernels)

| CPU Core | Assigned Tasks | Role |
| :--- | :--- | :--- |
| **Core 1 (`APP_CPU`)** | `pk_lite_evt` (`plugin_kernel_lite.cpp`) + Real-Time `DRIVER` / `FEATURE` tasks | Async event dispatch, fast GPIO polling, PWM, and sensor sampling |
| **Core 0 (`PRO_CPU`)** | `INTERFACE` & Async I/O tasks (networking, log workers, transports) | Network traffic, flash writes, and serial output without stalling Core 1 |

*(On single-core chips such as ESP32-C3, ESP32-C6, ESP32-C2, ESP32-H2, and ESP32-S2, `resolveCore(...)` maps tasks to Core `0`.)*

---

## Choosing the Right Kernel Tier

For ESP32 chip comparisons, board picks, and GPIO strapping/PSRAM notes, see **[HARDWARE.md](./HARDWARE.md)**.

### 1. When to Use Each Kernel Tier

* **Tier 1 — `Pico` (`plugin_kernel_pico.cpp`):**
  * Smallest static SRAM footprint for standalone leaves or peer-to-peer nodes (a single `Pico` is a valid network).
  * Includes FNV-1a filtered `subscribeEvent(...)` + wildcard `subscribeAllEvents(...)`, `ownerIdx`-gated subs/hooks, `2` `dependsOn` slots, `H|...`, `Q`/`C|`, capability queries, and the raw one-hop relay seam.
  * Remote GPIO opcodes (`P|`, `W|`, `A|`, `R|`, `D|`) live in `plugin_remote_gpio.cpp` instead of core; `E|`, `F|`, and `@hop` live in the `"pk_wire"` core extension (`pk_wire.cpp`, `pk::pushHop` / `pk::popHop`).
* **Tier 2 — `Nano` (+ `plugin_kernel_nano.cpp`):**
  * Hardware-safe field node: adds `remoteOnly` `EventId` echo suppression (`8`), lazy shared-bus GPIO mutexes (`4` + `ScopedBusLock`), and tracked pin ISR cleanup (`4`) while keeping `kMaxPins == 0`.
* **Tier 3 — `Edge` (+ `plugin_kernel_edge.cpp`):**
  * Zero-kernel-task configurable node (`0` kernel FreeRTOS tasks; synchronous events).
  * Adds 5-tier boot sorting (`10 -> 50`), `4` `dependsOn` slots, runtime `setPluginEnabled(...)` dependant cascade, `24`-entry named event table, `20`-pin arbitration, local settings (including `kernel.description`) + setting policies, local telemetry, and `CAP_*`.
* **Tier 4 — `Lite` (+ `plugin_kernel_lite.cpp`):**
  * Real-time / busy standalone node: adds the `24`-slot FreeRTOS event queue (`pk_lite_evt`), `IRAM_ATTR` `postEventFromISR(...)`, and opportunistic `storage.load` (once) / `storage.save` (`kLiteAutoSaveNvs`) hooks.
* **Tier 5 — `Hub` (+ `plugin_kernel_hub.cpp`):**
  * Fleet coordinator: adds `ChildId` leases (`touchRemoteChild`, `isChildOnline`, `markChildStale`), `pruneRemoteChild` vs. `forgetRemoteChild`, `dirty` remote writes + `ackRemoteSetting`, fleet counters (`getFleetSummary`), deterministic multi-Hub `ChildId` sharding (`isLocalHubOwner`), and `12` task stack watermarks.
  * Adding a second `Hub` partitions children by `ChildId` (`16 -> 32` children, `48 -> 96` remote settings, `48 -> 96` remote telemetry across the pair) without mirroring SRAM.

### 2. Kernel Tier Comparison & Auto-Scaled Capacities

| Constant / Capability | **1. `Pico`** | **2. `Nano`** | **3. `Edge`** | **4. `Lite`** | **5. `Hub`** |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **`kMaxPlugins`** | `4` | `8` | `12` | `16` | `20` |
| **`kMaxEventSubs`** | `4` | `8` | `16` | `32` | `48` |
| **`kMaxHooks`** | `4` | `8` | `16` | `20` | `24` |
| **`kMaxLogSinks`** | `1` | `2` | `2` | `2` | `4` |
| **`kBootLogSlots`** (static) | `6` (`64 B`) | `8` (`64 B`) | `10` (`128 B`) | `12` (`128 B`) | `14` (`128 B`) |
| **`kMaxDeviceNameLen`** | `20` | `24` | `32` | `32` | `32` |
| **`kMaxPluginDeps`** | `2` | `2` | `4` | `4` | `4` |
| **`kMaxKernelExts`** | `4` | `6` | `8` | `10` | `12` |
| **`kMaxEventPolicies` / `Setting`** | `2` / `0` | `2` / `0` | `4` / `4` | `4` / `4` | `4` / `4` |
| **`kMaxRemoteOnlyEvents`** | `0` | `8` | `8` | `8` | `12` |
| **`kMaxBusMutexes` / `TrackedIsrs`** | `0` / `0` | `4` / `4` | `6` / `8` | `8` / `10` | `8` / `12` |
| **`kMaxPins`** (arbitration) | `0` | `0` | `20` | `24` | `28` |
| **`kHasEventTable` / `kMaxEvents`** | `false` / `0` | `false` / `0` | `true` / `24` | `true` / `24` | `true` / `32` |
| **Local Settings / Telemetry** | `0` / `0` | `0` / `0` | `24` / `16` | `32` / `24` | `48` / `32` |
| **`kEventQueueLen`** | `0` (Sync) | `0` (Sync) | `0` (Sync) | `24` (`pk_lite_evt`) | `32` (`pk_lite_evt`) |
| **Hub Remote (`Children`/`Set`/`Tel`)** | `0` / `0` / `0` | `0` / `0` / `0` | `0` / `0` / `0` | `0` / `0` / `0` | `16` / `48` / `48` |
| **`kMaxTaskStacks`** | `0` | `0` | `0` | `0` | `12` |

*(Tip: You can clamp down to a lower tier `1..5` without deleting files by setting `constexpr uint8_t kKernelTier = 1;` at the top of `plugin_kernel.hpp`. Local tier sets what one board guarantees alone; extra nodes scale partitioned load, not local table bounds.)*
---

## Writing Portable Plugins

1. **Initialize bound C++ variables directly:** `exposeSetting(...)` returns `false` below `Edge` and leaves your variable untouched.
2. **Declare `dependsOn(...)` explicitly:** `Pico` and `Nano` run registration order rather than `Edge`'s 5-tier boot sort.
3. **Call `requireLocalTier(...)` first in `onRegister`:** Keep both tier gates at their `PICO` default unless the plugin truly has no standalone job.
4. **Make `begin()` and `end()` re-entrant:** Clear timers, tasks, and pin claims in `end()`.
5. **Never pass raw `fromLink` integers to `Hub`:** Normalize peer identity once with `makeChildId(transportTag, localAddr, out)`.

---

## Repository Structure

```text
├── ESP32_PluginKernel/                        # Unified Sketch Folder
│   ├── README.md                              # Project overview & quick-start guide
│   ├── PLUGIN_RULES.md                        # Architectural & Doxygen contract for Tier 1 plugins
│   ├── HARDWARE.md                            # ESP32 board recommendations & GPIO/PSRAM wiring notes
│   ├── LEARNING.md                            # C++ & ESP32 guide built around this codebase
│   ├── ESP32_PluginKernel.ino                 # Calls kernel.start() and deletes loopTask
│   ├── plugin_kernel.hpp                      # API, contiguous static_asserts, KernelOps & limits
│   ├── plugin_kernel_pico.cpp                 # [Tier 1 Base] Core, FNV-1a events, relay & ChildId helpers
│   ├── plugin_kernel_nano.cpp                 # [Tier 2 Overlay] remoteOnly flags, bus mutexes & tracked ISRs
│   ├── plugin_kernel_edge.cpp                 # [Tier 3 Overlay] Boot sort, pin arbiter, settings, telemetry & CAP_*
│   ├── plugin_kernel_lite.cpp                 # [Tier 4 Overlay] Async queue, ISR posting & storage hooks
│   └── plugin_kernel_hub.cpp                  # [Tier 5 Overlay] ChildId hosting, leases, sharding & stack stats
└── plugins/                                   # Copy any .cpp into ESP32_PluginKernel/
    ├── README.md                              # Catalog & recipes
    ├── extensions/                            # DEFINE_CORE_EXTENSION (0 plugin slots, 1 kMaxKernelExts slot)
    │   └── pk_wire.cpp                        # "pk_wire": E|, F|, pk::pushHop / pk::popHop
    ├── system/                                # Node services (persistence, log sinks, shared buses)
    ├── comms/                                 # Link transports (ESP-NOW, RS-485, UART)
    │   └── plugin_uart.cpp                    # Point-to-point UART link + @hop return routing
    ├── drivers/                               # Hardware & wire I/O (sensors, relays, GPIO)
    │   └── plugin_remote_gpio.cpp             # P|, W|, A|, R|, D| opcodes via claimPin(...)
    ├── features/                              # Pure automation rules, timers & state machines
    └── interfaces/                            # Human & cloud endpoints (Wi-Fi, Web UI, MQTT, OTA)
```

### Understanding the 6 Plugin Folders (`plugins/`)

Even though every `.cpp` compiles in the same `ESP32_PluginKernel/` sketch folder, grouping them into six subfolders separates core extensions from node services and drivers:

| Folder | Registration | Typical Boot Tier | Main Responsibility | Examples |
| :--- | :--- | :---: | :--- | :--- |
| **`extensions/`** | `DEFINE_CORE_EXTENSION` | Before plugins | **Core Add-Ons:** Extends kernel capabilities without spending a `kMaxPlugins` slot. | `pk_wire.cpp` (`"pk_wire"`), future `ext_ui_schema.cpp` |
| **`system/`** | `DEFINE_PLUGIN` | `STORAGE (10)`<br>`LOGGING (20)`<br>`DRIVER (30)` | **Node Services:** Persistence, log sinks, and shared I2C/SPI bus setup. | `storage.cpp`, `logging.cpp`, `i2c_bus.cpp`, `spi_bus.cpp` |
| **`drivers/`** | `DEFINE_PLUGIN` | `DRIVER (30)` | **Hardware & Pin I/O:** Claimed GPIOs, remote pin opcodes, PWM, ADC, and sensors. | `plugin_remote_gpio.cpp`, `mpu6050.cpp`, `can_node.cpp`, `relay_out.cpp` |
| **`features/`** | `DEFINE_PLUGIN` | `FEATURE (40)` | **Automation Logic:** Timers, rules, and state machines without driver internals. | `state_machine.cpp`, `heartbeat.cpp` |
| **`comms/`** | `DEFINE_PLUGIN` | `FEATURE (40)` | **Link Transports:** UART, RS-485, or ESP-NOW bridges (`ctx.dependsOn("pk_wire")` when needed). | `plugin_uart.cpp` |
| **`interfaces/`** | `DEFINE_PLUGIN` | `INTERFACE (50)` | **Human & Cloud Endpoints:** Wi-Fi, Web UI, MQTT, and OTA (often Core `0`). | `wifi_manager.cpp`, `web_ui.cpp`, `mqtt_bridge.cpp`, `ota_update.cpp` |

#### How Data Flows Between Layers
1. **`extensions/`** activate before plugins start (`pk_wire.cpp` satisfies `ctx.dependsOn("pk_wire")`).
2. **`system/`** starts node services (`storage.cpp` loads saved values once on `Lite`+, `logging.cpp` attaches a sink and replays static boot logs).
3. **`drivers/`** claim pins, sample hardware, execute remote GPIO opcodes, and post events (`BTN_PRESS`, `IMU_TILT`).
4. **`features/`** react to events and invoke hooks on drivers.
5. **`comms/`** exchange `H|...` / `CAP_*`, run `Q`/`C|` and `remote_gpio.line`, pop `@hop` return frames, refresh `ChildId` leases, relay unhandled lines upstream when configured, and drain `kernel.reconcile()`.
6. **`interfaces/`** expose local and `Hub`-hosted remote settings and telemetry.

---

## Getting Started (Arduino IDE)

1. **Install ESP32 Board Support:**
   * Open **File > Preferences** in the Arduino IDE and add the Espressif ESP32 board manager URL to *Additional Boards Manager URLs*.
   * Open **Tools > Board > Boards Manager**, search for **esp32** by Espressif Systems, and install (ESP32 Arduino Core 2.x or 3.x).
2. **Choose Your Hardware & Kernel Tier:**
   * Check **[HARDWARE.md](./HARDWARE.md)** for board and pin guidance.
   * Keep `plugin_kernel.hpp` + `plugin_kernel_pico.cpp` in `ESP32_PluginKernel/`, and add `_nano.cpp`, `_edge.cpp`, `_lite.cpp`, and/or `_hub.cpp` without skipping any lower tier.
3. **Select Your Board & Partition Scheme:**
   * Select **Tools > Board > ESP32 Arduino > ESP32 Dev Module** (WROOM-32E/WROVER-E), **ESP32S3 Dev Module** (ESP32-S3), or **ESP32C3 / ESP32C6 / ESP32H2 Dev Module** (RISC-V).
   * Pick an OTA partition scheme if using wireless updates.
4. **Drop In Tier 1 Plugins:**
   * Follow **[PLUGIN_RULES.md](./PLUGIN_RULES.md)** and copy any `.cpp` into `ESP32_PluginKernel/` (include `plugins/extensions/pk_wire.cpp` for transports using `ctx.dependsOn("pk_wire")`). `kernel.description` is configured via `setSettingFromString("kernel.description", ...)` on `Edge`+ rather than a sketch property.

---

## Contributing

Contributions, bug reports, and new Tier 1 plugins are welcome under the same **AGPL-3.0** license.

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
