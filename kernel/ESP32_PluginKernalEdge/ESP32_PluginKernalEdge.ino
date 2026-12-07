/**
 * @file ESP32_PluginKernelEdge.ino
 * @brief Tier 0 Arduino entry point for the Zero-Task Satellite Edge Kernel.
 *
 * Boots all statically registered Tier 1 plugins (`kernel.start()`) and deletes
 * the default Arduino `loopTask` so Tier 1 plugins manage their own execution.
 */

#include "plugin_kernel.hpp"

/**
 * @brief Initializes the Edge kernel, starts linked plugins, and deletes `loopTask`.
 */
void setup() {
    kernel.start();
    vTaskDelete(nullptr);
}

/**
 * @brief Unused Arduino loop (deleted at the end of `setup()`).
 */
void loop() {}
