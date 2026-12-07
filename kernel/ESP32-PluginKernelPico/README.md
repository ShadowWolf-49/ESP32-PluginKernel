# ESP32-PluginKernelPico

> **GitHub About (<350 chars):** Base tier (~60B SRAM) of the ESP32-PluginKernel ladder (Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main). Drop in self-contained .cpp drivers with zero core edits. Handles intrusive Flash plugin lists, FNV-1a hashed 1-slot anti-echo events, hooks, and ASCII opcodes (P|W|A|R|D|C|), offloading pins, settings, and UI upstream.

**ESP32-PluginKernelPico** is the extreme-minimal **Tier 1 (Base Subset)** core of the `ESP32-PluginKernel` family. Using an intrusive Flash-resident linked list (`0` bytes of SRAM per plugin) and FNV-1a 16-bit event hashing (`0` bytes of event name tables), it runs standard `#include "plugin_kernel.hpp"` Tier 1 plugins in **~60 bytes of static SRAM** with **0 kernel FreeRTOS tasks**.

---

## Superset Position (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`)

* **What `Pico` Handles Locally:**
  * **Intrusive Flash Linked-List Registry:** Unlimited linked plugins (`0` bytes SRAM per plugin) with automatic duplicate-name suffixing (`name_2`, `name_3`).
  * **Zero-SRAM Hashed Event Bus:** 16-bit FNV-1a event hashing (`registerEventEmitter`, `findEventId`, `postEvent`, `postEventByName`, `postEventFromISR`) with a **1-slot synchronous subscriber** and `sourceTag` anti-echo filtering (paired out-of-the-box with `uart_pico.cpp`).
  * **Compact Hooks & Logging:** Up to **4 function hooks** (`exposeFunction` / `callFunction`) and **1 direct log sink** (`kernel.log`).
  * **Remote Raw GPIO / Command Opcodes:** Built-in `handleRemoteLine` parser (`Q`, `P|`, `W|`, `A|`, `R|`, `D|`, `C|`) and compact `H|` handshake.
* **What `Pico` Offloads to Higher Kernels (`Nano`, `Edge`, `Lite`, `Main`):**
  * Multi-subscriber event fan-out, GPIO pin-collision tables, shared-bus mutexes, runtime settings (`CAP_SET`), NVS persistence, and Web UI hosting.

---

## Recommended Hardware & Paired Plugins

* **Best ESP32 Boards:** **ESP32-C2 (ESP8684)**, **ESP32-C3 SuperMini**, **ESP32-H2** *(see [HARDWARE.md](../HARDWARE.md))*.
* **Ideal Use Case:** Dedicated single-sensor or single-transceiver micro-nodes (e.g., `mpu6050.cpp` IMU or `can_node.cpp` CAN interface) forwarding events upstream via **`uart_pico.cpp`**.

---

## Quick Start (Arduino IDE)

1. Open `ESP32_PluginKernelPico.ino` in the Arduino IDE.
2. Copy your desired Tier 1 `.cpp` plugin(s) (e.g., `mpu6050.cpp` + `uart_pico.cpp`) into this folder.
3. Select your ESP32 board and click **Upload**.

---

## License

Licensed under **AGPL-3.0**. Copyright (C) 2026 Rocky Andersen. See [LICENSE](../LICENSE).
