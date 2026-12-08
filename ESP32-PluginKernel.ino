/**
 * @file ESP32-PluginKernel.ino
 * @brief Main Arduino Sketch Entry Point for the Contiguous 5-Tier `ESP32-PluginKernel`.
 *
 * @details
 * How This Works (For Learners):
 * 1. Every plugin `.cpp` file in this folder uses `DEFINE_PLUGIN(...)` to register itself
 *    automatically with the kernel *before* `setup()` runs.
 * 2. Your tier comes from the contiguous kernel `.cpp` files in this folder (clamped by
 *    `kKernelTier` in `plugin_kernel.hpp`; skipping a lower tier fails at compile time):
 *      - Tier 1 (`Pico`): `plugin_kernel.hpp` + `plugin_kernel_pico.cpp`
 *      - Tier 2 (`Nano`): + `plugin_kernel_nano.cpp`
 *      - Tier 3 (`Edge`): + `plugin_kernel_edge.cpp`
 *      - Tier 4 (`Lite`): + `plugin_kernel_lite.cpp`
 *      - Tier 5 (`Hub`):  + `plugin_kernel_hub.cpp`
 * 3. `kernel.start()` resolves extensions, runs `onRegister`, and starts eligible plugins.
 *    Deleting Arduino's unused `loopTask` reclaims ~8 KB of FreeRTOS heap RAM.
 */

#include "plugin_kernel.hpp"

void setup() {
    // Optional: override the active tier's default node name before startup.
    // kernel.name = "My-ESP32-Node";

    // Resolve extensions, run onRegister, and start eligible plugins:
    kernel.start();

    // Optional (`Edge`+): set kernel.description after start() (no-op on Pico/Nano).
    // On Lite+, run this before Lite's storage.load or let saved settings win.
    // pk::setSettingFromString("kernel.description", "Modular ESP32 Sensor Node");

    // Plugin work runs in tasks, timers, or ISRs, so delete empty loopTask:
    vTaskDelete(nullptr);
}

void loop() {
    // Intentionally empty — loopTask is deleted at the end of setup().
}
