# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview

Single-sketch Arduino project (`LightingControllSystem.ino`) that turns a **Raspberry Pi Pico W** into a DMX-to-analog lighting controller. It receives DMX — over Art-Net (WiFi) **or over native USB serial from a bespoke host app** — drives ten 0–10V dimmer channels via five dual-channel DACs, applies a strobe effect, and shows status/values on two OLEDs.

The target is the **arduino-pico core (Earle Philhower)**, not the official RP2040 core — confirmed by the dual-core entry points (`setup1`/`loop1`) and the `Wire1.setSDA()/setSCL()` pin-mux API, which only exist there.

## Build / Flash

No build files exist; this is built from the Arduino IDE or `arduino-cli`. The sketch folder name must match the `.ino` name (Arduino requirement).

```sh
# FQBN for Pico W on the arduino-pico core
arduino-cli compile --fqbn rp2040:rp2040:rpipicow .
arduino-cli upload  --fqbn rp2040:rp2040:rpipicow -p <PORT> .
```

Required libraries (Library Manager): `ArtnetWifi`, `Adafruit GFX`, `Adafruit SSD1306`, `DFRobot_GP8403`. USB serial DMX needs no extra library and no extra hardware. There is no test suite — verification is on-hardware.

Two compile-time switches at the top of the `.ino` select the build: `ENABLE_USB_DMX` (default 1) and `ENABLE_WIFI` (default 1). Both `ENABLE_WIFI=1` and `ENABLE_WIFI=0` must keep compiling — check both before committing, since the WiFi-off build is the USB-only appliance.

## Architecture

**Dual-core split — responsibilities are chosen to keep Art-Net reception jitter-free:**
- **Core 0** (`setup`/`loop`): WiFi connect, Art-Net receive, USB serial receive (`pollUsbSerial()`, non-blocking — it reads only what `Serial.available()` reports), DAC output (`outDAC()`), strobe, and per-second FPS calc. The loop **drains the whole UDP queue every iteration** (`while (artnet.read())`) and never blocks — no OLED, no `delay`. This matters because the arduino-pico UDP receive queue is only ~4 packets deep (`UdpContext.h` `rxBufMaxDepth = 4`) and silently drops overflow; any long block here loses Art-Net frames irrecoverably.
- **Core 1** (`setup1`/`loop1`): **OLED rendering only** — `updateInfo()` (display_A, 1 Hz) and `updateDmxDisplay()` (display_B, ~5 Hz). A full SSD1306 frame is ~23 ms over I2C, but blocking here is harmless because it is off the reception core.

**Cross-core data flow** — plain `volatile` globals, no mutex:
- `light_ch_data[]` — latest DMX values; written only through `applyDmxValues()` and read by `outDAC()`, **both on core 0** (so no cross-core race; the old seqlock was removed).
- `display_ch_data[]` / `dmx_display_version` — core 0 writes, core 1 reads to redraw the value OLED only when DMX changed. Display tolerates tearing.
- `g_render_enabled` — core 0 sets it `true` at the end of `setup()`; core 1 must not touch `Wire1`/OLED until then (avoids a startup-log collision while core 0 still owns `Wire1`).
- `g_local_ip` — core 0 caches `WiFi.localIP()` after connect; core 1 reads this for the display instead of calling WiFi APIs (WiFi is core-0-owned).

**Two DMX sources, one value store** — `applyDmxValues(values, source)` is the single write path into `light_ch_data[]`. Both sources reach it from core 0, so the no-race invariant holds. Last frame received wins (`g_active_source` records which, for the `SRC:` line on display_A); running both at once is not arbitrated — pick one.
- **Art-Net** (`onDmxFrame`, `#if ENABLE_WIFI`) — only started when `g_wifi_ok`; a short packet leaves untouched channels at their previous value.
- **USB serial** (`pollUsbSerial`, `#if ENABLE_USB_DMX`) — the bespoke host app (`DMX-Controller`) talks to the Pico's **native USB CDC** with a small framed protocol: `A5 5A <type> <len16le> <payload> <xor>`. **No FTDI/RS-485 hardware is involved** — an Enttec Open DMX USB is nothing but an FT232R whose 250kbaud/8N2/BREAK timing the *host* generates, which native USB cannot impersonate, so a purpose-built framing is used instead. `feedUsbByte()` is a byte-at-a-time state machine that resyncs on garbage; `Serial` is therefore reserved for the protocol and all log text goes out as `LOG` frames via `hostLog()`/`hostLogf()` — never call `Serial.print*` directly. Device→host writes are gated on `if (!Serial)` (USB mounted **and** DTR asserted) so core 0 can never block on an absent host. Full spec and the host-app changes: `USB_SERIAL_PROTOCOL.md`.

**Channel map (1-based DMX, `START_CH=1`, `USE_CH_VALUE=11`):**
- Ch 1–10 → light levels. Each scaled `value * 10000/255` into a DAC count (0–10000 = 0–10V) and written across DACs A–E (two channels each, in order).
- Ch 11 (`STROBE_CH`) → strobe. `<=10` means always-on; `11→255` maps to a toggle period of `1000ms→40ms` (~1–25 Hz). When the gate is off, all light outputs are forced to 0.

**Two I2C buses (each owned by one core after `setup()`, so no cross-core bus contention):**
- `Wire` (default pins) — the five GP8403 DACs at `0x58`–`0x5c`, driven by **core 0**. Clocked at **100 kHz** (`I2C_DAC_CLOCK`): this is the bus that measurably wedged on hardware (longest daisy chain, closest to the 0–10V switching), and a GP8403 write is only 4 bytes so the slower clock barely costs output rate. Raise it back to 400000 only after `dac_to[]` stays at zero through a full show.
- `Wire1` (SDA=GP2, SCL=GP3) — the two SSD1306 OLEDs at `0x3c` (`display_A`, status) and `0x3d` (`display_B`, DMX values), driven by **core 1**. 400 kHz (`I2C_OLED_CLOCK`) — a frame is 1 KB, so 100 kHz would take it from ~23 ms to ~92 ms. During `setup()` core 0 uses `Wire1` for the boot log; the `g_render_enabled` handoff prevents overlap.
- **Both buses must have `setTimeout(…, true)` set right after `begin()`** (`I2C_DAC_TIMEOUT_MS` 5, `I2C_OLED_TIMEOUT_MS` 15). arduino-pico inherits `Stream`'s 1000 ms default and leaves `_reset_with_timeout` false, so a slave that latches SDA low (noise from the 0–10V stage, a supply dip) blocks *every* subsequent transfer for a full second with no recovery — an SSD1306 frame is ~33 chunked writes, i.e. ~33 s per frame, which reads as a permanently frozen display. With the flag set, `TwoWire::_handleTimeout()` does `end()` → 9 SCL pulses → STOP → `begin()`. Keep the DAC timeout short: it blocks core 0 outright, and the Art-Net UDP queue is only ~4 packets deep.
- **On a DAC timeout, invalidate only that device's cached values** (`last_output_dac_data[a/b] = 0xffff`; the valid range is 0–10000, so the sentinel always compares unequal), never `dac_output_primed = false`. Clearing the global prime flag rewrites all ten channels on the next `loop()` — ten extra transactions injected into the exact window where the outputs are slewing and the bus is at its noisiest, which is how one failure cascades into several. The targeted retry lands ~1 ms later and costs one transaction.
- **OLED watchdog (core 1, top of `loop1()`)** — recovering the *bus* is not enough: a torn transfer leaves the SSD1306's own command/GDDRAM state desynced, so it stops updating even on a healthy bus. `loop1()` checks `Wire1.getTimeoutFlag()` every pass and ACK-probes both addresses every `OLED_HEALTH_INTERVAL_MS`; on either failure `recoverDisplays()` re-runs `display_X.begin(..., reset=false, periphBegin=false)` (which reuses the existing framebuffer, no leak), rate-limited by `OLED_RECOVER_INTERVAL_MS`. It must **not** call `hostLog()` — `Serial` is core-0-owned. The `oled_fault` latch is deliberate: the rate limit must delay a recovery, never drop it. Nothing about the fault is surfaced on screen — display_A is the permanent operating screen, and 128×64 at textSize 1 is exactly 8 rows with the running layout already filling 7.

**Startup UX:** `appendStartupLog()`/`renderStartupLog()` maintain a scrolling 6-line boot log on `display_A`. DAC init retries up to 10× (`initDacDevice`); a failed DAC is logged and skipped, not fatal. **WiFi is no longer mandatory at boot**: `connectToWifi()` is tried `WIFI_BOOT_RETRY` (1) times — ~15 s — then boot continues in USB-only mode with `g_wifi_ok=false` (Art-Net never begins, `loop()` skips `artnet.read()`, display_A shows `IP: disconnected`).

## Conventions

- WiFi `SSID`/`PASSWORD` live in `secrets.h` (git-ignored; copy from `secrets.h.example`). The Art-Net `UNIVERSE` and channel layout are `#define`s at the top of the `.ino`.
- Comments and log strings mix Japanese and English; match the surrounding style when editing.
- OLED log lines are clipped to `STARTUP_LOG_COLS` (22 chars).
- A USB link going quiet (`USB_LINK_TIMEOUT_MS`, 2 s) only flips the display to `USB(idle)` — **output values are held**, matching DMX convention and avoiding a blackout mid-show. `USB_TIMEOUT_BLACKOUT=1` opts into zeroing instead.
- WiFi power-save is disabled (`WiFi.noLowPowerMode()`) before connect — required so Art-Net UDP broadcasts are not dropped during modem sleep. WiFi APIs are called from core 0 only.
