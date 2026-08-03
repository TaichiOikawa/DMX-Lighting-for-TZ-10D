# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Overview

Single-sketch Arduino project (`LightingControllSystem.ino`) that turns a **Raspberry Pi Pico W** into an Art-Net (DMX-over-WiFi) to analog lighting controller. It receives DMX, drives ten 0–10V dimmer channels via five dual-channel DACs, applies a strobe effect, and shows status/values on two OLEDs. A built-in web dashboard (`dashboard_html.h`) lets you change the WiFi credentials and the DMX start address at runtime; settings persist in flash.

The target is the **arduino-pico core (Earle Philhower)**, not the official RP2040 core — confirmed by the dual-core entry points (`setup1`/`loop1`) and the `Wire1.setSDA()/setSCL()` pin-mux API, which only exist there.

## Build / Flash

No build files exist; this is built from the Arduino IDE or `arduino-cli`. The sketch folder name must match the `.ino` name (Arduino requirement).

```sh
# FQBN for Pico W on the arduino-pico core
arduino-cli compile --fqbn rp2040:rp2040:rpipicow .
arduino-cli upload  --fqbn rp2040:rp2040:rpipicow -p <PORT> .
```

Required libraries (Library Manager): `ArtnetWifi`, `Adafruit GFX`, `Adafruit SSD1306`, `DFRobot_GP8403`. `WebServer` and `EEPROM` ship with the arduino-pico core — nothing to install. There is no test suite — verification is on-hardware.

## Architecture

**Dual-core split — responsibilities are chosen to keep Art-Net reception jitter-free:**
- **Core 0** (`setup`/`loop`): WiFi connect, Art-Net receive, DAC output (`outDAC()`), strobe, the **web server**, and per-second FPS calc. The loop **drains the whole UDP queue every iteration** (`while (artnet.read())`) and never blocks — no OLED, no `delay`. This matters because the arduino-pico UDP receive queue is only ~4 packets deep (`UdpContext.h` `rxBufMaxDepth = 4`) and silently drops overflow; any long block here loses Art-Net frames irrecoverably.
- **Core 1** (`setup1`/`loop1`): **OLED rendering only** — `updateInfo()` (display_A, 1 Hz or on `g_info_version` change) and `updateDmxDisplay()` (display_B, ~5 Hz). `updateInfo()` has three screens: normal status, the setup-AP confirmation prompt, and the setup-AP info screen. A full SSD1306 frame is ~23 ms over I2C, but blocking here is harmless because it is off the reception core.

**Cross-core data flow** — plain `volatile` globals, no mutex:
- `light_ch_data[]` — latest DMX values; written in the Art-Net callback and read by `outDAC()`, **both on core 0** (so no cross-core race; the old seqlock was removed).
- `display_ch_data[]` / `dmx_display_version` — core 0 writes, core 1 reads to redraw the value OLED only when DMX changed. Display tolerates tearing.
- `g_render_enabled` — core 0 sets it `true` at the end of `setup()`; core 1 must not touch `Wire1`/OLED until then (avoids a startup-log collision while core 0 still owns `Wire1`).
- `g_local_ip` / `g_ap_ip` / `g_sta_connected` / `g_ap_active` — core 0 caches the network state; core 1 reads these for the display instead of calling WiFi APIs (WiFi is core-0-owned).
- `g_universe` / `g_start_ch` — the runtime Art-Net parameters. Written by core 0 (web handlers), read by core 0 (the Art-Net callback) and core 1 (display). Tearing is tolerated, so no mutex.

**Channel map (1-based DMX, start address is runtime-settable via `g_start_ch`, `USE_CH_VALUE=11`):**
- Ch 1–10 → light levels. Each scaled `value * 10000/255` into a DAC count (0–10000 = 0–10V) and written across DACs A–E (two channels each, in order).
- Ch 11 (`STROBE_CH`) → strobe. `<=10` means always-on; `11→255` maps to a toggle period of `1000ms→40ms` (~1–25 Hz). When the gate is off, all light outputs are forced to 0.

**Two I2C buses (each owned by one core after `setup()`, so no cross-core bus contention):**
- `Wire` (default pins) — the five GP8403 DACs at `0x58`–`0x5c`, driven by **core 0**. Clocked at 400 kHz (`I2C_CLOCK`).
- `Wire1` (SDA=GP2, SCL=GP3) — the two SSD1306 OLEDs at `0x3c` (`display_A`, status) and `0x3d` (`display_B`, DMX values), driven by **core 1**. Also 400 kHz. During `setup()` core 0 uses `Wire1` for the boot log; the `g_render_enabled` handoff prevents overlap.

**Web dashboard (core 0):** the core-bundled `WebServer` on port 80 serves `dashboard_html.h` (a self-contained page, no CDN) plus `/api/status` (GET, polled at 2 Hz), `/api/dmx`, `/api/wifi`, `/api/ap`, `/api/reboot` (POST). `handleClient()` is a **non-blocking state machine across calls** (`WebServerTemplate.h`), so calling it once per `loop()` after the Art-Net drain does not stall reception — but `server.enableDelay(false)` is **mandatory**, because the default inserts a `delay(1)` on every call with no client connected. Responses are built in fixed stack buffers (no `String`, no `IPAddress::toString()`) to keep the 2 Hz polling off the heap. The stored WiFi password is never returned by any GET.

**Config persistence:** `AppConfig` (SSID / password / universe / start address) is stored via EEPROM emulation — one 4 KB flash sector — guarded by a magic, a version, and a CRC32 over the bytes before the `crc` member. Invalid or absent → fall back to the `secrets.h` / `#define` factory values. **`saveConfig()` must only be called from core 0**: `EEPROM.commit()` does `noInterrupts()` + `rp2040.idleOtherCore()` + a flash erase, which stalls both cores for tens of ms.

**Setup-mode button (core 0):** a momentary switch on `AP_BUTTON_PIN` (GP15) to GND, `INPUT_PULLUP`, debounced in `serviceApButton()`. With the AP down, the first press arms a confirmation screen on `display_A` and the second press within `AP_ARM_TIMEOUT_MS` (5 s) starts the AP — two presses so a stray bump cannot steal airtime mid-show. With the AP up, one press stops it (ignored in fallback mode, where the AP is the only way in). `g_info_version` is bumped on every state change so `loop1()` redraws immediately instead of waiting for its 1 Hz tick. Avoid GP2/GP3 (`Wire1`) and GP4/GP5 (`Wire`) when moving the pin.

**Networking modes:** boot tries STA up to `WIFI_MAX_ATTEMPTS` (3) times; on failure it starts a **fallback AP** (`LightCtrl-Setup` / `lightctrl`) and continues booting, so a wrong SSID saved from the dashboard can always be corrected. While connected as STA, `POST /api/ap` can raise the same AP concurrently — the core's `beginAP()` sees `_wifiHWInitted && WIFI_STA` and switches to `WIFI_AP_STA`. Note `_wifiHWInitted` stays true after a *failed* association too, so the fallback AP normally also comes up in AP_STA mode; never hardcode the AP address — read `WiFi.softAPIP()` (192.168.4.1 concurrent, 192.168.42.1 AP-only) as the code does. Caveats: the CYW43439 is a **single radio**, so the AP is pinned to the STA's channel and beacons steal airtime from Art-Net; and **there is no NAT/IP forwarding** (`IP_FORWARD` is off), so AP clients reach the Pico only, never the upstream LAN. Because of the airtime cost the setup AP auto-stops after 10 minutes with no station joined — except in fallback mode, where it is the only way in and is never stopped.

**Startup UX:** `appendStartupLog()`/`renderStartupLog()` maintain a scrolling 6-line boot log on `display_A`. DAC init retries up to 10× (`initDacDevice`); a failed DAC is logged and skipped, not fatal.

## Conventions

- WiFi `SSID`/`PASSWORD` in `secrets.h` (git-ignored; copy from `secrets.h.example`) are the **factory defaults** — a valid EEPROM config takes precedence. `DEFAULT_UNIVERSE`/`DEFAULT_START_CH` at the top of the `.ino` play the same role for the DMX settings.
- Comments and log strings mix Japanese and English; match the surrounding style when editing.
- OLED log lines are clipped to `STARTUP_LOG_COLS` (22 chars).
- WiFi power-save is disabled (`WiFi.noLowPowerMode()`) before connect — required so Art-Net UDP broadcasts are not dropped during modem sleep. WiFi APIs are called from core 0 only.
