/**
 * @file ESP32_PluginKernel.ino
 * @brief Tier 0 Arduino entry point for the Primary Controller (`ESP32-PluginKernel`).
 *
 * Boots all statically registered Tier 1 plugins (`kernel.start()`) in automatic
 * dependency-tier order and deletes the default Arduino `loopTask` so FreeRTOS
 * tasks and Tier 1 plugins run with zero idle loop overhead.
 */

#include "plugin_kernel.hpp"

/**
 * @brief Initializes the Primary kernel, starts linked plugins, and deletes `loopTask`.
 */
void setup() {
    kernel.start();
    vTaskDelete(nullptr);
}

/**
 * @brief Unused Arduino loop (deleted at the end of `setup()`).
 */
void loop() {}
