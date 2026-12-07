# Porting SquachWatch-CYD to the Waveshare ESP32-S3-Touch-AMOLED-2.06

Working notes and plan for a new build target, `ws-amoled-206`, that runs the
watch firmware on Waveshare's 2.06" AMOLED watch board. Written 2026-12-06
against fork commit `b90ea77`. **Nothing here has been compiled or run yet**;
every "verify" note is something to confirm on the bench.

This file is the brief for whoever picks the work up, human or Claude Code.
Line numbers drift, so hook sites are given as a `grep` you can run rather
than as line numbers.

---

## 0. Getting started on Odin with Claude Code

```bash
# once
pipx install platformio             # or: pip install --user platformio
sudo usermod -aG uucp $USER         # Arch/EndeavourOS serial group; log out and back in
curl -fsSL https://raw.githubusercontent.com/platformio/platformio-core/develop/platformio/assets/system/99-platformio-udev.rules \
  | sudo tee /etc/udev/rules.d/99-platformio-udev.rules && sudo udevadm control --reload-rules

# the work
git clone https://github.com/PlonkWorks/squachwatch-cyd && cd squachwatch-cyd
git checkout waveshare-amoled-206
pio run -e twatch-s3                # baseline: proves the toolchain before anything changes
claude
```

The first `pio run` downloads the pinned platform (`espressif32@6.5.0`,
Arduino core 2.0.14) and takes a while. Build `twatch-s3` **before** changing
anything, so a later failure is known to be ours.

Suggested first prompt:

> Read docs/PORTING-AMOLED-206.md. Do Phase 1, step 1 only (the build env, the
> user-setup header and the CO5300 driver with SQW_QSPI_TEST on). Build
> `ws-amoled-206` and `twatch-s3`, fix errors, then stop and tell me what to
> look for when I flash it. Explain your reasoning for each change; I'm
> learning this codebase.

Plug the board in over USB-C. Flash with
`pio run -e ws-amoled-206 -t upload`, and watch the log with
`pio device monitor -e ws-amoled-206`. If the port won't open, hold BOOT
while you tap PWR to force download mode.

---

## Bench results, 2026-12-06 (read this first)

Phase 1 steps 1, 2 and 4, plus the SD part of step 6, are done and run on
the board. Where this plan turned out wrong:

- **ALDO2 must be on.** The panel's DSI_PWR_EN (connector pin 21) is pulled
  up to ALDO2 through R10. On the test unit ALDO2 was off, left that way by
  some earlier firmware: the AXP2101 keeps its settings while the battery is
  connected. The panel took its whole init and stayed black.
  `WsAmoled::begin()` (src/ws_amoled_206_board.cpp) now switches ALDO2 on
  before `tft.init()`, and only if its voltage register already reads the
  schematic's 3.3 V. That is the one exception to "leave the rails alone"
  below. The boot log dumps every rail (`[pmu]` lines).
- **The corners are rounded with a radius of about 110–123 px**, measured
  with a corner ruler on the board. The app's frame is no longer 408 × 500
  at the glass's top-left. It is inset 24 px at the sides and 52 px at the
  top and bottom, which a `static_assert` in co5300_qspi.h checks against
  the radius.
- **The app draws at 240 × 264, and the driver stretches it 1.5×** onto that
  360 × 396 patch of glass. At 314 ppi the app's pixel fonts drawn 1:1 were
  too small to read. At 1.5× they come out about as big as on the T-Watch
  S3, and on the board they're sharp (2026-12-06). The stretch lives in
  `Co5300::setWindow/queuePixels/fillRect`, so FramePush is unchanged. It
  also puts the app on its normal 240-wide layout instead of the 3.5"
  "large" one, which partly replaces Phase 3 below: the watch screens need
  that layout to fit 240 × 264, not 408 × 500.
- **The SD card is not optional in Phase 1.** Without its own branch,
  sd_log.cpp's CYD path runs `SPI.begin(18, 19, 23, 5)`, which drives the
  motor (18) and one of the panel's data lines (5).
- **The border has to be cleared.** Glass the app never draws shows what the
  panel's memory held at power-on (a green stripe). `Co5300::begin()` clears
  all 410 × 502 to black first.
- Colours (no inversion, RGB), orientation (rotation 0), the `0x2C` then
  `0x3C` framing and 40 MHz all work. Touch passes straight through, offset
  by the inset. Push about 6 ms, about 57 fps.

---

## 1. The board, verified

Sources: Waveshare's wiki page, their repo `waveshareteam/ESP32-S3-Touch-AMOLED-2.06`
(the Arduino `pin_config.h`, the factory firmware, and the V1.0 schematic PDF),
and the Muse gadget SDK's board notes.

| Part | Detail | Pins / address |
|---|---|---|
| MCU | ESP32-S3R8, 8 MB **octal** PSRAM, 32 MB flash | native USB 19/20 |
| Display | CO5300 AMOLED, 410 × 502, QSPI | SIO0–3 = 4/5/6/7, SCLK 11, CS 12, RST 8, TE 13 |
| Touch | FT3168 (FocalTech, ft5x06 family) | I2C 0x38, INT 38, RST 9 |
| I2C bus (shared) | touch, PMU, RTC, IMU, both codecs | SDA **15**, SCL **14** |
| PMU | AXP2101 | 0x34; **IRQ not wired to the ESP32** |
| PWR button | AXP2101 **PWRON** only | read through the PMU over I2C |
| BOOT button | GPIO0, low when pressed | |
| Motor | GPIO18 → transistor → motor, **active high** | Waveshare caps a pulse at 250 ms |
| IMU | QMI8658C | INT 21 |
| RTC | PCF85063ATL, backup supply from the AXP2101 | INT 39 (reported always low: Waveshare issue #7) |
| Speaker | ES8311 → NS4150B amp | MCLK 16, BCLK 41, WS 45, DOUT 40, amp enable 46 |
| Mics | ES7210 | DIN 42 (not needed) |
| SD | TF slot, SDMMC 1-bit | CLK 2, CMD 1, D0 3, D3/CS 17 |
| Radios | WiFi + BLE only | no LoRa, no GNSS |

### AXP2101 rails: leave them alone

From the schematic: DCDC1 = 3.3 V system; ALDO1/ALDO2 = 3.3 V peripheral
rails; ALDO4 = 1.8 V; BLDO1 = 1.2 V; BLDO2 = 2.8 V. The 1.8 / 2.8 / 1.2 V
rails are the AMOLED's own supplies. Waveshare's examples never write a rail;
they run on the chip's factory (OTP) settings, and so does the Muse port.

**Why it matters:** `twatchPowerUp()` sets ALDO1–4 and BLDO2 to 3.3 V,
because that's what LilyGo's board wants. Run it here and 3.3 V lands on the
panel's 1.8 V and 2.8 V rails. That can damage the panel. Phase 1 writes only
the charger settings and the ADC enables, never a rail voltage.

### Other traps found while reading

- **GPIO35 is the AXP2101's IRQ on the schematic**, but on an octal-PSRAM S3
  that pin belongs to the PSRAM bus (Waveshare issue #17). Never
  `pinMode(35, ...)`. Poll the PMU's IRQ register over I2C instead, which is
  what the T-Watch code already does (`twatchCrownTick()`).
- **The CO5300 wants every window on even pixels.** Waveshare's LVGL glue
  rounds x1/y1 down to even and x2/y2 up to odd, on both axes. A window that
  starts on an odd column smears. The Freenove ST77922 had the same rule; see
  the comment above `const int32_t align = 4;` in `frame_push.cpp`.
- **There's a 22-column offset.** The 410-pixel-wide glass sits at columns
  22–431 of the controller's 480-column RAM. Rows have no offset.
- **There's no backlight.** Brightness is register 0x51 (0–255). Black pixels
  are off, so dark UI costs less battery.

---

## 2. What changes compared with the T-Watch S3 build

| Area | T-Watch S3 | AMOLED 2.06 | Work |
|---|---|---|---|
| Chip, PSRAM, USB | S3, 8 MB OPI, native USB | same | reuse the env's memory flags |
| Flash | 16 MB | 32 MB | keep the 16 MB table for now (Waveshare's own configs also say 16 MB, QIO) |
| PMU | AXP2101 on Wire1 10/11 | AXP2101 on Wire 15/14 | new init, **no rail writes** |
| Display | ST7789 SPI via TFT_eSPI | CO5300 QSPI | new driver behind the existing `QspiPanel` abstraction |
| Touch | FT6336 | FT3168 at the same address and registers | reuse `CapTouch`, add reset pin 9 |
| Crown / PWR | PMU PKEY IRQ, polled | same mechanism | reuse |
| Haptics | DRV2605 over I2C | GPIO18 motor | new pattern player |
| Motion | BMA423 | QMI8658C | Phase 4; until then "no sensor" = always moving, a safe default |
| RTC | PCF8563 | PCF85063 | Phase 4; similar chips, different register map |
| LoRa | SX1262 | none | drop: don't define `SQUACH_LORA` |
| GNSS / wardrive | yes (S3 Plus) | none | drop |
| SD | none | SDMMC 1-bit | gain: SD logging comes back |
| Speaker | none | ES8311 | gain: `Sound` already drives this codec |

---

## 3. The decisions, and why

**3.1 Two phases instead of one big change.** Phase 1 brings the board up as
a *plain* S3 board, the way `FREENOVE_S3_35` was added (about 25 small hooks).
Phase 2 then splits `TWATCH_S3` into "watch behaviour" and "T-Watch
hardware". If the screen stays dark after Phase 1, the cause is the panel
driver, not a 110-site refactor. One unknown at a time.

**3.2 A board module, not inline code.** Hardware-specific code goes in
`src/ws_amoled_206_board.cpp`, behind a namespace `WsAmoled`. That copies the
existing pattern of `meowkit_board.cpp` and `waveshare_c5_board.h`. Each
`main.cpp` hook becomes a single call such as `WsAmoled::begin()`, which
keeps the 13,700-line file from growing another island of `#if` blocks.

**3.3 The panel driver goes behind `QspiPanel`.** `include/qspi_display.h`
already chooses between two QSPI panels with
`namespace QspiPanel = St77922;` / `= WioL2;`. FramePush's QSPI route
(hashing, dirty-row spans, the DMA push task, rotation) only ever calls
`QspiPanel::begin/ready/setWindow/queuePixels/wait/fillRect/invert` and reads
`PANEL_W/PANEL_H`. A new `Co5300` namespace with those same functions gets all
of that for free. This is the biggest win in the port.

**3.4 The app sees a 408 × 500 panel.** FramePush rejects any frame whose
width isn't a multiple of 4 (`(w & 3)` in `pushNow()`) or whose pixel count
isn't a multiple of 32 (`PX_PER_BURST`). 410 fails the first test and
410 × 502 fails the second. 408 × 500 passes both: 204,000 / 32 = 6,375.

The driver puts that frame at panel columns 22 + 0 … 22 + 407 and rows
0 … 499, so it starts on an even column. That leaves 2 px dark at the right
and bottom edges, which is invisible on an AMOLED.

The alternative was relaxing FramePush's checks, which every board shares.
That's not worth the risk for 2 pixels. Centring the frame would need a 1 px
offset, which breaks the even-pixel rule.

**3.5 `MAX_ROWS` becomes per-board.** It's currently 480 ("the tallest
there is"). Use `#if defined(WS_AMOLED_206) 500 #else 480`, so no other board
changes size.

**3.6 Motor patterns are timed GPIO, never blocking.** `twatchBuzz()` sends
DRV2605 waveform numbers. Here a pattern is a short list of `{on_ms, off_ms}`
pairs, stepped from `loop()`. Every "on" is capped at 250 ms, as Waveshare's
factory firmware does, so a crash or hang can't leave the motor running.

Start with plain on/off. Add LEDC PWM later only if full power feels harsh.
`Settings::buzzStrength()` maps cleanly to a PWM duty.

**3.7 The PWR button works like the crown.** Enable only
`XPOWERS_AXP2101_PKEY_SHORT_IRQ` and poll `getIrqStatus()` every 100 ms,
which is `twatchCrownTick()` exactly. A long press (about 6 s) is handled
inside the PMU as a hard power-off, with no firmware involved, just as on the
T-Watch.

---

## 4. Phase 1: bring-up as a plain board

New define: **`WS_AMOLED_206`**, alongside `SQW_S3`. Do the steps in order and
flash after each one.

### Step 1: env, setup header, panel driver

**`platformio.ini`**, a new env modelled on `[env:twatch-s3]` and
`[env:freenove-s3-35]`:

```ini
[env:ws-amoled-206]
board = esp32-s3-devkitc-1
board_build.arduino.memory_type = qio_opi
board_build.flash_mode = qio
board_build.f_flash = 80000000L
board_upload.flash_size = 16MB          ; the part is 32 MB; 16 MB table for now (see §2)
board_upload.maximum_size = 16777216
board_build.partitions = partitions_twatch.csv
monitor_speed = 115200
upload_speed = 115200
lib_deps =
    ${env.lib_deps}
    lewisxhe/XPowersLib@^0.3.3
build_flags =
    -DWS_AMOLED_206=1
    -DSQW_S3=1
    -DSERIAL_BAUD=115200
    -DARDUINO_USB_MODE=1
    -DARDUINO_USB_CDC_ON_BOOT=1
    -DBOARD_HAS_PSRAM
    -DUSER_SETUP_LOADED=1
    -DSQW_QSPI_TEST=1                   ; bring-up only: remove once colours are right
    -include $PROJECT_DIR/include/ws_amoled_206_user_setup.h
    ${env.nimble_flags_mesh_ring}
    -DSQUACH_MESH=1
```

The black box already lands in the right place: `blackbox.cpp` gives every
`SQW_S3` board without `SQW_FLASH_8MB` the address 0x810000, which is
`partitions_twatch.csv`'s free gap. Update that table's header comment to name
the new board.

**`include/ws_amoled_206_user_setup.h`**: copy
`freenove_s3_35_user_setup.h`, set `TFT_WIDTH 408` and `TFT_HEIGHT 500`. Like
that file, TFT_eSPI is a type only and never touches a bus.

**`include/co5300_qspi.h`** and **`src/co5300_qspi.cpp`**: copy
`st77922_qspi.*` and change the following.

- `namespace Co5300`, `PANEL_W = 408`, `PANEL_H = 500`, `COL_OFF = 22`,
  `ROW_OFF = 0`.
- Pins: `IO_SCLK 11, IO_D0 4, IO_D1 5, IO_D2 6, IO_D3 7, IO_CS 12, IO_RST 8`.
  There's no backlight pin.
- **Drop `SPICOMMON_BUSFLAG_IOMUX_PINS`.** These aren't the S3's IO_MUX
  FSPI pins, so the bus runs through the GPIO matrix. Start `QSPI_HZ` at
  40 MHz. Waveshare's Arduino examples run 80 MHz on the same pins, so try 80
  once the picture is right.
- Reset in `begin()`: RST high, wait 10 ms; low, wait 200 ms; high, wait
  200 ms (from `Arduino_CO5300::tftInit`).
- The init stream, in the existing `reg, count, delay_ms, bytes…` format.
  This is Arduino_GFX's `co5300_init_operations`, which Waveshare uses:
  ```
  0x11, 0, 120,               // sleep out
  0xFE, 1, 0, 0x00,           // command page 0
  0xC4, 1, 0, 0x80,           // SPI mode control: QSPI
  0x3A, 1, 0, 0x55,           // 16 bits per pixel
  0x53, 1, 0, 0x20,           // brightness control on
  0x63, 1, 0, 0xFF,           // HBM brightness
  0x29, 0, 0,                 // display on
  0x51, 1, 0, 0xD0,           // brightness
  0x58, 1, 0, 0x00,           // sunlight contrast enhancement off
  0x36, 1, 0, 0x00,           // MADCTL: portrait, RGB
  ```
  Unlike the ST77922 sequence, there's no `0x21` inversion. Check the colours
  with the quadrant test before deciding.
- `setWindow()` adds `COL_OFF`/`ROW_OFF` before writing 0x2A/0x2B.
- `queuePixels()`: the framing is identical (one-lane 0x02 for commands,
  four-lane 0x32 for pixels). Keep "open with a bare 0x2C, then send pixels
  behind 0x3C". If the first frame comes out wrong, try sending the first run
  directly behind 0x2C, which is how Arduino_GFX does it.
- `fillRect()`: round x and y down to even, and w and h up to even, before
  `setWindow`. Only the rare direct draws use this, and painting one extra
  pixel is acceptable there.
- New `brightness(uint8_t)` (writes 0x51) and `sleep(bool)` (DISPOFF+SLPIN /
  SLPOUT, wait 120 ms, DISPON).
- `SQW_QSPI_TEST`: the same four quadrants, without the backlight line.

**`include/qspi_display.h`**: add `#elif defined(WS_AMOLED_206)` →
`#include "co5300_qspi.h"`, `namespace QspiPanel = Co5300;`.

**`src/qspi_display.cpp`**: add `|| defined(WS_AMOLED_206)` to the file guard.

**`include/frame_push.h`**: add `|| defined(WS_AMOLED_206)` to the condition
that sets `SQW_FRAME_PUSH / SQW_PUSH_DMA_ONLY / SQW_PUSH_QSPI = 1`.

**`src/frame_push.cpp`**: make `MAX_ROWS` per-board (§3.5).
`QSPI_CHUNK_ROWS = 32` gives two 408 × 32 × 2 = 26 KB internal-DMA bounce
buffers. If `[push] QSPI: no room for the bounce buffers` shows up, drop it to
16.

**Flash check for step 1:** the serial log shows the `[co5300] up` line, and
the panel shows red top-left, green top-right, blue bottom-left, white
bottom-right for three seconds. Wrong colours mean the RGB/BGR bit (MADCTL
0x08) or the inversion setting. A mirrored picture means MADCTL flips (0x02 /
0x05).

### Step 2: `main.cpp` display hooks

Run `grep -n 'FREENOVE_S3_35' src/main.cpp`. At each site, add
`WS_AMOLED_206` beside it, or give it its own branch:

| grep hit | What it is | AMOLED action |
|---|---|---|
| `#include "st77922_qspi.h"` block near the top | panel includes | include `co5300_qspi.h`, `ws_amoled_206_board.h` |
| `#define BL_PIN_S3` chain | backlight pin | none; brightness goes through `applyBrightness()` |
| `PANEL_NEEDS_INVERSION` chain | panel inversion | set from what the quadrant test showed |
| `QspiTFT tft;` | the tft object | add to that condition |
| `applyBrightness()` | screen dim/off | `Co5300::brightness(duty)`; on timeout `Co5300::sleep(true)` and drop to SLEEP CPU, as the watch does |
| `chargeDraw()` busLock exclusions | direct draws | mirror the Freenove 3.5 |
| the DISPOFF/SLPIN block before deep sleep | power-off | `Co5300::sleep(true)` |
| `info.boardName` chain | name in the update / diagnostics screens | `"ws-amoled-206 BETA"` |
| `SQW_BOOT_BTN` condition | BOOT as the pocket button | include it: GPIO0 is a free button here |

Also check the `#if (defined(SQW_S3) && !SQW_PUSH_QSPI ...` frame-buffer
allocation path. It should already route correctly because `SQW_PUSH_QSPI`
is 1.

### Step 3: power chip, battery, PWR button (`ws_amoled_206_board.cpp`)

Template: the `WS_C5_35` block (`grep -n 's_c5pmu' src/main.cpp`). That's a
non-watch board with an AXP2101 sharing an I2C bus with its touch chip, which
is exactly this board's situation.

```cpp
namespace WsAmoled {
bool begin();                                 // Wire.begin(15, 14); PMU; motor pin low; touch reset
void batteryLine(char* out, size_t n);        // "81% 4.12V" / "CHG 81%"  -> boardBatteryLine()
bool batteryState(uint8_t& pct, bool& chg);   // the home screen's lava lamp
bool pwrPressed();                            // PKEY short-press IRQ, polled; feeds pocketPress()
void buzz(uint8_t pattern);                   // see step 5
void tick(uint32_t now);                      // motor pattern stepper + PWR poll, from loop()
}
```

In `begin()`, set only these on the PMU: `setVbusCurrentLimit(500 mA)`,
`setChargerConstantCurr(200 mA)` (the battery is small; check its label
before going higher), `setSysPowerDownVoltage(2600)`,
`enableVbusVoltageMeasure()`, `enableBattVoltageMeasure()`,
`enableSystemVoltageMeasure()`, and `enableBattDetection()`. Then disable
all IRQs, clear them, enable `PKEY_SHORT`, and turn on button-battery
charging for the RTC backup (`setButtonBatteryChargeVoltage(3300)` /
`enableButtonBatteryCharge()`; check on the schematic that a backup cell or
supercap is actually fitted).

**Never call `setALDOx/BLDOx/DCx` or `enable/disable` on any rail** (§1).

Print what the chip reports at boot, as `twatchPowerUp()` does. Those
numbers are the first thing to read in the serial log.

Hook it into `setup()`. Bring the board up early, before
`tft.init()`, because the touch reset and the I2C bus come first. Then add
`WS_AMOLED_206` to the `SQW_POCKET` condition, and set `POCKET_HOW` to
"Press PWR to wake". Call `WsAmoled::tick()` from `loop()` next to where
`twatchCrownTick()` runs.

### Step 4: touch

`CapTouch::begin(15, 14, 9, 0x38, 400000)`. The FT3168 answers at 0x38 with
the same 0x02… point registers the FT6336 uses, so `CapTouch::read()` should
work unchanged.

Add `WS_AMOLED_206` to the "reports panel pixels, nothing to calibrate"
condition (the one with `CROWPANEL7 || FREENOVE_S3_35 || TAB5 || MEOWKIT`)
and to the touch-probe dispatch condition right above it. Set
`CAP_NX/NY_MIN/MAX` to 0…409 / 0…501, then subtract nothing.

Touch coordinates are glass pixels, and the app frame starts at glass
(0,0), so the mapping is direct. Points in the 2 px dark strip clamp to
407/499.

**Flash check:** tap each corner and watch the `[touch]` log, or use the
touch diagnostics screen.

### Step 5: motor

`pinMode(18, OUTPUT); digitalWrite(18, LOW);` first thing in `begin()`.

Patterns, matching the watch's `Buzz` kinds:

- ALERT: 1 × 200 ms
- WATCH: 3 × 200 ms with 120 ms gaps
- MESSAGE: 1 × 40 ms
- SAMPLE: the current strength's ALERT

Copy the gating from `twatchBuzz()`: the `Settings::buzz()` check, and the
"one ALERT per 10 s" rule.

Add a `BUZZ` console command in `clock.cpp`'s command parser so it can be
tested without waiting for a detection.

### Step 6: the rest

- **`src/sd_log.cpp`**: a `WS_AMOLED_206` branch with
  `pinMode(17, OUTPUT); digitalWrite(17, HIGH);` (D3 must be high in 1-bit
  mode), then `SD_MMC.setPins(2, 1, 3)` and `SD_MMC.begin("/sd", true, ...)`.
  Copy the Wio L2's line.
- **`src/sound.cpp` / `include/sound.h`**: add to the board list with
  `PIN_MCK 16, PIN_BCK 41, PIN_WS 45, PIN_DOUT 40, PIN_AMP 46`. The NS4150B
  enable is active **high**, so check `s_ampLow` handling. `Sound::begin()`
  goes after `WsAmoled::begin()`, since the codec sits on the same bus.
- **`src/ui_settings.cpp`**: add the board to the BATTERY-row conditions
  (`grep -n 'FREENOVE_S3_35' src/ui_settings.cpp`).
- **`src/status_light.cpp`**, **`src/clock.cpp`**, **`include/sense_cyd.h`**:
  grep `FREENOVE_S3_35` and decide each one. Most are "SD present" or
  "S3 with PSRAM" checks, and the answer is to include the new board.

**End of Phase 1:** the board boots and shows the UI as the app lays it out
for 408 × 500 (the large-panel layout, since the short side is ≥ 320).
Touch works, the screen sleeps on timeout and wakes on PWR, the battery
reads, SD mounts, the motor buzzes on an alert. `twatch-s3` still builds.

---

## 5. Phase 2: the `SQW_WATCH` split

The goal is to have the T-Watch's power behaviour (radio duty cycle, screen
sleep, sleep CPU, the self-heal, watch settings) run on the AMOLED too.

**Rule:** add `-DSQW_WATCH=1` to both `twatch-s3` and `ws-amoled-206`. At
every `TWATCH_S3` site, change it to `SQW_WATCH` if the code is about how a
watch should behave. Keep `TWATCH_S3` if it's about LilyGo's hardware.

The T-Watch defines both flags, so its build is unchanged by construction.
Only the AMOLED build gains code, and that code needs the AMOLED's
equivalents of the hardware calls.

Classification from reading the sites (about 55 in `main.cpp`, 55 elsewhere):

**→ `SQW_WATCH` (behaviour)**

- `settings.cpp`: rotation lock default, POWER SAVER default and its
  one-time `pwrWatch1` flip, the BLE listen / sleep-CPU / radio duty
  defaults, the screen timeout ignoring the master switch, and the
  auto-quiet SAVER 5.
- `ui_power.cpp/.h`: the RADIO DUTY row, and the timeout that's always on.
- `clock.cpp`: no CHARGE MODE (two sites).
- `detection.h/.cpp`: `bleArrivals()` / `bleArrivalsRoll()` / `noteBleAddress()`,
  the BLE-arrivals report, and `SLIM_WIFI = false`.
- `main.cpp`: heal-count RTC word and `takeHealCount()`; `chargeModeOn()`
  stubs; `SQW_POCKET` list; `s_panelAsleep`, `s_onUsb`, `s_radiosResting`;
  `applyCpuClock()` sleep CPU; `twatchStill` declaration plus the
  auto-snooze use (with "no sensor" = moving); the quiet-trackers gate;
  `twatchRadioTick()`; the radio heal (`twatchPowerCycle`, `bleShouldHear`,
  `twatchRadioHealTick`); `twatchBatteryTick()` and its samples; the "lit on
  USB" rule in the power saver; the WATCH SETTINGS page wiring.
- `blackbox.cpp`: the battery ring (five sites).
- `ui_settings.cpp`: the WATCH SETTINGS page and its rows, except the GPS,
  wardrive and LoRa rows.
- `ui_clear.cpp`: `drawCornerClock()`, and `tilesLow = true`.

**Keep `TWATCH_S3` (LilyGo hardware)**

- `twatchPowerUp()` with its rail writes (never on the AMOLED).
- The DRV2605 driver.
- The BMA423 and PCF8563 code.
- `PANEL_NEEDS_INVERSION` and the ST7789 DISPOFF/SLPIN in
  `applyBrightness()`.
- `DEFAULT_ROTATION = 2`.
- The LoRa pins (`lora_radio.cpp`) and the `lora_sniffer.cpp` core pinning.
- The GNSS and wardrive pieces (`detection.cpp` wardrive blocks,
  `wardrive.cpp`, the GPS badge, the WD rows, `twatchGpsState`).
- `sd_log.cpp`'s "no slot" line.
- `alert_skin.h` / `alley_bg.h` (asset-size choices; revisit).

**The glue:** behaviour code calls hardware through a few names. Rather than
adding `#if` blocks at every call, give both boards the same functions:

| Name the behaviour code calls | T-Watch | AMOLED |
|---|---|---|
| `s_pmu` (AXP2101 object) | Wire1 | Wire; the **same class** |
| `twatchBuzz(Buzz)` | DRV2605 | `WsAmoled::buzz` |
| `twatchStill()` | BMA423 | `false` until Phase 4 |
| `twatchBatteryLine/State` | `s_pmu` | the same body works |
| `twatchCrownTick()` | PKEY poll | the same body works |
| `twatchChipC()` | `s_pmu` temperature | the same body works |

Renaming `twatch*` → `watch*` would be tidier but touches upstream-shared
lines. Keep the names in the fork, and only rename if you plan to send this
upstream.

Use `git grep -n TWATCH_S3` before and after; every site should be decided
on purpose. Build both envs after each file.

---

## 6. Phase 3: native 410 × 502 layout

The app picks its look from the panel size: `Theme::setLarge(true)` when the
short side is ≥ 320 (`theme.h`, "A panel 320 or more on its SHORT side"). At
408 × 500 that fires, so Phase 1 already gets the 3.5" boards' scaled
chrome. That's a working start, not a watch layout.

Suggested order:

1. Add a third tier, for example `Theme::setWatchLarge()` or a size class
   enum instead of a bool, so 408 × 500 portrait isn't treated as a 3.5"
   landscape screen.
2. Do the wrist screens first: the home screen (`ui_clear.cpp`), the alert
   card and WATCH alert, the corner clock, toasts.
3. Then settings lists (row height from `Theme::listRowPad()`), the dex, the
   log.
4. Leave rare screens (diagnostics, calibration, update) on the large
   layout until last.
5. AMOLED care: prefer true black backgrounds, which cost no power and
   avoid burn-in. Keep static bright elements (title bars, pills) dim, or
   shift them by a pixel now and then.

---

## 7. Phase 4: the remaining sensors

- **QMI8658C** at 0x6B (or 0x6A). Accelerometer only, low-power mode, about
  12.5 Hz. Replaces the BMA423 in `twatchMotionTick()`. Waveshare ships
  `SensorLib`'s `SensorQMI8658.hpp`, which is a good register reference.
- **PCF85063** at 0x51. The time registers start at 0x04 (the PCF8563's
  start at 0x02), and the status bits differ. Port `rtcRead()`/`rtcWrite()`
  and the "our mark" trick.
- **Later:** AOD mode (registers 0x48/0x49/0x4A) for a dim always-on clock;
  TE (GPIO13) to sync pushes and stop tearing.

---

## 8. Verify on the bench

- [ ] Panel colour order and inversion (quadrant test).
- [ ] Column offset: no garbage column at the left or right edge.
- [ ] QSPI clock: 40 MHz works; does 80?
- [ ] `0x2C` then `0x3C` framing works, or the first run needs to go behind
      `0x2C`.
- [ ] Touch at 0x38 reads with `CapTouch` unchanged, and the axes aren't
      swapped.
- [ ] PKEY short press shows up in the IRQ status while the IRQ pin is
      unwired.
- [ ] Motor is active high (Waveshare's code says so), and 200 ms is felt
      but not harsh.
- [ ] Battery capacity printed on the cell, so the charge current is set
      safely.
- [ ] Amp enable polarity on GPIO46.
- [ ] SD mounts 1-bit with CS/D3 held high.
- [ ] Free internal RAM after the bounce buffers, WiFi and BLE are up (watch
      for `[push] QSPI: no room`).

---

## 9. Files touched, at a glance

```
platformio.ini                         + [env:ws-amoled-206]
include/ws_amoled_206_user_setup.h     new   TFT_eSPI type-only setup, 408x500
include/co5300_qspi.h                  new   panel API (same shape as St77922)
src/co5300_qspi.cpp                    new   bus, init, window+offset, pixels, brightness, sleep
include/ws_amoled_206_board.h          new   WsAmoled: PMU, battery, PWR, motor
src/ws_amoled_206_board.cpp            new
include/qspi_display.h                 ~     QspiPanel = Co5300
src/qspi_display.cpp                   ~     file guard
include/frame_push.h                   ~     QSPI route on
src/frame_push.cpp                     ~     MAX_ROWS per board
src/main.cpp                           ~     ~20 hooks (Phase 1), ~55 flag changes (Phase 2)
src/sd_log.cpp, src/sound.cpp, include/sound.h, src/ui_settings.cpp,
src/status_light.cpp, src/clock.cpp    ~     board-list additions
Phase 2: settings.cpp, ui_power.*, detection.*, blackbox.cpp, ui_clear.cpp, ui_settings.cpp
```
