# Changelog

All notable changes to the **ESP32-PluginKernel** family (`Pico`, `Nano`, `Edge`, `Lite`, and `Hub`) and its Tier 1 plugin catalog are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com), and this project adheres to [Semantic Versioning](https://semver.org).

---

## - 2026-12-08

### Added
* **Contiguous Tier Enforcement & Typed Overrides:**
  * Enforced `pico -> nano -> edge -> lite -> hub` with compile-time `static_assert` checks for skipped lower tiers.
  * Added typed `KernelOps` / `ContextOps` dispatch tables patched by tiers via `replaceOp(slot, replacement, prevOut)` (ignores `nullptr`).
  * Separated tier upgrades (`KernelTierOverlay` + `registerKernelTier(...)`) from additive core extensions (`DEFINE_CORE_EXTENSION` in `exts[kMaxKernelExts]`, `0` `kMaxPlugins` slots).
  * Added `initExtensions()`, `beginExtensions()`, and `endExtensions()` plus `ALLOW` / `DENY` hooks (`addEventPolicy`, `addSettingPolicy`).
* **Split Plugin Tier Gates & Dispatch Gating:**
  * Replaced single tier gating with `requireLocalTier(tier)` (on-chip) and `requireReachableTier(tier)` (`effectiveTier() = max(localTier(), networkTier())`), both defaulting to `PICO` and tightening monotonically.
  * Added boot-skip (with `WARN`, no slot consumed) when `localTier() < minLocalTier`.
  * Updated `ctx.dependsOn(...)` to check active tiers and core extensions before started plugins.
  * Added `ownerIdx` gating (`0xFF` = core/non-plugin) on subscribers and hooks, dependant-safe `end()` ordering, `markCapsDirty()`, and deferred `kernel.reconcile()`.
* **Capability Queries & Raw One-Hop Relay:**
  * Added `hasLocalSettings()`, `hasLocalTelemetry()`, `hasAsyncEvents()`, and `canRelayUpstream()`.
  * Added `setUpstreamRelay(...)`, `relayToUpstream(fromLink, line, hopsLeft)`, and `RelayStatus` with local fallback.
* **`Nano` Hardware Safety:**
  * Added `remoteOnly` `EventId` flags, lazy shared-bus GPIO mutexes (`ScopedBusLock`), and tracked pin ISR cleanup (`kMaxPins` stays `0` until `Edge`).
* **`Hub` Fleet Coordination & Sharding:**
  * Added transport-agnostic `ChildId` helpers (`makeChildId`, `formatChildKey`, `matchChildKey`), monotonic child leases (`touchRemoteChild`, `isChildOnline`, `markChildStale`), `pruneRemoteChild` vs. `forgetRemoteChild`, `dirty` remote writes + `ackRemoteSetting`, and `getFleetSummary`.
  * Added deterministic multi-Hub `ChildId` sharding (`HubPeer` + `isLocalHubOwner`) and split Hub remote caps (`16` children / `48` settings / `48` telemetry).
* **Extracted Plugins & Core Extensions:**
  * Added `plugins/extensions/pk_wire.cpp` (`"pk_wire"`: `E|`, `F|`, `pk::pushHop`, `pk::popHop`, declared in `plugin_kernel.hpp`).
  * Added `plugins/drivers/plugin_remote_gpio.cpp` (`P|`, `W|`, `A|`, `R|`, `D|` through `claimPin`).
  * Added `plugins/comms/plugin_uart.cpp` (`ctx.dependsOn("pk_wire")` and `uart_down.<slot>` return routing).

### Changed
* **Tier Naming, Folder Layout & Sizing (`24` Constants):**
  * Standardized Tier 5 as `Hub` (replacing `Main` in earlier notes).
  * Renamed `plugins/core/` to `plugins/system/` and added `plugins/extensions/`.
  * Set static `kBootLogSlots` to `6 / 8 / 10 / 12 / 14` across `Pico..Hub` and `kMaxPluginDeps` to `2 / 2 / 4 / 4 / 4`.
  * Chained `Edge`'s `attachPinISR` onto `Nano` via `prevOut` so exclusive pin claims run first, and cleared `missingDep` when disabling a parked plugin directly.
  * Guarded `Lite`'s `storage.load` to run once instead of reloading on `kernel.reconcile()` wakes.
  * Emitted `WARN` logs on full core tables, reserved tier names, and duplicate extensions, returning `false` instead of overwriting slot `0` or faking success.

### Removed
* Removed `MeshDelegate` (replaced by raw relay + `Hub` `ChildId` hosting).
* Removed `kernel.description` from `Pico` (moved to an `Edge`+ setting) and `LogStream` from core.
* Removed GPIO opcodes (`P|`, `W|`, `A|`, `R|`, `D|`) from `handleRemoteLine` (core keeps `Q` and `C|`).
* Moved `@hop` framing into `plugins/extensions/pk_wire.cpp` (no separate `pk_wire.hpp`), UI hints (`optionsCsv`, `stepHint`, `filterTags`) out of core descriptors, `resolveSerial` out of core, and `E|` / `F|` out of `KernelOps`.

---

## - 2026-12-07

### Added
* **Transparent Upstream Mesh Escalation (`MeshDelegate`):**
  * Added `pk::MeshDelegate` and `pk::registerMeshDelegate(...)` across all 5 kernels (`Pico`, `Nano`, `Edge`, `Lite`, `Main`).
  * Lower-tier kernels (`Pico`, `Nano`) transparently forward `kernel.description`, `getSetting*()`, `setSettingFromString()`, and `getTelemetry*()` requests upstream when connected over `uart_mesh`, while remaining 100% standalone when disconnected.
  * Hybrid local + upstream merging on `Edge` and `Lite` so Web UIs hosted on middle-tier boards seamlessly display both local and upstream settings/telemetry.
* **Optional Project Description (`kernel.description` & `kernel.hasDescription()`):**
  * Added `kernel.description` (defaulting to `""`) so About pages and UIs can display a project summary when set locally or inherited from an upstream `Main` hub (`DESC|<text>`), and automatically omit it when empty.
* **Kernel-Managed Concurrency, Timers, Mutexes & GPIO ISRs (`PluginContext`):**
  * Added uniform `ctx.spawnTask(...)` / `ctx.stopTask(...)` across all 5 kernels with automatic tier-based CPU core pinning (`DRIVER`/`FEATURE` → Core 1, `STORAGE`/`LOGGING`/`INTERFACE` → Core 0, clamped safely via `kernel.resolveCore(...)`).
  * Added `ctx.everyMs(...)`, `ctx.onceMs(...)`, and `ctx.cancelTimer(...)` backed by `esp_timer` so periodic plugins do not need dedicated FreeRTOS task stacks.
  * Added `ctx.createMutex()`, `ctx.lock(...)`, `ctx.unlock(...)`, and `ctx.destroyMutex(...)`.
  * Added `ctx.attachPinISR(...)` and `ctx.detachPinISR(...)` for clean interrupt lifecycle management.
* **Self-Contained Minimal Plugin Template (`minimal_plugin.cpp`):**
  * Added bare-minimum, warning-free Tier 1 plugin skeleton with inline usage instructions.

### Changed
* **Strict Leaf-Endpoint Role for `Pico` (~64 B SRAM):**
  * Scoped `ESP32-PluginKernelPico` strictly as a 1-subscriber leaf endpoint (`s_evtHandler`), designating `ESP32-PluginKernalNano` (4 sync subscribers, `< 350 B` SRAM) as the first multi-UART relay tier.
* **Documentation & Hardware Guides:**
  * Updated root `README.md`, `HARDWARE.md`, `plugins/README.md`, `plugins/uart_mesh/README.md`, and per-kernel `README.md` / `HARDWARE.md` files with multi-kernel capability inheritance, standalone plugin limits, and tier upgrade triggers.

---

## - 2026-12-06

### Added
* **Strict 5-Tier Superset Escalation Ladder (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`):**
  * **`ESP32-PluginKernelPico` (Tier 1 — Base Subset):** Intrusive Flash linked-list plugin registry (`0 B/plugin`), FNV-1a 16-bit event hashing, 1-slot sync anti-echo dispatch, 4 hooks, 1 log sink, and compact ASCII opcodes (`H|`, `Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|`).
  * **`ESP32-PluginKernalNano` (Tier 2):** Everything in `Pico` plus 4 synchronous event subscriber slots, 8 hooks, 2 log sinks, and numeric `emitNanoEvent` (`E|`) / `emitNanoFault` (`F|`) emitters.
  * **`ESP32-PluginKernelEdge` (Tier 3):** Everything in `Nano` plus 20-pin GPIO arbitration, shared-bus mutexes (`lockPin`/`unlockPin`), self-healing pin-conflict auto-retry, automatic 5-tier boot sorting (`10 → 50`), runtime settings (`varPtr` + Flash UI pointers), and `CAP_*` capability manifest streaming.
  * **`ESP32-PluginKernelLite` (Tier 4):** Everything in `Edge` plus dedicated `lite_evt_task` (24-slot async FreeRTOS event queue + `postEventFromISR`) and a 12-line early-boot log cache.
  * **`ESP32-PluginKernel` (Tier 5 — Main):** Full primary controller & federation hub with 48-slot async queue (`pk_evt_task`), rich UI setting descriptors, NVS storage integration (`storage.load`/`save`), dynamic remote satellite hosting (`CAP_SET` / `CAP_TEL`), `setPluginEnabled`, and FreeRTOS task stack watermark diagnostics.
* **5-Tier `uart_mesh` Federation Suite (`plugins/uart_mesh/`):**
  * Created `uart_pico.cpp`, `uart_nano.cpp`, `uart_edge.cpp`, `uart_lite.cpp`, and `uart_hub.cpp` aligned 1-to-1 with the 5 kernel tiers.
* **Duplicate-Plugin Auto-Numbering & Anti-Echo Routing:**
  * Automatic name suffixing (`name_2`, `name_3`) when duplicate `.cpp` plugins are dropped into the same sketch folder, paired with `sourceTag` anti-echo event filtering.

---

## - 2026-12-05

### Added
* **Initial 2-Tier `ESP32-PluginKernel` Architecture:**
  * Domain-blind Tier 0 kernel (`plugin_kernel.hpp` + `plugin_kernel.cpp`) and self-registering Tier 1 `.cpp` plugin contract (`DEFINE_PLUGIN(...)`).
  * Dual-core FreeRTOS task separation (`Core 1` real-time event loop vs. `Core 0` async I/O & networking) with `kernel.resolveCore(...)` single-core compatibility.
  * Unified stream and `printf`-style logger (`kernel.log`) and editable controller friendly name (`kernel.name`).
