# ESP32-PluginKernel (Main Kernel)

> **GitHub About (<350 chars):** Top tier (~8-10KB SRAM) of the ESP32-PluginKernel ladder (Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main). Does everything Lite does plus a 48-slot async queue, full UI metadata, NVS storage integration, remote satellite setting/telemetry hosting, and FreeRTOS task stack diagnostics with zero core edits.

**ESP32-PluginKernel** is the **Tier 5 (Full Primary Controller & Hub)** core of the `ESP32-PluginKernel` family (**~8–10 KB static SRAM**). Sitting at the top of the `Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main` ladder, it handles everything locally—hosting Web UIs, NVS persistence, dual-core event routing, and automatic `CAP_*` discovery for all connected downstream satellites.

---

## Superset Position (`Pico ⊂ Nano ⊂ Edge ⊂ Lite ⊂ Main`)

* **Everything `Lite` Does, PLUS:**
  * **Expanded Dual-Core Dispatcher & Pin Table:** 48-slot async FreeRTOS event queue (`pk_evt_task`), up to **20 plugins**, **32 GPIO claims**, **24 function hooks**, and **4 log sinks** (with a 24-line early-boot cache).
  * **Full UI Metadata & NVS Storage Integration:** Stores rich UI descriptors (input step hints, dropdown options, filter tags) and automatically loads/persists settings through a Tier 10 `storage` plugin (`storage.load` / `storage.save`).
  * **Multi-Node Satellite Hosting:** Dynamically registers remote settings (`registerRemoteSetting`) and telemetry cards (`registerRemoteTelemetry`) discovered from `Lite`, `Edge`, `Nano`, and `Pico` satellites via `uart_hub.cpp`.
  * **Task Stack Watermark Diagnostics:** Tracks up to 16 FreeRTOS task handles (`registerTaskStack`) for live stack high-water mark monitoring.

---

## Recommended Hardware & Paired Plugins

* **Best ESP32 Boards:** **ESP32-S3 (N16R8)**, **ESP32-WROVER-E**, **ESP32-WROOM-32E** *(see [HARDWARE.md](../HARDWARE.md))*.
* **Ideal Use Case:** Standalone smart controllers and central multi-node hubs (`storage.cpp` + `logging.cpp` + `uart_hub.cpp` + `wifi_manager.cpp` + `web_ui.cpp`).

---

## Quick Start (Arduino IDE)

1. Open `ESP32_PluginKernel.ino` in the Arduino IDE.
2. Copy your desired Tier 1 `.cpp` plugin(s) (e.g., `storage.cpp`, `logging.cpp`, `uart_hub.cpp`, `wifi_manager.cpp`, `web_ui.cpp`) into this folder.
3. Select your ESP32 board (with an OTA partition scheme if using wireless updates) and click **Upload**.

---

## License

Licensed under **AGPL-3.0**. Copyright (C) 2026 Rocky Andersen. See [LICENSE](../LICENSE).
