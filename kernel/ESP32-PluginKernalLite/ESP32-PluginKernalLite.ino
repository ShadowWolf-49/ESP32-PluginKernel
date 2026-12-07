/**
 * @file ESP32_PluginKernelLite.ino
 * @brief Tier 0 Arduino entry point for the Lean Satellite Kernel (`ESP32-PluginKernelLite`).
 *
 * Boots all statically registered Tier 1 plugins (`kernel.start()`) and deletes
 * the default Arduino `loopTask` so the kernel's dedicated FreeRTOS event task
 * and Tier 1 plugins run with zero idle loop overhead.
 */

#include "plugin_kernel.hpp"

/**
 * @brief Initializes the Lite kernel, starts linked plugins, and deletes `loopTask`.
 */
void setup() {
    kernel.start();
    vTaskDelete(nullptr);
}

/**
 * @brief Unused Arduino loop (deleted at the end of `setup()`).
 */
void loop() {}
