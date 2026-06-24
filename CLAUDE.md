# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview

Single-sketch Arduino project (`LightingControllSystem.ino`) that turns a **Raspberry Pi Pico W** into an Art-Net (DMX-over-WiFi) to analog lighting controller. It receives DMX, drives ten 0–10V dimmer channels via five dual-channel DACs, applies a strobe effect, and shows status/values on two OLEDs.

The target is the **arduino-pico core (Earle Philhower)**, not the official RP2040 core — confirmed by the dual-core entry points (`setup1`/`loop1`) and the `Wire1.setSDA()/setSCL()` pin-mux API, which only exist there.

## Build / Flash

No build files exist; this is built from the Arduino IDE or `arduino-cli`. The sketch folder name must match the `.ino` name (Arduino requirement).

```sh
# FQBN for Pico W on the arduino-pico core
arduino-cli compile --fqbn rp2040:rp2040:rpipicow .
arduino-cli upload  --fqbn rp2040:rp2040:rpipicow -p <PORT> .
```

Required libraries (Library Manager): `ArtnetWifi`, `Adafruit GFX`, `Adafruit SSD1306`, `DFRobot_GP8403`. There is no test suite — verification is on-hardware.

## Architecture

**Dual-core split (cooperative, no locks):**
- **Core 0** (`setup`/`loop`): WiFi connect, Art-Net receive (`artnet.read()`), per-second FPS calc, and both OLED updates.
- **Core 1** (`setup1`/`loop1`): DAC output only, `outDAC()` on a ~100 Hz cycle (`delay(10)`).

**Cross-core data flow** — shared state is plain `volatile` globals, no mutex:
- `light_ch_data[]` — latest DMX values, written in the Art-Net callback (core 0), read by `outDAC()` (core 1).
- `strobe_gate` — on/off gate computed by `updateStrobe()` (core 1).
- `dmx_display_version` / `last_display_version` — a version counter is the signal that core 0 uses to redraw the value OLED only when DMX actually changed (`updateDmxDisplay()`).

**Channel map (1-based DMX, `START_CH=1`, `USE_CH_VALUE=11`):**
- Ch 1–10 → light levels. Each scaled `value * 10000/255` into a DAC count (0–10000 = 0–10V) and written across DACs A–E (two channels each, in order).
- Ch 11 (`STROBE_CH`) → strobe. `<=10` means always-on; `11→255` maps to a toggle period of `1000ms→40ms` (~1–25 Hz). When the gate is off, all light outputs are forced to 0.

**Two I2C buses (intentional):**
- `Wire` (default pins): the five GP8403 DACs at `0x58`–`0x5c`.
- `Wire1` (SDA=GP2, SCL=GP3): the two SSD1306 OLEDs at `0x3c` (`display_A`, status) and `0x3d` (`display_B`, DMX values).

**Startup UX:** `appendStartupLog()`/`renderStartupLog()` maintain a scrolling 6-line boot log on `display_A`. DAC init retries up to 10× (`initDacDevice`); a failed DAC is logged and skipped, not fatal. WiFi connect blocks the boot (`while (!connectToWifi())`) — the device will not proceed without WiFi.

## Conventions

- WiFi SSID/PASSWORD and the Art-Net `UNIVERSE` are hardcoded constants at the top of the file — change them there.
- Comments and log strings mix Japanese and English; match the surrounding style when editing.
- OLED log lines are clipped to `STARTUP_LOG_COLS` (22 chars).
