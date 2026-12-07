# Hardware & ESP32 Board Recommendations (`ESP32-PluginKernalNano`)

**`ESP32-PluginKernalNano`** is the **Tier 2** core (< 350 bytes static SRAM), doing everything `Pico` does plus **4 synchronous event subscriber slots** (allowing local plugins to react *while* **`uart_nano.cpp`** forwards upstream simultaneously), **8 function hooks**, **2 log sinks**, and **numeric `E|` / `F|` event/fault reporting**. It offloads pin-collision tables, settings, NVS storage, and Web UI to higher tiers.

---

## Top Recommended ESP32 Boards

1. **ESP32-C3 SuperMini — *Best Ultra-Compact Multi-Sub / UART I/O Node***
   * **Specs:** Single-Core 32-bit RISC-V @ 160 MHz, **400 KB SRAM**, 4 MB Flash, 11–13 accessible GPIOs, stamp-sized PCB (~22 × 18 mm).
   * **Why It Fits `Nano`:** Small enough to embed directly inside wall switches, relay boxes, or motor enclosures as a smart UART I/O expander (`P|W|A|R|D|C|`) that also runs local button/safety reactions.
2. **ESP32-C2 (ESP8684) — *Lowest-Cost / Lowest-RAM Target***
   * **Specs:** Single-Core 32-bit RISC-V @ 120 MHz, **272 KB SRAM**, 2–4 MB Flash, Wi-Fi 4 + BLE 5.
   * **Why It Fits `Nano`:** Fits comfortably inside 272 KB SRAM while supporting up to 6 linked plugins, local event subscribers, and upstream `uart_nano` forwarding.
3. **ESP32-S2 Mini (Lolin S2 Mini) — *High-Pin-Count Remote Proxy***
   * **Specs:** Single-Core Xtensa LX7 @ 240 MHz, **320 KB SRAM**, 4 MB Flash, **27 accessible GPIOs** + 2 × 8-bit DACs + 18 ADC channels + native USB-OTG.
   * **Why It Fits `Nano`:** Turns a single UART port on an upstream `Edge`, `Lite`, or `Main` controller into 27 remote digital/PWM/ADC/DAC channels controlled via `uart_hub.nano*` hooks without custom firmware protocols.

---

## Pinout & Wiring Notes for `Nano`

* **Remote Pin Control (`P|W|A|R|D|`):** Because `Nano` offloads pin-collision tracking to the parent controller, avoid commanding strapping or USB pins over `uart_hub.nanoDigitalWrite` / `nanoPinMode`.
* **ESP32-S2 Mini Safe GPIOs:** Use **`GPIO 1–18, 21, 33–40`** for remote digital/PWM/ADC control; avoid **`GPIO 0`** (boot button) and **`GPIO 19–20`** (native USB D-/D+).
* **ESP32-C3 Strapping Pins:** Avoid active loads on **`GPIO 2, 8, 9`** during reset.
