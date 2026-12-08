# Learning C++ & ESP32 Through `ESP32-PluginKernel` (`LEARNING.md`)

This guide teaches **modern embedded C++** and **ESP32 fundamentals** using the actual patterns inside `ESP32-PluginKernel` (`Save 3`: `pico -> nano -> edge -> lite -> hub`). You do not need to be a C++ expert first—read a section, then open the matching `.hpp` or `.cpp` file.

---

## Credits

Much of this architecture, API layout, documentation, and learner-focused code was created by **Gemini** working alongside **Rocky Andersen**, who drove the design goals, pushed back on over-engineering, caught edge cases, and kept the project anchored to real ESP32 hardware.

---

## 1. How an Arduino ESP32 Sketch Actually Builds

Beginners often assume `#include` works like importing a module in Python. In C++, it is closer to copy-paste:

1. **Headers (`.hpp`)** declare *what exists*: structs, enums, constants, and function signatures.
2. **Source files (`.cpp`)** define *how it works*. Arduino compiles **every `.cpp` in the sketch folder** separately into an object file.
3. **The linker** stitches those object files together. If a `.cpp` calls a function nobody defined, linking fails. If two `.cpp` files define the same non-`static` global name, linking fails with a duplicate symbol error.

That explains two core rules in this repo:
* **Removing a tier means removing its `.cpp` file.** There is no magic runtime off switch for a compiled file.
* **Plugins put state and helpers inside `namespace { ... }`.** An anonymous namespace gives symbols internal linkage so two plugins can both have `s_timer` or `helper()` without colliding.

---

## 2. Reading Any File in 30 Seconds

Every tier file and plugin follows the same top-to-bottom map:

| Section | What lives there | Why it is there |
| :--- | :--- | :--- |
| **Section 1: User-Configurable Settings** | `constexpr` pins, names, timeouts, limits | Change behavior without reading engine code |
| **Section 2: Overrides of Earlier Tier Functions** | `replaceOp(...)` patches (empty in plugins) | See what a tier changes vs. keeps |
| **Section 3: New Capabilities Added Here** | State structs, helpers, lifecycle, public API | Understand what this layer actually adds |

---

## 3. C++ Building Blocks Used Everywhere Here

### `constexpr` vs. `const`
* `constexpr` means *"compute this at compile time."* `kActiveTier`, `kMaxPlugins`, and `resolveCore(...)` cost zero runtime setup.
* `const` means *"do not modify through this name."* A `const char*` can still be computed at runtime.

### Fixed Arrays Instead of Growing Containers
On a desktop PC you reach for `std::vector`. On a microcontroller with no swap file, fixed arrays make memory predictable:

```cpp
PicoPlugin plugins[kMaxPlugins] = {};
uint8_t    pluginCount          = 0;
```

The trade-off is explicit caps (`4 / 8 / 12 / 16 / 20` plugins). When a table fills up, `Save 3` logs `WARN` and returns `false` instead of silently overwriting slot `0`.

### `= {}` Zero-Initialization
Writing `= {}` on structs and arrays prevents garbage values on boot. Uninitialized booleans and pointers cause bugs that vanish the moment you add a print statement.

### `if constexpr` Instead of `#ifdef`
`#ifdef` deletes lines *before* the compiler checks syntax, so broken branches rot quietly. `if constexpr (kEnableHubFeatures)` lets the compiler syntax-check the code while stripping unused branches:

```cpp
std::conditional_t<kEnableHubFeatures, HubState, EmptyHub> s_hub;
```

When `kEnableHubFeatures` is `false`, `s_hub` shrinks to a 1-byte placeholder (`EmptyHub`) instead of allocating Hub's remote tables.

### `static_assert` for Impossible Builds
A `static_assert` turns a silent misconfiguration into a clear build error:

```cpp
static_assert(!kFileHub || kFileLite,
              "Missing plugin_kernel_lite.cpp (required by Hub)");
```

Read `!A || B` as *"if A is true, B must also be true."*

### Pointers, References, and `nullptr`

| Syntax | Meaning | Use when |
| :--- | :--- | :--- |
| `T& ref` | Alias to an existing object | Value must exist (`PluginContext& ctx`) |
| `T* ptr` | Address, or `nullptr` | Optional or reseatable (`KernelTimer`, `varPtr`) |
| `const char*` | Pointer to `'\0'`-terminated text | String literals and fixed buffers |

Rule of thumb: **never store a `const char*` pointing at a temporary stack buffer.** That is why `plugin_kernel_hub.cpp` copies remote `group`, `label`, and `section` text into `RemoteTextSlot`.
---

## 4. Function Pointers & `replaceOp(...)`

Normally, calling `foo()` jumps to one fixed function chosen at link time. A **function pointer** stores the address of a function inside a struct field (`KernelOps` or `ContextOps`) so higher tiers can upgrade behavior without editing `plugin_kernel_pico.cpp`:

```cpp
template <typename Fn>
inline bool replaceOp(Fn& slot, Fn replacement, Fn* prevOut = nullptr) {
    if (replacement == nullptr) return false;
    if (prevOut != nullptr) *prevOut = slot;
    slot = replacement;
    return true;
}
```

Trace `attachPinISR` from bottom to top:
1. **`Pico`** installs a basic `attachInterruptArg(...)` wrapper.
2. **`Nano`** replaces it and saves Pico's pointer in `prevOut`, adding tracked cleanup.
3. **`Edge`** replaces Nano's pointer and saves *that* in `prevOut`. It calls `edgeClaimPin(...)` first, then delegates to `prevOut`.

`Edge` never names a `Nano` symbol. Each layer only knows its slot and `prevOut`.

---

## 5. Static Constructors (`DEFINE_PLUGIN`)

How does a plugin register before `setup()` runs? A global/file-scope object runs its constructor before `setup()`:

```cpp
struct AutoPlugin {
    explicit AutoPlugin(PluginManifest& manifest) { registerPlugin(manifest); }
};
```

**The trap:** C++ does *not* guarantee constructor order across different `.cpp` files. That is why `registerPlugin(...)` only appends to `rawManifests[]`, and `kernel.start()` does the real work in a known order:
1. Resolve contiguous tiers and additive extensions.
2. Run every plugin's `onRegister(ctx)`.
3. Start eligible plugins (`begin(ctx)`).

---

## 6. The 3-Phase Plugin Lifecycle

| Phase | Runs | Put here | Keep out |
| :--- | :--- | :--- | :--- |
| `onRegister(ctx)` | Once at boot | `requireLocalTier`, `requireReachableTier`, `dependsOn`, settings, telemetry, events, hooks | `pinMode`, `Wire.begin`, `Serial.begin`, tasks |
| `begin(ctx)` | Boot, re-enable, link wake | `ctx.manifest()`, `claimPin`, timers, tasks, hardware init | Re-registering settings/listeners |
| `end(ctx)` | Disable, link drop, shutdown | `cancelTimer`, `stopTask`, `detachPinISR`, `releaseAllPins`, null handles | Leaving dangling handles |

### Why `begin()` and `end()` Must Be Re-Entrant
If a plugin uses `requireReachableTier(KernelTier::EDGE)` on a `Pico`, it may start when a link comes up, stop when the link times out, and start again later.

### Why `ownerIdx` Exists
Every event listener and function hook stores which plugin registered it (`ownerIdx`, or `0xFF` for core). Dispatch checks `started == true`. Parked plugins go quiet automatically without unsubscribing, and wake back up on the next `begin()`.

### Teardown Order
Starting runs providers before dependants (`i2c_bus` -> sensor). Stopping reverses that: dependants run `end()` before providers.

---

## 7. Local Tier vs. Reachable Tier

| Function | Checks | Example |
| :--- | :--- | :--- |
| `requireLocalTier(tier)` | `localTier() >= tier` (this chip) | Needs `Lite`'s ISR queue on this board |
| `requireReachableTier(tier)` | `effectiveTier() >= tier` (`max(local, network)`) | Only useful when `Edge`+ is reachable |

* Omitting either call defaults to `KernelTier::PICO`.
* Call `requireLocalTier(...)` **first** in `onRegister(ctx)`. If this board lacks it, boot-skip drops the plugin instead of wasting a `kMaxPlugins` slot.
* Adding a second `Hub` partitions children by `ChildId` (`isLocalHubOwner(...)`). Adding a second `Nano` does **not** merge two boards' SRAM or pin tables.
---

## 8. ESP32 Hardware Rules That Bite First

### Time & Wraparound
`millis()` wraps every ~49.7 days. For leases and uptime comparisons, `esp_timer_get_time() / 1000LL` gives monotonic milliseconds.

### Interrupts (`IRAM_ATTR`)
An ISR interrupts normal code at any moment:
* Keep it tiny (set a flag or call `postEventFromISR(...)`).
* Mark it `IRAM_ATTR`.
* Never call `Serial.print`, `kernel.log`, `new`, or blocking mutexes inside an ISR.
* Below `Lite`, `postEventFromISR(...)` returns `false` honestly.

### FreeRTOS Tasks, Cores & Stack
* Each task gets its own stack in RAM. Deleting Arduino's empty `loopTask` in `setup()` (`vTaskDelete(nullptr)`) reclaims ~8 KB.
* Single-core chips (`C3`, `C6`, `C2`, `H2`, `S2`) fault if pinned to Core `1`. Always pass core numbers through `resolveCore(...)`.
* Never mutate plugin state straight from an ISR or RX byte loop. Set a dirty flag and drain it in `kernel.reconcile()`.

### Mutexes & Shared Buses
Two tasks touching one I2C bus at once corrupt transfers. `Nano`+ creates one mutex per shared-bus GPIO; `ScopedBusLock` unlocks it automatically when the block exits—even on an early `return`.

### Strings vs. Fixed `char[]`
Arduino `String` is fine for occasional config parsing. Inside tight loops, wire parsers, and long-lived tables, fixed `char[]` + `snprintf` avoids heap fragmentation. Always check truncation.

---

## 9. Multi-Board Rules (`Pico <-> Pico` to Multi-`Hub`)

* **A solo `Pico` is valid.** Default plugins run with no parent node.
* **Two `Pico`s can talk directly.** Leave `kUartIsUpstreamLink = false` between equal peers so relay frames do not bounce back and forth.
* **Stop echo loops with `sourceTag`.** Tag events arriving from link `N` with `N`, and pass `N` as that link's `subscriberTag`.
* **Normalize peer identity once with `ChildId`.** `"espnow_a1b2"` works across transports; raw `fromLink = 1` collides the moment a Hub has two transports.
* **Prune vs. forget:** `pruneRemoteChild(child)` clears stale items on reconnect while keeping lease history. `forgetRemoteChild(child)` also frees the child slot.

---

## 10. Debugging Checklist

| Symptom | First place to look |
| :--- | :--- |
| Build fails with `static_assert` | A tier `.cpp` is missing below a higher tier `.cpp` |
| Plugin never runs `begin()` | Check `minLocalTier`, `minReachableTier`, `dependsOn(...)`, and pin conflicts |
| Setting change ignored on `Pico`/`Nano` | Expected—`exposeSetting(...)` returns `false`; rely on C++ defaults |
| Events ping-pong over a bridge | Missing or shared `sourceTag` / `subscriberTag` |
| Random crash on `C3` or `C6` | Hardcoded Core `1` instead of `resolveCore(...)` |
| Watchdog reset or garbled I2C | Blocking `delay()` in a hot path, work inside an ISR, or unlocked shared bus |
| Hub runs out of remote slots | Call `pruneRemoteChild` on re-announce and `forgetRemoteChild` for dead nodes |

---

## 11. Suggested Practice Exercises

1. **Read in order:** `ESP32-PluginKernel.ino` -> `plugin_kernel.hpp` -> `plugin_kernel_pico.cpp` -> `plugin_remote_gpio.cpp`.
2. **Build a blinking LED plugin:** Claim one GPIO in `begin()`, toggle it with `ctx.everyMs(...)`, cancel the timer and release pins in `end()`.
3. **Test portability:** Compile that plugin with only `Pico`, then add `Nano` and `Edge` without changing a line of plugin code.
4. **Add a setting:** Bind `uint16_t s_periodMs = 500;` with `exposeSetting(...)`. Verify it blinks at `500 ms` on `Pico` and becomes editable on `Edge`.
5. **Break something on purpose:** Claim the same pin in two plugins on `Edge`, watch the conflict report, then disable one plugin and watch recovery.
