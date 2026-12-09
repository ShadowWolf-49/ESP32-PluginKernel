# Tier 1 Plugins & Core Extensions (`plugins/`)

Copy any `.cpp` from these folders into `ESP32_PluginKernel/`. Every file includes only `"plugin_kernel.hpp"`—no cross-includes, no `#ifdef` tier forks. Subfolders are for browsing; Arduino compiles everything flat inside `ESP32_PluginKernel/`.

Follow **[PLUGIN_RULES.md](../ESP32_PluginKernel/PLUGIN_RULES.md)** when adding new files.

---

## Folder Map

| Folder | Macro | Slot Cost | Role |
| :--- | :--- | :--- | :--- |
| **`extensions/`** | `DEFINE_CORE_EXTENSION` | `1` `kMaxKernelExts`, `0` `kMaxPlugins` | Core add-ons that declare `pk::` helpers in `plugin_kernel.hpp` |
| **`system/`** | `DEFINE_PLUGIN` | `1` `kMaxPlugins` | Node services (persistence, log sinks, shared bus setup) |
| **`drivers/`** | `DEFINE_PLUGIN` | `1` `kMaxPlugins` | Claimed GPIOs, remote pin opcodes, sensors, relays |
| **`features/`** | `DEFINE_PLUGIN` | `1` `kMaxPlugins` | Timers, rules, and state machines with no driver internals |
| **`comms/`** | `DEFINE_PLUGIN` | `1` `kMaxPlugins` | Link transports (`UART`, `RS-485`, `ESP-NOW`) |
| **`interfaces/`** | `DEFINE_PLUGIN` | `1` `kMaxPlugins` | Human and cloud endpoints (Wi-Fi, Web UI, MQTT, OTA) |

---

## What Exists Today

| File | Folder | Macro | Needs | Slot Impact | Definition |
| :--- | :--- | :--- | :--- | :--- |
| **`pk_wire.cpp`** | `extensions/` | `DEFINE_CORE_EXTENSION` | `"pico"` | `1` extension, `0` plugins, `0` hooks | "pk_wire": E|, F|, pk::pushHop / pk::popHop" |
| **`plugin_remote_gpio.cpp`** | `drivers/` | `DEFINE_PLUGIN` | `PICO` local & reachable | `1` plugin, `1` hook (`remote_gpio.line`) | "P|, W|, A|, R|, D| opcodes via claimPin(...)" |
| **`plugin_uart.cpp`** | `comms/` | `DEFINE_PLUGIN` | `ctx.dependsOn("pk_wire")` | `1` plugin, `1` hook (`uart_down.<slot>`) | "Point-to-point UART link + @hop return routing" |

Planned folders (`system/`, `features/`, `interfaces/`) hold future modules such as NVS `storage.load` / `storage.save` hooks, log sinks, shared I2C/SPI helpers, state machines, and UI bridges.

---

## Copy Recipes

### 1. Standalone Leaf (`Pico`)
* Copy: `plugins/drivers/plugin_remote_gpio.cpp` *(optional—skip if nothing sends `P|`/`W|`/`A|`/`R|`/`D|`)*
* Budget on `Pico`: `1 / 4` plugins, `1 / 4` hooks, `0 / 4` extensions.

### 2. Peer-to-Peer `Pico <-> Pico` Over UART
* Copy into both sketches:
  * `plugins/extensions/pk_wire.cpp`
  * `plugins/comms/plugin_uart.cpp`
  * `plugins/drivers/plugin_remote_gpio.cpp` *(only on boards that should obey remote pin commands)*
* Leave `kUartIsUpstreamLink = false` on both boards so unhandled frames do not ping-pong.
* Budget on `Pico`: `2 / 4` plugins, `2 / 4` hooks, `1 / 4` extensions.

### 3. Multi-Link Relay Node
* Copy `plugins/extensions/pk_wire.cpp` once.
* Copy `plugins/comms/plugin_uart.cpp` twice (for example `plugin_uart.cpp` and `plugin_uart_2.cpp`).
* In each copy, edit **Section 1**:
  * Distinct `kUartPort`, `kUartRxPin`, `kUartTxPin`
  * Distinct `kUartLinkSlot` (`1`, `2`, ...) so `uart_down.<slot>` hooks do not overwrite each other
  * Distinct `kUartPeerAddr` (`"1"`, `"2"`, ...) so `ChildId` stays unique on `Hub`
  * `kUartIsUpstreamLink = true` on **at most one** link (pointing toward a higher tier)
* Budget on `Pico`: `2 / 4` plugins (`3 / 4` with `remote_gpio`), `2 / 4` hooks (`3 / 4` with `remote_gpio`), `1 / 4` extensions.

---

## Rules of Thumb

* **Calling `pk::pushHop` / `pk::popHop`?** Include `plugins/extensions/pk_wire.cpp`. `ctx.dependsOn("pk_wire")` prevents startup if it is parked, and omitting the file fails at link time.
* **Want optional behavior instead?** Check `pk::hasFunction("...")` and keep a fallback—for example, `plugin_uart.cpp` still works when `plugin_remote_gpio.cpp` is absent.
* **Duplicating a plugin?** Never hardcode its name in logs or hooks; the kernel suffixes copies (`uart_2`, `uart_3`) before `onRegister(ctx)`.
* **Checking wiring?** Cross `TX <-> RX`, share `GND`, keep `Serial` (`UART0`) for USB, and check strapping pins in **[HARDWARE.md](../ESP32_PluginKernel/HARDWARE.md)**.
