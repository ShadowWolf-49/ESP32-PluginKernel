# ESP32-PluginKernalNano

> **GitHub About (<350 chars):** Tier 2 (<350B SRAM) of the ESP32-PluginKernel ladder (Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main). Does everything Pico does plus 4 sync anti-echo event subscribers, 8 hooks, 2 log sinks, and numeric E|/F| event/fault reporting, offloading pin arbitration, boot sorting, settings, NVS storage, and Web UI upstream.

**ESP32-PluginKernalNano** is the **Tier 2** core of the `ESP32-PluginKernel` family (**< 350 bytes static SRAM**). Built as a strict superset of `Pico`, it adds multi-subscriber synchronous event routing, expanded hook/log capacity, and compact numeric event/fault reporting while remaining ultra-lean on RAM-constrained chips.

---

## Superset Position (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`)

* **Everything `Pico` Does, PLUS:**
  * **Multi-Subscriber Event Dispatch (`4` Slots):** Allows local plugins to subscribe and react to events *while* `uart_nano.cpp` or `uart_pico.cpp` forwards events upstream simultaneously with `sourceTag` anti-echo protection.
  * **Expanded Hooks & Logging:** Up to **8 function hooks** (`2x` Pico) and **2 simultaneous log sinks** (`2x` Pico).
  * **Numeric Event & Fault Emitters:** Built-in `emitNanoEvent` (`E|<evtId>|<val>`) and `emitNanoFault` (`F|<codeId>|<arg>`) alongside `Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|` remote GPIO/command execution.
* **What `Nano` Offloads to Higher Kernels (`Edge`, `Lite`, `Main`):**
  * GPIO pin-collision tables, shared-bus mutexes, automatic 5-tier boot sorting, runtime settings (`CAP_SET`), NVS persistence, and Web UI hosting.

---

## Recommended Hardware & Paired Plugins

* **Best ESP32 Boards:** **ESP32-C3 SuperMini**, **ESP32-C2 (ESP8684)**, **ESP32-S2 Mini** *(see [HARDWARE.md](../HARDWARE.md))*.
* **Ideal Use Case:** Thin UART I/O expanders (`uart_nano.cpp` controlled via `uart_hub.nano*` hooks) or small multi-plugin sensor/relay nodes.

---

## Quick Start (Arduino IDE)

1. Open `ESP32_PluginKernalNano.ino` in the Arduino IDE.
2. Copy your desired Tier 1 `.cpp` plugin(s) (e.g., `uart_nano.cpp`, `gpio_input.cpp`, `relay_out.cpp`) into this folder.
3. Select your ESP32 board and click **Upload**.

---

## License

Licensed under **AGPL-3.0**. Copyright (C) 2026 Rocky Andersen. See [LICENSE](../LICENSE).
