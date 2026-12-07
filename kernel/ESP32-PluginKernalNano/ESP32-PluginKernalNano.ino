/**
 * @file ESP32_PluginKernalNano.ino
 * @brief Tier 0 Arduino entry point for the < 200-Byte Thin Hardware Proxy node.
 *
 * Boots all statically registered Tier 1 modules (`kernel.start()`) and immediately
 * deletes the default Arduino `loopTask` so zero CPU cycles or stack RAM are wasted.
 */

#include "plugin_kernel.hpp"

/**
 * @brief Initializes the Nano kernel, starts linked plugins, and deletes `loopTask`.
 */
void setup() {
    kernel.start();
    vTaskDelete(nullptr);
}

/**
 * @brief Unused Arduino loop (deleted at the end of `setup()`).
 */
void loop() {}
