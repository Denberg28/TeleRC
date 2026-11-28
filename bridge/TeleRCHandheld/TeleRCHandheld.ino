#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <cstring>

#include "BoardConfig.h"
#include "HandheldLogic.h"

// UI — TeleRC 4.0" Handheld Controller for LAFVIN / LCDWiki E32R40T (ESP32-32E, ST7796S, XPT2046).
// Speaks the exact TeleRC MAVLink v1 UDP protocol (192.168.4.1:14550, CH1 steer / CH2 drive, CH7 Switch A gate).

namespace {

// Theme palette (RGB565 dark navy matching TeleRC Go)
constexpr uint16_t COL_BG = 0x08A3;
constexpr uint16_t COL_CARD = 0x1146;
constexpr uint16_t COL_BORDER = 0x2A6B;
constexpr uint16_t COL_ACCENT = 0x1B9B;
constexpr uint16_t COL_CYAN = 0x4EBF;
constexpr uint16_t COL_GREEN = 0x1DA7;
constexpr uint16_t COL_AMBER = 0xDCA0;
constexpr uint16_t COL_RED = 0xB8E3;
constexpr uint16_t COL_TEXT = 0xFFFF;
constexpr uint16_t COL_MUTED = 0x9CF3;

constexpr char DISCOVERY_MSG[] = "TELERC_DISCOVER_V1";

struct Rect {
  int x, y, w, h;
  bool contains(int px, int py) const {
    return px >= x && px < x + w && py >= y && py < y + h;
  }
};

enum class Tab : uint8_t { DRIVE = 0, PLAN = 1, CAL = 2 };

// Layout constants (480x320 landscape)
constexpr Rect TAB_DRIVE = {246, 4, 72, 30};
constexpr Rect TAB_PLAN  = {324, 4, 72, 30};
constexpr Rect TAB_CAL   = {402, 4, 72, 30};

// DRIVE screen layout
constexpr Rect GIMBAL_BOX   = {10, 46, 248, 264};
constexpr Rect BTN_SENS     = {270, 126, 200, 42};
constexpr Rect BTN_ARM      = {270, 178, 200, 58};
constexpr Rect BTN_STOP     = {270, 246, 200, 64};

// PLAN screen layout
constexpr Rect GRID_BOX     = {10, 46, 248, 264};
constexpr Rect BTN_GATE_CAL = {284, 170, 172, 54};
constexpr Rect BTN_FWD      = {336, 48, 72, 42};
constexpr Rect BTN_LEFT     = {270, 94, 96, 42};
constexpr Rect BTN_RIGHT    = {374, 94, 96, 42};
constexpr Rect BTN_BACK     = {336, 140, 72, 42};
constexpr Rect BTN_UNDO     = {270, 192, 96, 38};
constexpr Rect BTN_CLEAR    = {374, 192, 96, 38};
constexpr Rect BTN_P_ARM    = {270, 242, 64, 62};
constexpr Rect BTN_P_RUN    = {338, 242, 64, 62};
constexpr Rect BTN_P_STOP   = {406, 242, 64, 62};

// CAL screen layout
constexpr Rect BTN_PULSE_M  = {148, 52, 40, 34};
constexpr Rect BTN_PULSE_P  = {264, 52, 40, 34};
constexpr Rect BTN_DIST_M   = {148, 92, 40, 34};
constexpr Rect BTN_DIST_P   = {264, 92, 40, 34};
constexpr Rect BTN_DRV_M    = {148, 132, 40, 34};
constexpr Rect BTN_DRV_P    = {264, 132, 40, 34};
constexpr Rect BTN_TURN_M   = {148, 172, 40, 34};
constexpr Rect BTN_TURN_P   = {264, 172, 40, 34};
constexpr Rect BTN_C_ARM    = {320, 52, 150, 36};
constexpr Rect BTN_C_TEST1  = {320, 94, 150, 36};
constexpr Rect BTN_C_TEST90 = {320, 136, 150, 36};
constexpr Rect BTN_C_STOP   = {320, 178, 150, 36};
constexpr Rect BTN_C_SAVE   = {12, 254, 154, 52};
constexpr Rect BTN_C_TOUCH  = {176, 254, 148, 52};
constexpr Rect BTN_C_WIFI   = {334, 254, 136, 52};

TeleRcDisplay tft;
Preferences prefs;
WiFiUDP udp;
IPAddress roverIp;

Tab currentTab = Tab::DRIVE;
handheld::RoverTelemetry telemetry;
handheld::HandheldGate gate;
handheld::StepCalibration stepCal;
handheld::StepPlanRunner stepRunner;

handheld::StepDir planSteps[handheld::StepPlanRunner::MAX_STEPS];
size_t planCount = 0;

// Editable draft calibration fields (CAL screen)
uint16_t draftPulseMs = 1500;
uint16_t draftDistCm = 100;
uint8_t draftDrivePct = 35;
uint16_t draftTurn90Ms = 800;

uint8_t driveSensitivity = 55;
uint8_t mavSeq = 0;

String wifiSsid = TELERC_HANDHELD_WIFI_SSID;
String wifiPass = TELERC_HANDHELD_WIFI_PASS;
uint32_t lastWifiAttemptMs = 0;
bool udpBound = false;

uint32_t lastRcTxMs = 0;
uint32_t lastHbTxMs = 0;
uint32_t lastReqTxMs = 0;
uint32_t lastUiMs = 0;
uint32_t lastTouchActionMs = 0;
bool wasTouching = false;
bool fullRedrawNeeded = true;

uint16_t lastSentSteer = handheld::PWM_NEUTRAL;
uint16_t lastSentDrive = handheld::PWM_NEUTRAL;
int lastKnobX = GIMBAL_BOX.x + GIMBAL_BOX.w / 2;
int lastKnobY = GIMBAL_BOX.y + GIMBAL_BOX.h / 2;
String serialLine;

float filteredVbat = 0.0f;

// -----------------------------------------------------------------------------
// Hardware helpers: RGB LED, Battery ADC, Physical BOOT E-STOP
// -----------------------------------------------------------------------------
void setRgbLed(bool r, bool g, bool b) {
  // E32R40T RGB LED is common-anode: LOW = ON, HIGH = OFF
  digitalWrite(board::LED_R, r ? LOW : HIGH);
  digitalWrite(board::LED_G, g ? LOW : HIGH);
  digitalWrite(board::LED_B, b ? LOW : HIGH);
}

void updateStatusLed(uint32_t nowMs) {
  const bool blink = ((nowMs / 350) % 2) == 0;
  if (gate.estopLatched) {
    setRgbLed(blink, false, false);
  } else if (!gate.wifiConnected) {
    setRgbLed(false, false, blink);
  } else if (!telemetry.heartbeatFresh(nowMs)) {
    setRgbLed(blink, false, false);
  } else if (telemetry.radioBlocked(nowMs)) {
    setRgbLed(true, true, false); // Amber = transmitter Switch A owns rover
  } else if (gate.canSendLiveAxes(telemetry, nowMs)) {
    setRgbLed(false, true, false); // Green = ARMED & active
  } else {
    setRgbLed(false, true, true); // Cyan = Connected & disarmed safe
  }
}

float readBatteryVolts() {
  // E32R40T battery divider on IO34 (~2:1 divider; calibrate multiplier on your multimeter if needed)
  const uint32_t mv = analogReadMilliVolts(board::PIN_VBAT_ADC);
  const float v = (static_cast<float>(mv) * 2.0f) / 1000.0f;
  if (filteredVbat < 0.5f) filteredVbat = v;
  else filteredVbat = filteredVbat * 0.92f + v * 0.08f;
  return filteredVbat;
}

// -----------------------------------------------------------------------------
// Persistence — NVS storage for Wi-Fi, 1m calibration, sensitivity & touch matrix
// -----------------------------------------------------------------------------
void loadSettings() {
  prefs.begin("telerc-hh", true);
  if (prefs.isKey("ssid")) wifiSsid = prefs.getString("ssid", wifiSsid);
  if (prefs.isKey("pass")) wifiPass = prefs.getString("pass", wifiPass);
  driveSensitivity = prefs.getUChar("sens", 55);
  stepCal.metersPerSecond = prefs.getFloat("spd", 0.65f);
  stepCal.drivePercent = prefs.getUChar("dpct", 35);
  stepCal.steerPercent = prefs.getUChar("spct", 45);
  stepCal.turn90Ms = prefs.getUShort("t90", 800);
  stepCal.pauseMs = prefs.getUShort("pause", 300);
  stepCal.testPulseMs = prefs.getUShort("pulse", 1500);
  stepCal.calibrated = prefs.getBool("cal", false);

  uint16_t calData[8];
  if (prefs.getBytesLength("tcal") == sizeof(calData)) {
    prefs.getBytes("tcal", calData, sizeof(calData));
    tft.setTouchCalibrate(calData);
  }
  prefs.end();

  draftPulseMs = stepCal.testPulseMs;
  draftDrivePct = stepCal.safeDrivePct();
  draftTurn90Ms = stepCal.safeTurn90Ms();
  draftDistCm = stepCal.calibrated
                    ? static_cast<uint16_t>(lroundf(stepCal.safeSpeedMps() * (draftPulseMs / 10.0f)))
                    : 100;
}

void saveCalibrationToNvs() {
  prefs.begin("telerc-hh", false);
  prefs.putFloat("spd", stepCal.safeSpeedMps());
  prefs.putUChar("dpct", stepCal.safeDrivePct());
  prefs.putUChar("spct", stepCal.safeSteerPct());
  prefs.putUShort("t90", stepCal.safeTurn90Ms());
  prefs.putUShort("pause", stepCal.safePauseMs());
  prefs.putUShort("pulse", stepCal.testPulseMs);
  prefs.putBool("cal", stepCal.calibrated);
  prefs.end();
}

void saveWifiToNvs(const String& ssid, const String& pass) {
  wifiSsid = ssid;
  wifiPass = pass;
  prefs.begin("telerc-hh", false);
  prefs.putString("ssid", wifiSsid);
  prefs.putString("pass", wifiPass);
  prefs.end();
}

// -----------------------------------------------------------------------------
// Transport — Wi-Fi STA to TeleRC-Rover AP + MAVLink UDP
// -----------------------------------------------------------------------------
void sendUdpRaw(const uint8_t* data, size_t len) {
  if (!gate.wifiConnected || !udpBound) return;
  if (udp.beginPacket(roverIp, board::DEFAULT_UDP_PORT)) {
    udp.write(data, len);
    udp.endPacket();
  }
}

void sendNeutralAndDisarm(bool sendRelease) {
  uint8_t pkt[41];
  const uint8_t sys = telemetry.targetSystem ? telemetry.targetSystem : board::DEFAULT_TARGET_SYS;
  size_t n = handheld::buildRcOverride(mavSeq++, sys, handheld::PWM_NEUTRAL, handheld::PWM_NEUTRAL, pkt);
  sendUdpRaw(pkt, n);
  n = handheld::buildArmDisarm(mavSeq++, sys, false, pkt);
  sendUdpRaw(pkt, n);
  if (sendRelease) {
    n = handheld::buildRcRelease(mavSeq++, sys, pkt);
    sendUdpRaw(pkt, n);
  }
  lastSentSteer = handheld::PWM_NEUTRAL;
  lastSentDrive = handheld::PWM_NEUTRAL;
}

void emergencyStop(uint32_t nowMs) {
  stepRunner.cancel();
  gate.triggerEstop(nowMs);
  sendNeutralAndDisarm(true);
  fullRedrawNeeded = true;
}

void startWifiConnect(uint32_t nowMs) {
  lastWifiAttemptMs = nowMs;
  if (wifiSsid.isEmpty()) return;
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false); // Low-latency UDP control
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
}

void pollNetwork(uint32_t nowMs) {
  const bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected != gate.wifiConnected) {
    gate.wifiConnected = connected;
    if (connected) {
      if (!udpBound) udpBound = udp.begin(board::DEFAULT_UDP_PORT);
      sendUdpRaw(reinterpret_cast<const uint8_t*>(DISCOVERY_MSG), strlen(DISCOVERY_MSG));
    } else {
      stepRunner.cancel();
      gate.reset();
      telemetry.reset();
    }
    fullRedrawNeeded = true;
  }
  if (!connected && (nowMs - lastWifiAttemptMs) >= 5000) {
    startWifiConnect(nowMs);
  }
  if (!connected || !udpBound) return;

  // Drain incoming MAVLink datagrams
  uint8_t rxBuf[320];
  for (int i = 0; i < 6; ++i) {
    const int pktLen = udp.parsePacket();
    if (pktLen <= 0) break;
    const int readLen = udp.read(rxBuf, std::min<int>(pktLen, sizeof(rxBuf)));
    if (readLen > 0) {
      telemetry.observeDatagram(rxBuf, static_cast<size_t>(readLen), nowMs);
    }
  }

  // 1 Hz GCS heartbeat + discovery keepalive
  if ((nowMs - lastHbTxMs) >= handheld::HB_PERIOD_MS) {
    lastHbTxMs = nowMs;
    uint8_t hb[17];
    const size_t n = handheld::buildHeartbeat(mavSeq++, hb);
    sendUdpRaw(hb, n);
    if (!telemetry.heartbeatFresh(nowMs)) {
      sendUdpRaw(reinterpret_cast<const uint8_t*>(DISCOVERY_MSG), strlen(DISCOVERY_MSG));
    }
  }

  // Request RC_CHANNELS (msg 65) at 5 Hz so CH7 Switch A telemetry stays fresh
  if (telemetry.heartbeatFresh(nowMs) && (nowMs - lastReqTxMs) >= handheld::RC_REQ_PERIOD_MS) {
    lastReqTxMs = nowMs;
    uint8_t req[41];
    const uint8_t sys = telemetry.targetSystem ? telemetry.targetSystem : board::DEFAULT_TARGET_SYS;
    const size_t n = handheld::buildRequestRcChannels(mavSeq++, sys, req);
    sendUdpRaw(req, n);
  }
}

void toggleArmAction(uint32_t nowMs) {
  const uint8_t sys = telemetry.targetSystem ? telemetry.targetSystem : board::DEFAULT_TARGET_SYS;
  uint8_t pkt[41];
  if (telemetry.armed || gate.armPending || stepRunner.active) {
    stepRunner.cancel();
    gate.reset();
    sendNeutralAndDisarm(false);
  } else if (gate.beginArm(telemetry, nowMs)) {
    const size_t n = handheld::buildArmDisarm(mavSeq++, sys, true, pkt);
    sendUdpRaw(pkt, n);
  }
  fullRedrawNeeded = true;
}

// -----------------------------------------------------------------------------
// Display rendering — Clean TeleRC dark navy UI with minimal partial redraws
// -----------------------------------------------------------------------------
void drawButton(const Rect& r, const char* label, uint16_t fill, uint16_t border, uint16_t textCol, uint8_t textSize = 2) {
  tft.fillRoundRect(r.x, r.y, r.w, r.h, 8, fill);
  tft.drawRoundRect(r.x, r.y, r.w, r.h, 8, border);
  tft.setTextColor(textCol, fill);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(textSize);
  tft.drawString(label, r.x + r.w / 2, r.y + r.h / 2);
}

void drawHeader(uint32_t nowMs) {
  tft.fillRect(0, 0, board::SCREEN_W, 38, COL_CARD);
  tft.drawFastHLine(0, 38, board::SCREEN_W, COL_BORDER);

  const char* stateLabel = "NO WIFI";
  uint16_t stateCol = COL_MUTED;
  if (gate.estopLatched) {
    stateLabel = "E-STOP";
    stateCol = COL_RED;
  } else if (!gate.wifiConnected) {
    stateLabel = "NO WIFI";
    stateCol = COL_MUTED;
  } else if (!telemetry.heartbeatFresh(nowMs)) {
    stateLabel = "WAIT HB";
    stateCol = COL_AMBER;
  } else if (telemetry.radioBlocked(nowMs)) {
    stateLabel = "RADIO CH7";
    stateCol = COL_AMBER;
  } else if (gate.armPending) {
    stateLabel = "ARMING...";
    stateCol = COL_CYAN;
  } else if (gate.canSendLiveAxes(telemetry, nowMs)) {
    stateLabel = "ARMED";
    stateCol = COL_GREEN;
  } else {
    stateLabel = "READY";
    stateCol = COL_CYAN;
  }

  tft.fillRoundRect(8, 6, 114, 26, 6, stateCol);
  tft.setTextColor(COL_BG, stateCol);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  tft.drawString(stateLabel, 65, 19);

  char batBuf[24];
  snprintf(batBuf, sizeof(batBuf), "%.1fV", readBatteryVolts());
  tft.setTextColor(COL_MUTED, COL_CARD);
  tft.setTextDatum(ML_DATUM);
  tft.setTextSize(2);
  tft.drawString(batBuf, 132, 19);

  drawButton(TAB_DRIVE, "DRIVE", currentTab == Tab::DRIVE ? COL_ACCENT : COL_BG, COL_BORDER, COL_TEXT, 1);
  drawButton(TAB_PLAN, "PLAN", currentTab == Tab::PLAN ? COL_ACCENT : COL_BG, COL_BORDER, COL_TEXT, 1);
  drawButton(TAB_CAL, "CAL", currentTab == Tab::CAL ? COL_ACCENT : COL_BG, COL_BORDER, COL_TEXT, 1);
}

void drawGimbalPad(uint16_t steerUs, uint16_t driveUs) {
  const int cx = GIMBAL_BOX.x + GIMBAL_BOX.w / 2;
  const int cy = GIMBAL_BOX.y + GIMBAL_BOX.h / 2;
  tft.fillRoundRect(GIMBAL_BOX.x, GIMBAL_BOX.y, GIMBAL_BOX.w, GIMBAL_BOX.h, 12, COL_CARD);
  tft.drawRoundRect(GIMBAL_BOX.x, GIMBAL_BOX.y, GIMBAL_BOX.w, GIMBAL_BOX.h, 12, COL_BORDER);
  tft.drawFastHLine(GIMBAL_BOX.x + 14, cy, GIMBAL_BOX.w - 28, COL_BORDER);
  tft.drawFastVLine(cx, GIMBAL_BOX.y + 14, GIMBAL_BOX.h - 28, COL_BORDER);
  tft.drawCircle(cx, cy, 24, COL_BORDER);
  tft.drawCircle(cx, cy, 88, COL_BORDER);

  const float nx = static_cast<float>(static_cast<int>(steerUs) - 1500) / 400.0f;
  const float ny = static_cast<float>(static_cast<int>(driveUs) - 1500) / 400.0f;
  const int kx = cx + static_cast<int>(nx * 96.0f);
  const int ky = cy - static_cast<int>(ny * 96.0f);
  lastKnobX = kx;
  lastKnobY = ky;

  tft.drawLine(cx, cy, kx, ky, COL_CYAN);
  tft.fillCircle(kx, ky, 18, (steerUs == 1500 && driveUs == 1500) ? COL_ACCENT : COL_GREEN);
  tft.drawCircle(kx, ky, 18, COL_TEXT);

  tft.setTextColor(COL_MUTED, COL_CARD);
  tft.setTextDatum(TC_DATUM);
  tft.setTextSize(1);
  tft.drawString("FWD", cx, GIMBAL_BOX.y + 6);
  tft.setTextDatum(BC_DATUM);
  tft.drawString("REV", cx, GIMBAL_BOX.y + GIMBAL_BOX.h - 6);
}

void drawDriveScreen(uint32_t nowMs) {
  if (fullRedrawNeeded) {
    tft.fillRect(0, 39, board::SCREEN_W, board::SCREEN_H - 39, COL_BG);
    drawGimbalPad(lastSentSteer, lastSentDrive);
  }

  // Right telemetry card
  tft.fillRoundRect(270, 46, 200, 72, 10, COL_CARD);
  tft.drawRoundRect(270, 46, 200, 72, 10, COL_BORDER);
  tft.setTextColor(COL_TEXT, COL_CARD);
  tft.setTextDatum(ML_DATUM);
  tft.setTextSize(2);
  char line[32];
  snprintf(line, sizeof(line), "STR %u", lastSentSteer);
  tft.drawString(line, 282, 64);
  snprintf(line, sizeof(line), "DRV %u", lastSentDrive);
  tft.drawString(line, 282, 86);
  tft.setTextColor(COL_MUTED, COL_CARD);
  tft.setTextSize(1);
  if (gate.wifiConnected) {
    snprintf(line, sizeof(line), "WiFi %d dBm  CH7:%s", WiFi.RSSI(),
             telemetry.radioBlocked(nowMs) ? "RADIO" : (telemetry.switchPermitsHandheld(nowMs) ? "OK" : "--"));
  } else {
    snprintf(line, sizeof(line), "SSID: %s", wifiSsid.c_str());
  }
  tft.drawString(line, 282, 108);

  snprintf(line, sizeof(line), "SENS %u%%", driveSensitivity);
  drawButton(BTN_SENS, line, COL_CARD, COL_BORDER, COL_CYAN, 2);

  const bool armed = telemetry.armed;
  const uint16_t armCol = armed ? COL_AMBER : (gate.canArm(telemetry, nowMs) ? COL_GREEN : COL_CARD);
  drawButton(BTN_ARM, armed ? "DISARM" : (gate.armPending ? "CANCEL" : "ARM"), armCol, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_STOP, "STOP", COL_RED, COL_TEXT, COL_TEXT, 3);
}

void drawPlanGrid() {
  tft.fillRoundRect(GRID_BOX.x, GRID_BOX.y, GRID_BOX.w, GRID_BOX.h, 12, COL_CARD);
  tft.drawRoundRect(GRID_BOX.x, GRID_BOX.y, GRID_BOX.w, GRID_BOX.h, 12, COL_BORDER);

  // Compute integer grid bounding box for planned 1m steps
  int xs[handheld::StepPlanRunner::MAX_STEPS + 1];
  int ys[handheld::StepPlanRunner::MAX_STEPS + 1];
  xs[0] = 0;
  ys[0] = 0;
  int minX = -2, maxX = 2, minY = -2, maxY = 2;
  for (size_t i = 0; i < planCount; ++i) {
    int dx = 0, dy = 0;
    if (planSteps[i] == handheld::StepDir::FWD) dy = 1;
    else if (planSteps[i] == handheld::StepDir::BACK) dy = -1;
    else if (planSteps[i] == handheld::StepDir::RIGHT) dx = 1;
    else dx = -1;
    xs[i + 1] = xs[i] + dx;
    ys[i + 1] = ys[i] + dy;
    minX = std::min(minX, xs[i + 1] - 1);
    maxX = std::max(maxX, xs[i + 1] + 1);
    minY = std::min(minY, ys[i + 1] - 1);
    maxY = std::max(maxY, ys[i + 1] + 1);
  }
  const int span = std::max(maxX - minX, maxY - minY);
  const float cell = static_cast<float>(GRID_BOX.w - 36) / static_cast<float>(std::max(span, 4));
  const int ox = GRID_BOX.x + 18 + static_cast<int>((-minX) * cell);
  const int oy = GRID_BOX.y + GRID_BOX.h - 26 - static_cast<int>((-minY) * cell);

  // Draw subtle 1m grid lines
  for (int gx = minX; gx <= maxX; ++gx) {
    const int px = ox + static_cast<int>(gx * cell);
    if (px > GRID_BOX.x + 4 && px < GRID_BOX.x + GRID_BOX.w - 4) {
      tft.drawFastVLine(px, GRID_BOX.y + 8, GRID_BOX.h - 32, 0x19E7);
    }
  }
  for (int gy = minY; gy <= maxY; ++gy) {
    const int py = oy - static_cast<int>(gy * cell);
    if (py > GRID_BOX.y + 8 && py < GRID_BOX.y + GRID_BOX.h - 24) {
      tft.drawFastHLine(GRID_BOX.x + 8, py, GRID_BOX.w - 16, 0x19E7);
    }
  }

  // Draw planned segments
  for (size_t i = 0; i < planCount; ++i) {
    const int x0 = ox + static_cast<int>(xs[i] * cell);
    const int y0 = oy - static_cast<int>(ys[i] * cell);
    const int x1 = ox + static_cast<int>(xs[i + 1] * cell);
    const int y1 = oy - static_cast<int>(ys[i + 1] * cell);
    const bool isActiveSeg = stepRunner.active && (stepRunner.currentStep == static_cast<uint8_t>(i + 1));
    const uint16_t col = isActiveSeg ? COL_GREEN : COL_AMBER;
    tft.drawLine(x0, y0, x1, y1, col);
    tft.fillCircle(x1, y1, 4, col);
  }

  // Origin marker S
  tft.fillCircle(ox, oy, 6, COL_CYAN);
  tft.setTextColor(COL_BG, COL_CYAN);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(1);
  tft.drawString("S", ox, oy);

  // Footer info
  char info[40];
  if (stepRunner.active) {
    snprintf(info, sizeof(info), "RUN %u/%u  (1m=%ums)", stepRunner.currentStep, stepRunner.totalSteps, stepCal.oneMeterMs());
  } else {
    snprintf(info, sizeof(info), "%u steps (%um)  1m=%ums", static_cast<unsigned>(planCount),
             static_cast<unsigned>(planCount), stepCal.oneMeterMs());
  }
  tft.setTextColor(COL_TEXT, COL_CARD);
  tft.setTextDatum(BC_DATUM);
  tft.setTextSize(1);
  tft.drawString(info, GRID_BOX.x + GRID_BOX.w / 2, GRID_BOX.y + GRID_BOX.h - 6);
}

void drawPlanScreen(uint32_t nowMs) {
  if (fullRedrawNeeded) {
    tft.fillRect(0, 39, board::SCREEN_W, board::SCREEN_H - 39, COL_BG);
  }
  drawPlanGrid();

  if (!stepCal.calibrated) {
    tft.fillRoundRect(270, 48, 200, 260, 12, COL_CARD);
    tft.drawRoundRect(270, 48, 200, 260, 12, COL_BORDER);
    tft.setTextColor(COL_CYAN, COL_CARD);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.drawString("1. Calibrate 1m", 370, 96);
    tft.setTextColor(COL_MUTED, COL_CARD);
    tft.setTextSize(1);
    tft.drawString("Run a forward pulse,", 370, 124);
    tft.drawString("measure distance, and", 370, 140);
    tft.drawString("save to unlock 1m steps.", 370, 156);
    drawButton(BTN_GATE_CAL, "CALIBRATE 1m", COL_ACCENT, COL_TEXT, COL_TEXT, 2);
    return;
  }

  drawButton(BTN_FWD, "FWD", COL_ACCENT, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_LEFT, "LEFT", COL_ACCENT, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_RIGHT, "RIGHT", COL_ACCENT, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_BACK, "BACK", COL_ACCENT, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_UNDO, "UNDO", COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_CLEAR, "CLEAR", COL_CARD, COL_BORDER, COL_TEXT, 2);

  const bool armed = telemetry.armed;
  const bool canRun = gate.canSendLiveAxes(telemetry, nowMs) && planCount > 0 && !stepRunner.active;
  drawButton(BTN_P_ARM, armed ? "DIS" : "ARM", armed ? COL_AMBER : COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_P_RUN, "RUN", canRun ? COL_GREEN : COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_P_STOP, "STOP", COL_RED, COL_TEXT, COL_TEXT, 2);
}

void drawCalScreen(uint32_t nowMs) {
  if (fullRedrawNeeded) {
    tft.fillRect(0, 39, board::SCREEN_W, board::SCREEN_H - 39, COL_BG);
  }
  auto drawRow = [](int y, const char* name, int val, const char* unit, const Rect& m, const Rect& p) {
    tft.fillRoundRect(10, y, 300, 34, 6, COL_CARD);
    tft.setTextColor(COL_TEXT, COL_CARD);
    tft.setTextDatum(ML_DATUM);
    tft.setTextSize(2);
    tft.drawString(name, 18, y + 17);
    drawButton(m, "-", COL_BG, COL_BORDER, COL_TEXT, 2);
    char buf[20];
    snprintf(buf, sizeof(buf), "%d%s", val, unit);
    tft.setTextColor(COL_CYAN, COL_CARD);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.drawString(buf, 226, y + 17);
    drawButton(p, "+", COL_BG, COL_BORDER, COL_TEXT, 2);
  };

  drawRow(52, "Pulse", draftPulseMs, "ms", BTN_PULSE_M, BTN_PULSE_P);
  drawRow(92, "Dist", draftDistCm, "cm", BTN_DIST_M, BTN_DIST_P);
  drawRow(132, "Drive", draftDrivePct, "%", BTN_DRV_M, BTN_DRV_P);
  drawRow(172, "Turn90", draftTurn90Ms, "ms", BTN_TURN_M, BTN_TURN_P);

  // Preview calculation bar
  handheld::StepCalibration preview;
  const bool ok = handheld::StepCalibration::fromMeasuredPulse(
      draftPulseMs, draftDistCm, draftDrivePct, stepCal.safeSteerPct(), draftTurn90Ms, stepCal.safePauseMs(), preview);
  tft.fillRoundRect(10, 214, 460, 30, 6, COL_CARD);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  if (ok) {
    char pbuf[56];
    snprintf(pbuf, sizeof(pbuf), "1.0m = %u ms  (%.2f m/s)", preview.oneMeterMs(), preview.safeSpeedMps());
    tft.setTextColor(COL_GREEN, COL_CARD);
    tft.drawString(pbuf, 240, 229);
  } else {
    tft.setTextColor(COL_RED, COL_CARD);
    tft.drawString("Check Pulse/Dist range", 240, 229);
  }

  const bool live = gate.canSendLiveAxes(telemetry, nowMs) && !stepRunner.active;
  drawButton(BTN_C_ARM, telemetry.armed ? "DISARM" : "ARM", telemetry.armed ? COL_AMBER : COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_C_TEST1, "TEST 1m", live ? COL_ACCENT : COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_C_TEST90, "TEST 90", live ? COL_ACCENT : COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_C_STOP, "STOP", COL_RED, COL_TEXT, COL_TEXT, 2);

  drawButton(BTN_C_SAVE, "SAVE 1m", ok ? COL_GREEN : COL_CARD, COL_TEXT, COL_TEXT, 2);
  drawButton(BTN_C_TOUCH, "TOUCH CAL", COL_CARD, COL_BORDER, COL_TEXT, 2);
  drawButton(BTN_C_WIFI, "WIFI RECON", COL_CARD, COL_BORDER, COL_TEXT, 1);
}

void runTouchCalibration() {
  stepRunner.cancel();
  sendNeutralAndDisarm(false);
  tft.fillScreen(COL_BG);
  tft.setTextColor(COL_TEXT, COL_BG);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  tft.drawString("Tap the 4 corners to calibrate", board::SCREEN_W / 2, board::SCREEN_H / 2);
  uint16_t calData[8];
  tft.calibrateTouch(calData, COL_CYAN, COL_BG, 18);
  prefs.begin("telerc-hh", false);
  prefs.putBytes("tcal", calData, sizeof(calData));
  prefs.end();
  fullRedrawNeeded = true;
}

void switchTab(Tab next) {
  if (currentTab == next) return;
  stepRunner.cancel();
  lastSentSteer = handheld::PWM_NEUTRAL;
  lastSentDrive = handheld::PWM_NEUTRAL;
  currentTab = next;
  fullRedrawNeeded = true;
}

void handleTap(int tx, int ty, uint32_t nowMs) {
  if ((nowMs - lastTouchActionMs) < 180) return;

  if (TAB_DRIVE.contains(tx, ty)) { switchTab(Tab::DRIVE); lastTouchActionMs = nowMs; return; }
  if (TAB_PLAN.contains(tx, ty))  { switchTab(Tab::PLAN);  lastTouchActionMs = nowMs; return; }
  if (TAB_CAL.contains(tx, ty))   { switchTab(Tab::CAL);   lastTouchActionMs = nowMs; return; }

  if (currentTab == Tab::DRIVE) {
    if (BTN_STOP.contains(tx, ty)) {
      emergencyStop(nowMs);
      lastTouchActionMs = nowMs;
    } else if (BTN_ARM.contains(tx, ty)) {
      toggleArmAction(nowMs);
      lastTouchActionMs = nowMs;
    } else if (BTN_SENS.contains(tx, ty)) {
      driveSensitivity = (driveSensitivity == 35) ? 55 : (driveSensitivity == 55) ? 75 : (driveSensitivity == 75) ? 100 : 35;
      prefs.begin("telerc-hh", false);
      prefs.putUChar("sens", driveSensitivity);
      prefs.end();
      fullRedrawNeeded = true;
      lastTouchActionMs = nowMs;
    }
    return;
  }

  if (currentTab == Tab::PLAN) {
    if (!stepCal.calibrated) {
      if (BTN_GATE_CAL.contains(tx, ty)) { switchTab(Tab::CAL); lastTouchActionMs = nowMs; }
      return;
    }
    if (BTN_P_STOP.contains(tx, ty)) { emergencyStop(nowMs); lastTouchActionMs = nowMs; return; }
    if (BTN_P_ARM.contains(tx, ty))  { toggleArmAction(nowMs); lastTouchActionMs = nowMs; return; }
    if (BTN_P_RUN.contains(tx, ty)) {
      if (gate.canSendLiveAxes(telemetry, nowMs) && planCount > 0 && !stepRunner.active) {
        stepRunner.beginPlan(planSteps, planCount, stepCal, nowMs);
        fullRedrawNeeded = true;
      }
      lastTouchActionMs = nowMs;
      return;
    }
    if (stepRunner.active) return;
    auto pushStep = [&](handheld::StepDir d) {
      if (planCount < handheld::StepPlanRunner::MAX_STEPS) {
        planSteps[planCount++] = d;
        fullRedrawNeeded = true;
      }
      lastTouchActionMs = nowMs;
    };
    if (BTN_FWD.contains(tx, ty))        pushStep(handheld::StepDir::FWD);
    else if (BTN_LEFT.contains(tx, ty))  pushStep(handheld::StepDir::LEFT);
    else if (BTN_RIGHT.contains(tx, ty)) pushStep(handheld::StepDir::RIGHT);
    else if (BTN_BACK.contains(tx, ty))  pushStep(handheld::StepDir::BACK);
    else if (BTN_UNDO.contains(tx, ty)) {
      if (planCount > 0) --planCount;
      fullRedrawNeeded = true;
      lastTouchActionMs = nowMs;
    } else if (BTN_CLEAR.contains(tx, ty)) {
      planCount = 0;
      fullRedrawNeeded = true;
      lastTouchActionMs = nowMs;
    }
    return;
  }

  if (currentTab == Tab::CAL) {
    if (BTN_C_STOP.contains(tx, ty)) { emergencyStop(nowMs); lastTouchActionMs = nowMs; return; }
    if (BTN_C_ARM.contains(tx, ty))  { toggleArmAction(nowMs); lastTouchActionMs = nowMs; return; }
    if (BTN_PULSE_M.contains(tx, ty)) { draftPulseMs = std::max<uint16_t>(300, draftPulseMs - 100); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_PULSE_P.contains(tx, ty)) { draftPulseMs = std::min<uint16_t>(5000, draftPulseMs + 100); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_DIST_M.contains(tx, ty))  { draftDistCm = std::max<uint16_t>(10, draftDistCm - 5); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_DIST_P.contains(tx, ty))  { draftDistCm = std::min<uint16_t>(500, draftDistCm + 5); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_DRV_M.contains(tx, ty))   { draftDrivePct = std::max<uint8_t>(25, draftDrivePct - 5); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_DRV_P.contains(tx, ty))   { draftDrivePct = std::min<uint8_t>(70, draftDrivePct + 5); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_TURN_M.contains(tx, ty))  { draftTurn90Ms = std::max<uint16_t>(200, draftTurn90Ms - 50); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_TURN_P.contains(tx, ty))  { draftTurn90Ms = std::min<uint16_t>(3000, draftTurn90Ms + 50); fullRedrawNeeded = true; lastTouchActionMs = nowMs; }
    else if (BTN_C_TEST1.contains(tx, ty)) {
      if (gate.canSendLiveAxes(telemetry, nowMs) && !stepRunner.active) {
        handheld::StepCalibration tmp = stepCal;
        tmp.drivePercent = draftDrivePct;
        stepRunner.beginCalibrationPulse(false, draftPulseMs, tmp, nowMs);
        fullRedrawNeeded = true;
      }
      lastTouchActionMs = nowMs;
    } else if (BTN_C_TEST90.contains(tx, ty)) {
      if (gate.canSendLiveAxes(telemetry, nowMs) && !stepRunner.active) {
        handheld::StepCalibration tmp = stepCal;
        tmp.turn90Ms = draftTurn90Ms;
        stepRunner.beginCalibrationPulse(true, draftTurn90Ms, tmp, nowMs);
        fullRedrawNeeded = true;
      }
      lastTouchActionMs = nowMs;
    } else if (BTN_C_SAVE.contains(tx, ty)) {
      handheld::StepCalibration next;
      if (handheld::StepCalibration::fromMeasuredPulse(
              draftPulseMs, draftDistCm, draftDrivePct, stepCal.safeSteerPct(), draftTurn90Ms, stepCal.safePauseMs(), next)) {
        stepCal = next;
        saveCalibrationToNvs();
        switchTab(Tab::PLAN);
      }
      lastTouchActionMs = nowMs;
    } else if (BTN_C_TOUCH.contains(tx, ty)) {
      runTouchCalibration();
      lastTouchActionMs = nowMs;
    } else if (BTN_C_WIFI.contains(tx, ty)) {
      WiFi.disconnect();
      startWifiConnect(nowMs);
      fullRedrawNeeded = true;
      lastTouchActionMs = nowMs;
    }
  }
}

void pollSerialConsole(uint32_t nowMs) {
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r') continue;
    if (c != '\n') {
      if (serialLine.length() < 120) serialLine += c;
      continue;
    }
    serialLine.trim();
    if (serialLine.startsWith("SET_WIFI ")) {
      String rest = serialLine.substring(9);
      rest.trim();
      const int sp = rest.indexOf(' ');
      String ssid = (sp > 0) ? rest.substring(0, sp) : rest;
      String pass = (sp > 0) ? rest.substring(sp + 1) : String("");
      pass.trim();
      if (ssid.length() >= 1 && ssid.length() <= 32) {
        saveWifiToNvs(ssid, pass);
        Serial.printf("Saved Wi-Fi SSID '%s'. Reconnecting...\n", ssid.c_str());
        WiFi.disconnect();
        startWifiConnect(nowMs);
      } else {
        Serial.println("Usage: SET_WIFI <ssid> [password]");
      }
    } else if (serialLine == "CAL_TOUCH") {
      runTouchCalibration();
    } else if (serialLine == "STATUS") {
      Serial.printf("WiFi=%d IP=%s RSSI=%d HB=%d Armed=%d CH7=%d Cal=%d(1m=%ums) Bat=%.2fV\n",
                    gate.wifiConnected, WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                    telemetry.heartbeatFresh(nowMs), telemetry.armed, telemetry.switchPermitsHandheld(nowMs),
                    stepCal.calibrated, stepCal.oneMeterMs(), readBatteryVolts());
    } else if (serialLine.length() > 0) {
      Serial.println("Commands: SET_WIFI <ssid> [password] | CAL_TOUCH | STATUS");
    }
    serialLine = "";
  }
}

#if ENABLE_HW_JOYSTICK
handheld::AxisOutput readHardwareJoystick() {
  const float nx = (static_cast<float>(analogRead(board::PIN_JOY_STEER)) - 2048.0f) / 1850.0f;
  const float ny = (2048.0f - static_cast<float>(analogRead(board::PIN_JOY_DRIVE))) / 1850.0f;
  return {handheld::mapNormalizedAxis(nx, driveSensitivity),
          handheld::mapNormalizedAxis(ny, driveSensitivity)};
}
#endif

} // namespace

void setup() {
  Serial.begin(115200);
  pinMode(board::LED_R, OUTPUT);
  pinMode(board::LED_G, OUTPUT);
  pinMode(board::LED_B, OUTPUT);
  setRgbLed(false, false, true);

  pinMode(board::BTN_ESTOP, INPUT_PULLUP);
  analogReadResolution(12);

  roverIp.fromString(board::DEFAULT_ROVER_IP);
  telemetry.targetSystem = board::DEFAULT_TARGET_SYS;

  tft.init();
  tft.setRotation(board::DEFAULT_ROTATION);
  tft.setBrightness(220);
  tft.fillScreen(COL_BG);

  loadSettings();
  startWifiConnect(millis());
  Serial.println("TeleRC 4.0\" Handheld ready. Type HELP for Wi-Fi/Touch serial commands.");
}

void loop() {
  const uint32_t nowMs = millis();

  // 1. Dedicated physical BOOT button E-STOP (highest priority)
  if (digitalRead(board::BTN_ESTOP) == LOW) {
    emergencyStop(nowMs);
  }

  // 2. Network telemetry + serial config
  pollNetwork(nowMs);
  pollSerialConsole(nowMs);

  // 3. Touch input (single-touch XPT2046)
  int32_t tx = 0, ty = 0;
  const bool touched = tft.getTouch(&tx, &ty);
  handheld::AxisOutput rawAxes = {handheld::PWM_NEUTRAL, handheld::PWM_NEUTRAL};

  if (touched) {
    if (currentTab == Tab::DRIVE && GIMBAL_BOX.contains(tx, ty)) {
      rawAxes = handheld::mapGimbalToPwm(true, tx, ty, GIMBAL_BOX.x, GIMBAL_BOX.y,
                                         GIMBAL_BOX.w, GIMBAL_BOX.h, driveSensitivity, driveSensitivity);
    } else if (!wasTouching) {
      handleTap(tx, ty, nowMs);
    }
  }
#if ENABLE_HW_JOYSTICK
  else if (currentTab == Tab::DRIVE) {
    rawAxes = readHardwareJoystick();
  }
#endif
  wasTouching = touched;

  // 4. Safety gate + 50 Hz MAVLink RC loop
  gate.update(telemetry, rawAxes.steer, rawAxes.drive, nowMs);
  if (!gate.canSendLiveAxes(telemetry, nowMs)) {
    if (stepRunner.active) stepRunner.cancel();
  }

  if ((nowMs - lastRcTxMs) >= handheld::RC_PERIOD_MS) {
    lastRcTxMs = nowMs;
    if (gate.canSendLiveAxes(telemetry, nowMs)) {
      const handheld::AxisOutput cmd = stepRunner.active ? stepRunner.poll(nowMs) : rawAxes;
      uint8_t rcPkt[26];
      const uint8_t sys = telemetry.targetSystem ? telemetry.targetSystem : board::DEFAULT_TARGET_SYS;
      const size_t n = handheld::buildRcOverride(mavSeq++, sys, cmd.steer, cmd.drive, rcPkt);
      sendUdpRaw(rcPkt, n);
      lastSentSteer = cmd.steer;
      lastSentDrive = cmd.drive;
    } else {
      lastSentSteer = handheld::PWM_NEUTRAL;
      lastSentDrive = handheld::PWM_NEUTRAL;
    }
  }

  // 5. RGB beacon + throttled UI redraw (never blocks 50 Hz control!)
  updateStatusLed(nowMs);
  if (fullRedrawNeeded || (nowMs - lastUiMs) >= 100) {
    lastUiMs = nowMs;
    drawHeader(nowMs);
    if (currentTab == Tab::DRIVE) {
      drawDriveScreen(nowMs);
      if (!fullRedrawNeeded) drawGimbalPad(lastSentSteer, lastSentDrive);
    } else if (currentTab == Tab::PLAN) {
      drawPlanScreen(nowMs);
    } else {
      drawCalScreen(nowMs);
    }
    fullRedrawNeeded = false;
  }
}
