# Hardware & ESP32 Board Recommendations (`ESP32-PluginKernelEdge`)

**`ESP32-PluginKernelEdge`** is the **Tier 3** zero-kernel-task satellite core (~2.5–3 KB static SRAM), doing everything `Nano` does plus **20-pin GPIO arbitration**, **shared-bus mutexes (`lockPin`/`unlockPin`)**, **self-healing pin-conflict auto-retry**, **automatic 5-tier boot sorting (`10 → 50`)**, **runtime settings (`varPtr` + Flash UI pointers)**, and **full `CAP_*` manifest streaming** via **`uart_edge.cpp`**—with **0 kernel FreeRTOS tasks**.

---

## Top Recommended ESP32 Boards

1. **ESP32-C6 (DevKitC / Mini) — *Best Multi-Protocol Zero-Task Edge Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz (+ 20 MHz LP core), **512 KB SRAM**, 4–8 MB Flash, 22–30 GPIOs, Wi-Fi 6 + BLE 5 + IEEE 802.15.4 (Thread/Zigbee).
   * **Why It Fits `Edge`:** Synchronous event dispatch avoids FreeRTOS task context-switching overhead on single-core RISC-V while preserving full pin-collision safety and `CAP_*` telemetry streaming.
2. **ESP32-C3 (DevKitM / Mini) — *Best Compact Single-Core Edge Satellite***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz, **400 KB SRAM**, 4 MB Flash, 22 GPIOs, Wi-Fi 4 + BLE 5.
   * **Why It Fits `Edge`:** `Edge`'s ~2.5–3 KB static footprint and zero kernel tasks leave maximum heap for multi-sensor drivers on 400 KB SRAM while allowing a remote `Main` Web UI to resolve pin conflicts over UART without rebooting.
3. **ESP32-S2 (Solo / Mini) — *Best USB-Native Sensor/Actuator Edge Node***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, **320 KB SRAM**, 4 MB Flash, **43 GPIOs**, native USB-OTG, DAC, and touch channels.
   * **Why It Fits `Edge`:** Skipping the background kernel event task saves critical stack RAM on 320 KB SRAM while exposing up to 43 GPIOs with full pin-conflict arbitration and shared-bus I2C/SPI locking.

---

## Pinout & Wiring Notes for `Edge`

* **Shared-Bus Arbitration (`I2C` / `SPI`):** When running multiple sensors on one `Edge` board (e.g., `i2c_bus.cpp` + `mpu6050.cpp`), `Edge` allocates a per-pin FreeRTOS mutex (`sharedBus = true`) so sensor reads never collide.
* **ESP32-C6 Strapping Pins:** Avoid external pull-downs on **`GPIO 8, 9`** (`GPIO 9` enters bootloader if LOW at reset) and keep **`GPIO 15`** clear of hard external loads during boot.
* **ESP32-C3 Strapping Pins:** Avoid external loads on **`GPIO 2, 8, 9`** at reset.
