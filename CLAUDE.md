# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

ESP32 firmware for a LilyGo T5 4.7" e-paper display (960x540, 4-bit grayscale; board docs in `assets/LilyGo-EPD47.pdf`). It runs on a Li-ion cell, so **low power use is the main design constraint**. Each wake-up fetches a JSON document for the current page from a Node-RED backend, renders it, and goes back to deep sleep. The top button (GPIO35) cycles through the pages:
1. **Klima**: room climate + hourly weather
2. **Energie**: live PV/grid/battery values, today's totals, hourly bars for today

`assets/` also holds the CAD/STL files for the case.

## Build / flash

PlatformIO, Arduino framework, PSRAM, `huge_app.csv` partitions (the fonts and icons don't fit the default 1.3 MB app partition). Two environments:
- **`t5-core2`** (default): espressif32@^6.10 (Arduino core 2.0.17 / ESP-IDF 4.4) with LilyGo-EPD47 1.1.0, **pinned to commit `05491f9`**, because `display.h` works around quirks of that revision (see below).
- `esp32dev` (legacy): espressif32@3.5.0 (Arduino core 1.0.6) with the old LilyGoEPD47 0.1.0 checkout (`sha.1aebee7`, unpinned git URL) in `.pio/libdeps/esp32dev`. Newer platforms fail inside that old library (`libjpeg.c`, missing `esp_adc_cal.h`), and the current library doesn't build on 3.5.0. The `multi-page-energy` branch is the stable state on this env.

```
pio run                      # build (t5-core2)
pio run -t upload            # flash (921600 baud)
pio device monitor           # serial at 115200, with esp32_exception_decoder
```

Debug/timing build: `PLATFORMIO_BUILD_FLAGS="-DDEBUG_LOG -DDEBUG_SLEEP_SECS=20" pio run -t upload`. This enables the Logger (timing lines: `Setup at`, `Indicator shown at`, `Wifi connect took`, `Fetch took`, `Draw took`, `Awake for`) and wakes every 20 s. Flash a normal build afterwards. Without a full rebuild, changed flags may not take effect everywhere.

There are no tests or linters (`test/` holds only the PlatformIO placeholder README). `src_dir = .` in `platformio.ini`, so the project root is the source root.

**Required, untracked:** `include/Secrets.h` (gitignored) must define `WIFI_SSID`, `WIFI_PASSWD`, `HOSTNAME`, `DASHBOARD_URL` (base URL; page suffixes are appended) and `DASHBOARD_LOG_URL` (POST target for JSON parse errors). Never commit it.

## Code layout

`src/main.cpp` is the **only translation unit**. `display.h`, `page_climate.h` and `page_energy.h` are header-only and must be included only from `main.cpp`, for two reasons:
- The font/icon headers define `const` arrays, so a second `.cpp` including them would duplicate them in flash.
- `include/Logger.h` defines the global `Logger`, so a second `.cpp` would fail to link.

- `display.h`: framebuffer (PSRAM), `beginFrame()`/`flushFrame()`, status bar with battery and page dots, text helpers, `drawLoadingIndicator()`, `drawMessage()` for full-screen errors.
- `page_*.h`: each page exposes `render<Name>Page(JsonDocument&)` and draws only below the status bar.
- `main.cpp`: the `pages[]` table (`{title, urlSuffix, render}`). Adding a page = a new header + one table entry + a backend route.

## Runtime flow (`setup()`, `loop()` is never reached)

1. Wake cause EXT1 (button) → `currentPage = (currentPage + 1) % PAGE_COUNT`. A timer wake re-renders the same page. State lives in `RTC_DATA_ATTR` variables (page, failure count, WiFi channel/BSSID, low-battery flag), which a power-on reset clears.
2. Read the battery **before WiFi**: `epd_poweron()` powers the divider on GPIO36. Below 3.3 V (and above 2.5 V, so USB without a battery is ignored), the device draws "Akku leer" once and sleeps with button wake only.
3. `startWifi()` starts the connection without blocking: static IP `192.168.178.56`, cached channel/BSSID. If the driver's stored config already matches, it calls `esp_wifi_connect()` directly instead of `WiFi.begin()`.
4. On a button wake only, `drawLoadingIndicator()` draws a black pill "> <page title>" into the empty status-bar area while WiFi connects on core 0. It appears about 1 s after the press, takes about 0.37 s, and doesn't delay WiFi.
5. `finishWifi()` waits for the connection, then GET `DASHBOARD_URL + page.urlSuffix` into a 64 KB `DynamicJsonDocument` (ArduinoJson 6).
6. Radio off, render and flush. Everything runs at **240 MHz** (`CPU_MHZ_NETWORK`/`CPU_MHZ_DISPLAY`):
   - The EPD driver's `busy_delay` timings count CPU cycles calibrated for 240 MHz, so never draw at 80 MHz.
   - Core 2.x re-derives the WPA key (PMK) on every wake, which is CPU-bound: about 1.45 s at 240 MHz vs about 4 s at 80 MHz.
   - Setting a precomputed hex PSK is rejected on core 2.x.

   A typical button wake: boot 0.49 s, WiFi about 1.5 s, fetch 0.1–0.6 s, draw 1.6 s; 3.8–4.5 s awake in total.
7. Sleep for the response's `sleep` seconds (clamped to 60 s–12 h; 600 s if missing), with ext1 wake on GPIO35. The firmware first waits for the button to be released, because a held button would wake it again immediately.

A button press while awake is caught by a GPIO interrupt (`pressedWhileAwake`). The device then sleeps 1 s, and the next wake counts as a button wake (`pendingPageAdvance`).

On a WiFi, HTTP or JSON failure, the error screen is drawn only on the first failure or on a button wake. The retry interval doubles from 600 s up to 1 h. The fonts only contain ASCII plus `°`, so on-screen text must avoid umlauts.

`flushFrame()` clears the panel once (`epd_clear_area_cycles(..., 1, 50)`) and then draws `DRAW_PASSES` grayscale passes (default 1, about 1.6 s; 2 gives more contrast and takes about 1.2 s longer).

Quirks of the pinned library's 1-bit path (`epd_draw_frame_1bit`), which `drawLoadingIndicator()` works around:
- It never resets the row-skip state, so rows skipped *after* the area may be clocked with stale data (from reading the code, not observed). The indicator therefore uses a full-height area with all-zero (no-op) rows outside the pill.
- It swaps each pair of 8-pixel bytes on output, which the 4-bit path no longer does. The indicator pre-swaps with `byte ^ 1`, so the pill's x and width must be multiples of 16.
- Bit set = darken, and the LSB is the leftmost pixel. The `mode` argument is ignored.

Don't use `epd_draw_image()` for the indicator: it always runs 15 grayscale frames, which took 1.65 s even for the small pill.

Open issue: the user once reported the entire screen being "sometimes black" (2026-12-11), while the `epd_draw_image()` version of the indicator was in use or had just been replaced. The cause was never found. It wasn't reported again after the switch to 1-bit frames, but that was only tested with a few presses.

Drawing uses the LilyGo-EPD47 `epd_driver.h` API (`writeln`, `get_text_bounds`, `epd_fill_rect`, `epd_copy_to_framebuffer`, …). Colors are 0–255 gray, quantized to 4 bits; `0` is black and `0xFF` is white. `Logger` (`include/Logger.h`) is **disabled by default**; call `Logger.setEnable(true)` to see serial logs. It has its own small formatter (`%s %d %i %c %f %l %t %T`). Most of `include/Defines.h` is left over from another project and unused.

### WiFi connect time: what was already tried

Further tuning was stopped deliberately; about 2 s plus the loading indicator is accepted.
- **Core 1.0.6:** about 2.1 s is spent inside the driver before it switches channel. CPU speed, channel/BSSID hints, the autoconnect setting and a deauth delay made no difference. The first wakes after a reset take about 2.4 s longer, because a config change forces a new PMK. The driver doesn't connect without `begin()`.
- **Core 2.x:** `setAutoConnect()` is a stub, and `WiFi.begin()` always rewrites the driver config. Calling `esp_wifi_connect()` directly still re-derives the PMK on every wake, so only the 240 MHz clock helped.
- ESP8266 tricks (about 300 ms with a cached channel/BSSID) don't carry over.

### Hardware notes

- User buttons are on GPIO34, GPIO35 (top, the only one used) and GPIO39, each with an external 100k pull-up and 100 nF capacitor. S5 is reset, which clears the RTC state.
- To log serial without resetting the board, open the port with DTR and RTS off. Uploading fails while a logger holds the port.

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
