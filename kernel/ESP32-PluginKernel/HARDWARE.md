# Hardware & ESP32 Board Recommendations (`ESP32-PluginKernel` — Main Kernel)

**`ESP32-PluginKernel` (Main Kernel)** is the **Tier 5 (Full Primary Controller & Hub)** core (~8–10 KB static SRAM). Sitting at the top of the `Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main` ladder, it handles everything locally—dual-core 48-slot async event routing (`pk_evt_task`), full UI setting descriptors, NVS persistence (`storage.load`/`save`), dynamic remote satellite hosting (`CAP_SET` / `CAP_TEL` via **`uart_hub.cpp`**), runtime plugin toggling (`setPluginEnabled`), and FreeRTOS task stack watermark diagnostics.

---

## Top Recommended ESP32 Boards

1. **ESP32-S3 (N16R8 — 16 MB Flash / 8 MB Octal PSRAM) — *Best Overall Primary Host***
   * **Specs:** Dual-Core Xtensa LX7 @ 240 MHz, **512 KB internal SRAM + 8 MB Octal PSRAM**, **16 MB Flash**, up to 45 usable GPIOs, native USB-OTG/JTAG.
   * **Why It Fits `Main`:** Massive PSRAM and Flash headroom easily absorb Web UI assets, TLS encryption, multi-satellite `CAP_SET` / `CAP_TEL` registries, and ring-buffer log dumps on Core 0 without starving Core 1 real-time drivers.
2. **ESP32-WROVER-E (4–16 MB Flash / 8 MB PSRAM) — *Best Classic ESP32 with PSRAM***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz (ECO V3), **520 KB SRAM + 8 MB Quad PSRAM**, Wi-Fi 4 + Classic Bluetooth & BLE 4.2.
   * **Why It Fits `Main`:** Adds 8 MB PSRAM to the classic ESP32 platform, making it ideal when you need Classic Bluetooth/SPP alongside WebSockets, NVS storage, and large log buffers.
3. **ESP32-WROOM-32E (4–16 MB Flash, No PSRAM) — *Cost-Effective Dual-Core Primary***
   * **Specs:** Dual-Core Xtensa LX6 @ 240 MHz (ECO V3), **520 KB SRAM**, 26 usable GPIOs, 3 hardware UARTs.
   * **Why It Fits `Main`:** Provides true dual-core separation (`Core 0` network/UI/NVS, `Core 1` real-time `pk_evt_task` and drivers) at low cost when Web UI and log buffers fit comfortably inside internal SRAM.

---

## Pinout & Wiring Notes for `Main`

* **PSRAM Pin Reservations (Critical!):**
  * **ESP32-WROVER-E (Quad PSRAM):** **`GPIO 16` and `GPIO 17`** are used internally by PSRAM—do **not** assign them to `uart_hub`! Use **`GPIO 18 / 19`** or **`GPIO 25 / 26`** for `uart_hub` RX/TX on `WROVER-E` boards.
  * **ESP32-S3 (N16R8 Octal PSRAM):** **`GPIO 26–37`** are reserved for internal Flash and Octal PSRAM—never claim them in plugins.
* **Classic ESP32 (`WROOM-32E` / `WROVER-E`) Constraints:**
  * **Input-Only (No Internal Pull-Ups):** **`GPIO 34, 35, 36, 39`**.
  * **Strapping Pins:** Avoid external pull-ups on **`GPIO 12`** and keep **`GPIO 0, 2, 5, 15`** clear of hard loads at boot.
  * **Internal Flash (Never Claim):** **`GPIO 6–11`**.
