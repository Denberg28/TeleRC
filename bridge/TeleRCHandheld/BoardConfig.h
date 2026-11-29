#pragma once

// Hardware — Verified LCDWiki E32R40T / LAFVIN / Hosyond 4.0" 320x480 ESP32-32E ST7796S + XPT2046 pinout.
// Reference: https://www.lcdwiki.com/4.0inch_ESP32-32E_Display
// Edit only if your board revision uses different GPIOs.

namespace board {

// Display ST7796S (HSPI, shared SPI bus with XPT2046 touch)
constexpr int TFT_CS = 15;
constexpr int TFT_DC = 2;
constexpr int TFT_RST = -1;   // Tied to ESP32 EN reset button on E32R40T
constexpr int TFT_SCLK = 14;
constexpr int TFT_MOSI = 13;
constexpr int TFT_MISO = 12;
constexpr int TFT_BL = 27;    // Active HIGH (PWM dimming supported)

// Resistive Touch XPT2046 (shared HSPI bus with ST7796S)
constexpr int TOUCH_CS = 33;
constexpr int TOUCH_IRQ = 36; // Active LOW input-only

// Common-anode RGB status LED (LOW = ON, HIGH = OFF)
constexpr int LED_R = 22;
constexpr int LED_G = 16;
constexpr int LED_B = 17;

// Physical BOOT button (active LOW) -> dedicated hardware E-STOP / DISARM
constexpr int BTN_ESTOP = 0;

// Onboard 3.7V LiPo battery voltage divider ADC (input-only ADC1)
constexpr int PIN_VBAT_ADC = 34;

// Optional external analog thumbstick on built-in 2-pin JST expansion header (both ADC1: safe with Wi-Fi!)
// Set ENABLE_HW_JOYSTICK = 1 if you wire a KY-023 / PS2 thumbstick X->IO35, Y->IO39 (+3.3V & GND).
#ifndef ENABLE_HW_JOYSTICK
#define ENABLE_HW_JOYSTICK 0
#endif
constexpr int PIN_JOY_STEER = 35;
constexpr int PIN_JOY_DRIVE = 39;

// Screen geometry in landscape orientation (rotation 1 or 3)
constexpr int SCREEN_W = 480;
constexpr int SCREEN_H = 320;
constexpr uint8_t DEFAULT_ROTATION = 1; // USB-C on left or right; change to 3 to flip 180 deg

// Default rover Wi-Fi AP endpoint (matches bridge/TeleRCBridge/TeleRCBridge.ino)
// Never commit personal Wi-Fi passwords in Git; put local credentials in TeleRCHandheldConfigLocal.h
// or configure over USB Serial (115200 baud) using: SET_WIFI <ssid> <password>
constexpr char DEFAULT_WIFI_SSID[] = "TeleRC-Rover";
constexpr char DEFAULT_WIFI_PASS[] = "";
constexpr char DEFAULT_ROVER_IP[] = "192.168.4.1";
constexpr uint16_t DEFAULT_UDP_PORT = 14550;
constexpr uint8_t DEFAULT_TARGET_SYS = 1;

} // namespace board

#if defined(__has_include)
#if __has_include("TeleRCHandheldConfigLocal.h")
#include "TeleRCHandheldConfigLocal.h"
#endif
#endif

#ifndef TELERC_HANDHELD_WIFI_SSID
#define TELERC_HANDHELD_WIFI_SSID board::DEFAULT_WIFI_SSID
#endif
#ifndef TELERC_HANDHELD_WIFI_PASS
#define TELERC_HANDHELD_WIFI_PASS board::DEFAULT_WIFI_PASS
#endif

#ifdef ARDUINO
#include <LovyanGFX.hpp>

// Display — Self-contained LovyanGFX configuration for E32R40T (zero global TFT_eSPI User_Setup.h edits!).
class TeleRcDisplay : public lgfx::LGFX_Device {
  lgfx::Panel_ST7796 _panel;
  lgfx::Bus_SPI _bus;
  lgfx::Light_PWM _light;
  lgfx::Touch_XPT2046 _touch;

 public:
  TeleRcDisplay() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = HSPI_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 40000000;
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk = board::TFT_SCLK;
      cfg.pin_mosi = board::TFT_MOSI;
      cfg.pin_miso = board::TFT_MISO;
      cfg.pin_dc = board::TFT_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = board::TFT_CS;
      cfg.pin_rst = board::TFT_RST;
      cfg.pin_busy = -1;
      cfg.panel_width = 320;
      cfg.panel_height = 480;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = true;
      cfg.invert = false;
      cfg.rgb_order = false; // Set true if red/blue channels appear swapped on your panel lot
      cfg.dlen_16bit = false;
      cfg.bus_shared = true; // Shared HSPI bus with XPT2046 touch!
      _panel.config(cfg);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl = board::TFT_BL;
      cfg.invert = false;
      cfg.freq = 12000;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    {
      auto cfg = _touch.config();
      cfg.x_min = 240;
      cfg.x_max = 3850;
      cfg.y_min = 260;
      cfg.y_max = 3850;
      cfg.pin_int = board::TOUCH_IRQ;
      cfg.bus_shared = true;
      cfg.offset_rotation = 0;
      cfg.spi_host = HSPI_HOST;
      cfg.freq = 2500000;
      cfg.pin_sclk = board::TFT_SCLK;
      cfg.pin_mosi = board::TFT_MOSI;
      cfg.pin_miso = board::TFT_MISO;
      cfg.pin_cs = board::TOUCH_CS;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    setPanel(&_panel);
  }
};
#endif
