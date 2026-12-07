# ESP32-PluginKernelEdge

> **GitHub About (<350 chars):** Tier 3 (~2.5-3KB SRAM) of the ESP32-PluginKernel ladder (Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main). Does everything Nano does plus 20-pin GPIO arbitration, shared-bus mutexes, self-healing conflict auto-retry, 5-tier boot sorting, and CAP_* discovery streaming, offloading async queues, NVS storage, and Web UI upstream.

**ESP32-PluginKernelEdge** is the **Tier 3** zero-kernel-task satellite core of the `ESP32-PluginKernel` family (**~2.5–3 KB static SRAM**). Built as a strict superset of `Nano`, it introduces full hardware GPIO pin arbitration, shared-bus mutexes, self-healing pin-conflict recovery, automatic boot-tier sorting, and `CAP_*` manifest streaming—with **0 kernel FreeRTOS tasks**.

---

## Superset Position (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`)

* **Everything `Nano` Does, PLUS:**
  * **20-Pin GPIO Arbitration & Shared-Bus Mutexes:** Prevents exclusive pin collisions and provides per-pin FreeRTOS mutexes (`ctx.lockPin()` / `ctx.unlockPin()`) for shared `I2C`/`SPI` buses.
  * **Self-Healing Conflict Auto-Retry:** Conflicted plugins stay registered-but-disabled and automatically start the instant a conflicting pin setting is updated—no reboot required.
  * **Automatic 5-Tier Boot Sorting:** Classifies and sorts up to 12 plugins (`STORAGE 10` → `LOGGING 20` → `DRIVER 30` → `FEATURE 40` → `INTERFACE 50`).
  * **Runtime Settings, Telemetry & `CAP_*` Streaming:** Binds `varPtr` settings with Flash UI pointers and streams full `CAP_NODE`, `CAP_PLG`, `CAP_PIN`, `CAP_EVT`, `CAP_SET`, `CAP_TEL`, `CAP_FN` manifests to `Main`.
* **What `Edge` Offloads to Higher Kernels (`Lite`, `Main`):**
  * Asynchronous FreeRTOS event queuing, early-boot log caching, NVS settings persistence, and Web UI hosting.

---

## Recommended Hardware & Paired Plugins

* **Best ESP32 Boards:** **ESP32-C6**, **ESP32-C3**, **ESP32-S2** *(see [HARDWARE.md](../HARDWARE.md))*.
* **Ideal Use Case:** Multi-sensor / multi-actuator single-core satellites (`i2c_bus.cpp` + `mpu6050.cpp` + `gpio_input.cpp` + `uart_edge.cpp`).

---

## Quick Start (Arduino IDE)

1. Open `ESP32_PluginKernelEdge.ino` in the Arduino IDE.
2. Copy your desired Tier 1 `.cpp` plugin(s) (e.g., `i2c_bus.cpp`, `mpu6050.cpp`, `uart_edge.cpp`) into this folder.
3. Select your ESP32 board and click **Upload**.

---

## License

Licensed under **AGPL-3.0**. Copyright (C) 2026 Rocky Andersen. See [LICENSE](../LICENSE).
