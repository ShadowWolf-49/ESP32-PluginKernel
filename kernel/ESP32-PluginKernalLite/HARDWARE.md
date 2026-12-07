# Hardware & ESP32 Board Recommendations (`ESP32-PluginKernelLite`)

**`ESP32-PluginKernelLite`** is the **Tier 4** autonomous satellite and multi-hop relay core (~4–5 KB static SRAM), doing everything `Edge` does plus a **dedicated FreeRTOS event dispatcher (`lite_evt_task` + 24-slot async queue + ISR queue posting)**, a **12-line early-boot log cache**, and **multi-hop satellite pass-through** via **`uart_lite.cpp`**. It offloads NVS persistence (`storage.load`/`save`), remote satellite hosting, and Web UI to `Main`.

---

## Top Recommended ESP32 Boards

1. **ESP32-WROOM-32E (4–16 MB Flash) — *Best Dual-Core Autonomous Satellite***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz (ECO V3), **520 KB SRAM**, 26 usable GPIOs, 3 hardware UARTs, Wi-Fi 4 + Classic BT & BLE 4.2.
   * **Why It Fits `Lite`:** Dedicated **`Core 1`** runs `lite_evt_task` and high-speed sensor/PWM control loops while **`Core 0`** handles `uart_lite` or wireless transport without jitter.
2. **ESP32-S3 (WROOM-1 / N8 — No PSRAM) — *Best High-GPIO Satellite & Multi-UART Hub Relay***
   * **Specs:** Dual-Core Xtensa LX7 @ 240 MHz, **512 KB SRAM**, 8 MB Flash, up to **45 usable GPIOs**, 3 UARTs, 2 I2C, 4 SPI.
   * **Why It Fits `Lite`:** Ideal when a satellite needs high pin count or multiple `uart_lite` relay ports (`uart_lite.cpp` + `uart_lite_2.cpp` + `uart_lite_3.cpp`) bridging downstream `Pico`/`Nano`/`Edge` nodes up to `Main` without paying for PSRAM.
3. **ESP32-C6 — *Best Modern Wi-Fi 6 / Thread Autonomous Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz (+ 20 MHz LP core), **512 KB SRAM**, Wi-Fi 6 + BLE 5 + IEEE 802.15.4.
   * **Why It Fits `Lite`:** Generous 512 KB SRAM easily hosts `Lite`'s 24-slot async event queue and autonomous state machines, while `kernel.resolveCore(1)` safely pins `lite_evt_task` to Core `0`.

---

## Pinout & Wiring Notes for `Lite`

* **Classic ESP32 (`WROOM-32E`) Input-Only Pins:** **`GPIO 34, 35, 36, 39`** have **no internal pull-up/pull-down resistors** and cannot be used as `OUTPUT` or UART `TX`.
* **Classic ESP32 Strapping Pins:** Avoid external pull-ups on **`GPIO 12`** (sets flash voltage; pulling HIGH blocks boot) and keep **`GPIO 0, 2, 5, 15`** clear of hard external loads at reset.
* **Internal Flash Pins (Never Claim):** **`GPIO 6–11`** on `WROOM-32E`; **`GPIO 26–32`** on `ESP32-S3`.
