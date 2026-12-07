# Hardware & ESP32 Board Recommendations (`ESP32-PluginKernelPico`)

**`ESP32-PluginKernelPico`** is the extreme-minimal **Tier 1 (Base Subset)** core (~60 bytes static SRAM, intrusive Flash linked list, FNV-1a 16-bit event hashing, 1-slot sync anti-echo dispatch, and 0 kernel FreeRTOS tasks). It is tailored for single-purpose sensor drivers, CAN nodes, and ultra-low-power micro-controllers where pins are fixed in firmware and events forward straight upstream via **`uart_pico.cpp`**.

---

## Top Recommended ESP32 Boards

1. **ESP32-C2 (ESP8684-WROOM / Mini) — *Best Ultra-Constrained SRAM Target***
   * **Specs:** Single-Core 32-bit RISC-V @ 120 MHz, **272 KB SRAM**, 2–4 MB Flash, 14 GPIOs, Wi-Fi 4 + BLE 5.
   * **Why It Fits `Pico`:** Built specifically for minimal BOM cost with only 272 KB SRAM; `Pico`'s ~60-byte static footprint and intrusive Flash linked list consume virtually zero RAM and zero boot-sorting cycles.
2. **ESP32-C3 SuperMini — *Best Dedicated Single-Sensor / Relay Micro-Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz, **400 KB SRAM**, 4 MB Flash, 11–13 accessible castellated GPIOs, stamp-sized PCB (~22 × 18 mm) with USB-C.
   * **Why It Fits `Pico`:** Tiny physical size and low cost make it ideal for dedicating an entire micro-board to one self-contained driver plugin (e.g., an MPU6050 IMU, rotary encoder, or CAN transceiver) with instant startup.
3. **ESP32-H2 (Mini / DevKitM) — *Best Low-Power IEEE 802.15.4 / BLE Edge Actuator***
   * **Specs:** Single-Core 32-bit RISC-V @ 96 MHz, **320 KB SRAM**, 4 MB Flash, BLE 5.3 + Thread / Zigbee (no Wi-Fi radio, ultra-low active power).
   * **Why It Fits `Pico`:** Lower 96 MHz clock and 320 KB SRAM reward zero-overhead, zero-task execution while running a Tier 1 sensor or actuator plugin on top of Thread/Zigbee stacks.

---

## Pinout & Wiring Notes for `Pico`

* **No Local Pin-Collision Table:** `Pico` treats `ctx.claimPin(...)` as a compile-time no-op (`true`), so verify your sensor and `uart_pico` RX/TX GPIOs manually before flashing.
* **ESP32-C3 / C2 Strapping Pins:** Avoid external pull-downs on **`GPIO 2, 8, 9`** (`GPIO 9` enters ROM download mode if pulled LOW at reset; `GPIO 8` must stay HIGH during flash boot).
* **ESP32-H2 Strapping Pins:** Keep **`GPIO 2, 3, 8, 9`** free of hard external pulls at reset.
* **Recommended UART Pins (`uart_pico.cpp`):**
  * **ESP32-C3 SuperMini:** `RX = GPIO 20`, `TX = GPIO 21` (or `GPIO 4` / `GPIO 5`).
  * **ESP32-C2:** `RX = GPIO 19`, `TX = GPIO 20` (or `GPIO 6` / `GPIO 7`).
