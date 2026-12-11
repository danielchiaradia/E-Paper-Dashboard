# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

ESP32 firmware for a LilyGo T5 4.7" e-paper display (960x540, 4-bit grayscale; board docs in `assets/LilyGo-EPD47.pdf`). It runs on a Li-ion cell, so **low power use is the main design constraint**. Each wake-up fetches a JSON document for the current page from a Node-RED backend, renders it, and goes back to deep sleep. The top button (GPIO35) cycles through the pages:
1. **Klima**: room climate + hourly weather
2. **Energie**: live PV/grid/battery values, today's totals, hourly bars for today

`assets/` also holds the CAD/STL files for the case.

## Build / flash

PlatformIO, single environment `esp32dev` (Arduino framework, PSRAM, `huge_app.csv` partitions because the fonts and icons don't fit the default 1.3 MB app partition).

```
pio run                      # build
pio run -t upload            # flash (921600 baud)
pio device monitor           # serial at 115200, with esp32_exception_decoder
```

Toolchain: the platform is pinned to **espressif32@3.5.0** (Arduino core 1.0.6), because newer platforms fail inside the LilyGo library (`libjpeg.c`) and lack `esp_adc_cal.h`. The library's git URL is still unpinned. The working checkout in `.pio/libdeps/esp32dev` is LilyGoEPD47 0.1.0 (`sha.1aebee7`), and a fresh clone of the current library does not build with this platform.

There are no tests or linters (`test/` holds only the PlatformIO placeholder README). `src_dir = .` in `platformio.ini`, so the project root is the source root.

**Required, untracked:** `include/Secrets.h` (gitignored) must define `WIFI_SSID`, `WIFI_PASSWD`, `HOSTNAME`, `DASHBOARD_URL` (base URL; page suffixes are appended) and `DASHBOARD_LOG_URL` (POST target for JSON parse errors). Never commit it.

## Code layout

`src/main.cpp` is the **only translation unit**. `display.h`, `page_climate.h` and `page_energy.h` are header-only and must be included only from `main.cpp`, for two reasons:
- The font/icon headers define `const` arrays, so a second `.cpp` including them would duplicate them in flash.
- `include/Logger.h` defines the global `Logger`, so a second `.cpp` would fail to link.

- `display.h`: framebuffer (PSRAM), `beginFrame()`/`flushFrame()`, status bar with battery and page dots, text helpers, `drawMessage()` for full-screen errors.
- `page_*.h`: each page exposes `render<Name>Page(JsonDocument&)` and draws only below the status bar.
- `main.cpp`: the `pages[]` table (`{title, urlSuffix, render}`). Adding a page = a new header + one table entry + a backend route.

## Runtime flow (`setup()`, `loop()` is never reached)

1. Wake cause EXT1 (button) → `currentPage = (currentPage + 1) % PAGE_COUNT`. A timer wake re-renders the same page. State lives in `RTC_DATA_ATTR` variables (page, failure count, WiFi channel/BSSID, low-battery flag), which a power-on reset clears.
2. Read the battery **before WiFi**: `epd_poweron()` powers the divider on GPIO36. Below 3.3 V (and above 2.5 V, so USB without a battery is ignored), the device draws "Akku leer" once and sleeps with button wake only.
3. Switch to 80 MHz, connect WiFi (static IP `192.168.178.56`, reusing the cached channel/BSSID), then GET `DASHBOARD_URL + page.urlSuffix` into a 64 KB `DynamicJsonDocument` (ArduinoJson 6).
4. Radio off, switch back to **240 MHz**, render and flush. The EPD driver's `busy_delay` timings count CPU cycles calibrated for 240 MHz, so never draw at 80 MHz.
5. Sleep for the response's `sleep` seconds (clamped to 60 s–12 h; 600 s if missing), with ext1 wake on GPIO35. The firmware first waits for the button to be released, because a held button would wake it again immediately.

On a WiFi, HTTP or JSON failure, the error screen is drawn only on the first failure or on a button wake. The retry interval doubles from 600 s up to 1 h. The fonts only contain ASCII plus `°`, so on-screen text must avoid umlauts.

Drawing uses the LilyGo-EPD47 `epd_driver.h` API (`writeln`, `get_text_bounds`, `epd_fill_rect`, `epd_copy_to_framebuffer`, …). Colors are 0–255 gray, quantized to 4 bits; `0` is black and `0xFF` is white. `Logger` (`include/Logger.h`) is **disabled by default**; call `Logger.setEnable(true)` to see serial logs. It has its own small formatter (`%s %d %i %c %f %l %t %T`). Most of `include/Defines.h` is left over from another project and unused.

## Backend (Node-RED)

Runs next to Home Assistant (`node-red-contrib-home-assistant-websocket`, `node-red-contrib-cron-plus`). The main flow is not in the repo because it contains location data. `backend/` holds the importable energy flow and the replacement code for "Set Payload".

**`GET /dashboard` (Klima page):** `ha-get-entities` reads `sensor.{bathroom,living,sleep}_{temperature,humidity}`. The "Set Payload" function (`backend/set-payload.js`) then returns:
- `updated` and `sleep`
- `weather` (from the global context key `weatherForecast`, or `{hourly: []}`)
- `{outdoor,living,sleep}-temp-sensor.{humidity,temperature}`

The forecast is filled by a separate cron-plus job (minute 1 of every hour) that calls Open-Meteo (`forecast_hours=6`). It's mapped to `{time: "HH:MM", propability, icon: <WMO code>+"d"|"n"}`, and `translateIcon()` maps the icon to a bitmap.
- "propability" is misspelled on both sides; change both together.
- `outdoor-temp-sensor` actually holds the **bathroom** sensor ("Bad").
- Room values are HA state strings, or `-1` when unavailable.
- The forecast only lives in memory, so it's empty after a Node-RED restart; the firmware skips the forecast row if fewer than 5 hours are present.

**`GET /dashboard/energy` (Energie page)** comes from `backend/node-red-energy-flow.json`:
- `ha-get-entities` → `msg.states`
- "Prepare Statistics Request": the `CONFIG` with all entity/statistic IDs lives here
- `ha-api` websocket `recorder/statistics_during_period`: 5-minute `change` for the last 24 h, in kWh
- "Build Energy Payload": buckets today's data by hour in Europe/Berlin

Response:
```json
{ "updated": "...", "sleep": 600,
  "now":   { "solar": W, "consumption": W, "grid": W, "battery": W, "battery_soc": % },
  "today": { "solar": kWh, "consumption": kWh, "grid_import": kWh, "grid_export": kWh, "autarky": % },
  "hourly": [ { "solar": kWh, "consumption": kWh }, ... ] }
```
- `grid` > 0 means import; `battery` > 0 means charging.
- Any value can be `null`, which the firmware shows as `--`.
- `hourly` has one entry per hour from 00:00 up to the current hour.
- Consumption = solar + import − export + battery_out − battery_in.

The entity IDs come from the HA energy dashboard settings (WebSocket `energy/get_prefs`):

| Source | Power entity | Energy statistics |
|---|---|---|
| PV (SMA inverter via SBFspot) | `sensor.haos_sbfspot_sma_ac_power` | `…_sma_energy_lifetime` |
| Grid (Shelly 3EM) | `sensor.shelly_netz_3em_leistung` (+ = import) | `sensor.power_{import,export}_total` |
| Battery (EcoFlow AC Pro) | `sensor.ef_60400_battery_power` (+ = charging), SoC `sensor.ef_60400_battery_level` | `sensor.ac_pro_battery_{charge,discharge}` |

`sleep` is computed by `dashboardSleepSecs()`, which is duplicated in both functions: 600 s during the day; from 23:00 to 06:00 it sleeps until 06:00. The flow has no handler for `DASHBOARD_LOG_URL`.

## Generated image and font headers

`src/icons.h`, `src/weatherIcon72.h` and `src/roboto*.h` are generated C arrays. Don't edit them by hand; regenerate them instead. The scripts need Python with Pillow (images) or freetype-py (fonts), and Inkscape for SVG→PNG.

- Images: `imgconvert.py -i <png> -n <name> -o <out.h>` turns an image into 4-bit grayscale `<name>_width/_height/_data`. Copies of the script live in `icons/` (weather icons, 142 px wide, via `convert.bat`), `assets/icons/` (humidity/temperature, via `generate.bat`) and `img/` (e.g. `open-window`). Paste or concatenate the output into `src/icons.h` or `src/weatherIcon72.h`.
- Fonts: `img/fontconvert.py <name> <size> img/Roboto-Regular.ttf`. Its `intervals` list controls which code points are included (ASCII + `°`; add 0xC4–0xFC for umlauts).
