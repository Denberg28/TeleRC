# TeleRC Handheld — LAFVIN 4.0" 320×480 ESP32-32E (ST7796S)

Standalone handheld touchscreen Wi-Fi controller replacing an Android phone for **TeleRC** rovers (`bridge/TeleRCBridge` / ArduRover or standalone Wi-Fi motor rovers).

## Verified Hardware Target
- **Board:** LAFVIN / Hosyond / LCDWiki **E32R40T** 4.0" 320×480 ESP32-32E Display Module
- **MCU:** ESP32-WROOM-32E (240 MHz dual-core, 4 MB Flash, 2.4 GHz Wi-Fi)
- **LCD:** 4.0" 320×480 ST7796S (4-line HSPI, landscape `480×320`)
- **Touch:** XPT2046 resistive single-touch sharing HSPI bus
- **Power:** USB-C or onboard 3.7 V LiPo JST with charging circuit (`IO34` battery ADC)

### Pinout (`BoardConfig.h`, verified against LCDWiki E32R40T)
| Function | ESP32-32E GPIO | Notes |
| --- | --- | --- |
| LCD `CS` / `DC` / `BL` | `15` / `2` / `27` | `RST` tied to `EN`; `BL` active HIGH |
| Shared HSPI `SCK` / `MOSI` / `MISO` | `14` / `13` / `12` | Shared safely by ST7796S + XPT2046 via LovyanGFX |
| Touch `T_CS` / `T_IRQ` | `33` / `36` | Resistive XPT2046 |
| RGB LED `R` / `G` / `B` | `22` / `16` / `17` | Common-anode (`LOW = ON`) safety beacon |
| Physical `BOOT` Button | `0` | Dedicated hardware **E-STOP / DISARM** |
| Battery ADC | `34` | Input-only LiPo monitor |
| Optional Hardware Thumbstick | `35` (Steer) / `39` (Drive) | Built-in 2-pin JST expansion header (ADC1, Wi-Fi safe); set `ENABLE_HW_JOYSTICK 1` |

## Arduino IDE Setup (Zero Global Library Edits)
1. Install **ESP32 Arduino Core** (`esp32` by Espressif, v2.0.17 or v3.x).
2. Install **`LovyanGFX`** by lovyan03 via Library Manager (do **not** need to edit any global `TFT_eSPI/User_Setup.h`).
3. Board selection: **ESP32 Dev Module** (`4MB Flash`, Upload Speed `921600` or `460800`).
4. Open `bridge/TeleRCHandheld/TeleRCHandheld.ino` and flash via USB-C.

## Wi-Fi Configuration (No Passwords in Git)
Connect USB-C and open Serial Monitor at **115200 baud**:
```text
SET_WIFI TeleRC-Rover your_rover_ap_password
STATUS
CAL_TOUCH
```
Credentials are stored in ESP32 NVS (`Preferences`). Alternatively copy `TeleRCHandheldConfigLocal.h.example` to `TeleRCHandheldConfigLocal.h` (git-ignored) before compiling.

## Controls & Safety
- **`DRIVE` tab:** Single-finger 2D proportional gimbal (`X = CH1 Steer`, `Y = CH2 Drive`, 8% center deadband, instant return to `1500 µs` neutral on release), `SENS` (`35/55/75/100%`), `ARM`/`DISARM`, and `STOP`.
- **`PLAN` tab:** Requires **1-meter calibration first**, then unlocks a 2D relative 1 m grid plotter + 4-way 1 m D-pad (`FWD`/`LEFT`/`RIGHT`/`BACK`), `UNDO`/`CLEAR`, and `ARM`/`RUN`/`STOP`.
- **`CAL` tab:** Tune `Pulse ms`, `Dist cm`, `Drive %`, `Turn90 ms`, run `TEST 1m` / `TEST 90`, `SAVE 1m`, and run 4-corner `TOUCH CAL`.
- **RGB Safety Beacon:** Blue blink = Wi-Fi connecting · Cyan = ready/disarmed · Amber = transmitter Switch A (`CH7`) owns rover · Green = ARMED & active · Red blink = heartbeat lost or E-STOP.
- **Physical `BOOT` button (`GPIO 0`):** Immediate hardware E-STOP (cancels step plan, neutralizes CH1/CH2, disarms, releases override).

> **Bench-Test Safety:** Always verify steering/drive polarity, neutral settle, `STOP`, physical `BOOT` E-STOP, and transmitter Switch A (`CH7`) handover on **raised wheels first** before driving on the floor.
