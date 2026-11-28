#include <cassert>
#include <cstdio>
#include <cstring>

#include "../TeleRCBridge/FieldProtocol.h"
#include "../TeleRCHandheld/HandheldLogic.h"

namespace {

uint8_t makeFcHeartbeat(uint8_t sys, bool armed, bool arduRover, uint8_t out[17]) {
  out[0] = 0xFE;
  out[1] = 9;
  out[2] = 1;
  out[3] = sys;
  out[4] = 1;
  out[5] = 0;
  memset(out + 6, 0, 9);
  out[10] = arduRover ? 10 : 0; // MAV_TYPE_GROUND_ROVER vs generic
  out[11] = arduRover ? 3 : 8;  // MAV_AUTOPILOT_ARDUPILOTMEGA vs standalone
  out[12] = armed ? 0x80 : 0x00;
  out[14] = 3;
  handheld::finalizeCrc(out, 17, 50);
  return 17;
}

size_t makeRcChannels(uint8_t sys, uint32_t bootMs, uint16_t ch7Us, uint8_t out[50]) {
  memset(out, 0, 50);
  out[0] = 0xFE;
  out[1] = 42;
  out[2] = 2;
  out[3] = sys;
  out[4] = 1;
  out[5] = 65;
  out[6] = static_cast<uint8_t>(bootMs);
  out[7] = static_cast<uint8_t>(bootMs >> 8);
  out[8] = static_cast<uint8_t>(bootMs >> 16);
  out[9] = static_cast<uint8_t>(bootMs >> 24);
  handheld::writeU16(out + 6 + 16, ch7Us);
  out[6 + 40] = 8; // chancount >= 7
  handheld::finalizeCrc(out, 50, 118);
  return 50;
}

void testBridgeProtocolCompatibility() {
  uint8_t hb[17];
  assert(handheld::buildHeartbeat(1, hb) == 17);
  assert(field::classify(hb, sizeof(hb), 1) == field::Kind::HEARTBEAT);

  uint8_t req[41];
  assert(handheld::buildRequestRcChannels(2, 1, req) == 41);
  assert(field::classify(req, sizeof(req), 1) == field::Kind::READ);

  // RC_CHANNELS_OVERRIDE: CH1/CH2 clamped, CH3-CH8 = 0xFFFF ignore, valid CRC extra 124
  uint8_t rc[26];
  assert(handheld::buildRcOverride(3, 1, 1720, 1340, rc) == 26);
  assert(rc[0] == 0xFE && rc[1] == 18 && rc[3] == 255 && rc[4] == 190 && rc[5] == 70);
  assert(handheld::readU16(rc + 6) == 1720);
  assert(handheld::readU16(rc + 8) == 1340);
  for (int ch = 2; ch < 8; ++ch) {
    assert(handheld::readU16(rc + 6 + ch * 2) == 0xFFFF);
  }
  assert(rc[22] == 1 && rc[23] == 1);
  assert(handheld::verifyCrc(rc, 26, 124));

  // RC release sets CH1-CH4 = 0, CH5-CH8 = 0xFFFF
  uint8_t rel[26];
  assert(handheld::buildRcRelease(4, 1, rel) == 26);
  for (int ch = 0; ch < 4; ++ch) assert(handheld::readU16(rel + 6 + ch * 2) == 0);
  for (int ch = 4; ch < 8; ++ch) assert(handheld::readU16(rel + 6 + ch * 2) == 0xFFFF);
  assert(handheld::verifyCrc(rel, 26, 124));

  // ARM/DISARM normal (non-forced) command 400
  uint8_t armPkt[41];
  assert(handheld::buildArmDisarm(5, 1, true, armPkt) == 41);
  assert(handheld::readU16(armPkt + 34) == 400);
  assert(armPkt[6] == 0 && armPkt[7] == 0 && armPkt[8] == 0x80 && armPkt[9] == 0x3F);
  for (int i = 10; i < 34; ++i) assert(armPkt[i] == 0);
  assert(handheld::verifyCrc(armPkt, 41, 152));
}

void testSafetyGateNeutralDwellAndSwitchA() {
  handheld::RoverTelemetry telem;
  handheld::HandheldGate gate;
  gate.wifiConnected = true;

  uint8_t fcHb[17];
  uint8_t rcCh[50];
  makeFcHeartbeat(1, false, true, fcHb);
  makeRcChannels(1, 1000, 1950, rcCh); // CH7 > 1800 -> handheld permitted

  telem.observeDatagram(fcHb, sizeof(fcHb), 100);
  telem.observeDatagram(rcCh, sizeof(rcCh), 100);
  assert(telem.heartbeatFresh(100));
  assert(telem.switchPermitsHandheld(100));

  // Cannot arm before 300ms neutral dwell
  gate.update(telem, 1500, 1500, 100);
  assert(!gate.canArm(telem, 100));
  gate.update(telem, 1500, 1500, 399);
  assert(!gate.canArm(telem, 399));
  gate.update(telem, 1500, 1500, 400);
  assert(gate.canArm(telem, 400));

  // Explicit ARM + armed heartbeat enables live axes
  assert(gate.beginArm(telem, 400));
  makeFcHeartbeat(1, true, true, fcHb);
  telem.observeDatagram(fcHb, sizeof(fcHb), 450);
  makeRcChannels(1, 1350, 1950, rcCh);
  telem.observeDatagram(rcCh, sizeof(rcCh), 450);
  gate.update(telem, 1500, 1500, 450);
  assert(gate.canSendLiveAxes(telem, 450));

  // Switch A flipped back to transmitter (CH7 = 1100) revokes live authority immediately
  makeRcChannels(1, 1450, 1100, rcCh);
  telem.observeDatagram(rcCh, sizeof(rcCh), 550);
  gate.update(telem, 1650, 1650, 550);
  assert(telem.radioBlocked(550));
  assert(!gate.canSendLiveAxes(telem, 550));

  // Returning Switch A to handheld must NEVER auto-enable driving without fresh neutral + ARM!
  makeRcChannels(1, 1600, 1950, rcCh);
  telem.observeDatagram(rcCh, sizeof(rcCh), 700);
  gate.update(telem, 1500, 1500, 700);
  assert(!gate.canSendLiveAxes(telem, 700));

  // Physical BOOT E-STOP latches stop cleanly
  gate.triggerEstop(800);
  gate.update(telem, 1500, 1500, 900);
  assert(!gate.canSendLiveAxes(telem, 900));
  assert(!gate.canArm(telem, 900));
}

void testGimbalMappingAndDeadband() {
  // Center & release -> exact 1500/1500
  auto released = handheld::mapGimbalToPwm(false, 200, 50, 10, 46, 248, 264, 100, 100);
  assert(released.steer == 1500 && released.drive == 1500);

  auto center = handheld::mapGimbalToPwm(true, 134, 178, 10, 46, 248, 264, 100, 100);
  assert(center.steer == 1500 && center.drive == 1500);

  // Pushing up-right -> steer > 1500, drive > 1500, clamped within 1100..1900
  auto upRight = handheld::mapGimbalToPwm(true, 250, 50, 10, 46, 248, 264, 100, 100);
  assert(upRight.steer == 1900 && upRight.drive == 1900);

  // Pushing down-left at 50% sensitivity -> symmetric around 1500 (1300)
  auto downLeft50 = handheld::mapGimbalToPwm(true, 10, 310, 10, 46, 248, 264, 50, 50);
  assert(downLeft50.steer == 1300 && downLeft50.drive == 1300);
}

void testOneMeterCalibrationAndStepRunner() {
  handheld::StepCalibration cal;
  assert(!cal.calibrated);
  assert(!handheld::StepCalibration::fromMeasuredPulse(100, 100, 35, 45, 800, 300, cal));
  assert(!handheld::StepCalibration::fromMeasuredPulse(1500, 5, 35, 45, 800, 300, cal));

  assert(handheld::StepCalibration::fromMeasuredPulse(1500, 75, 40, 45, 500, 300, cal));
  assert(cal.calibrated);
  assert(cal.oneMeterMs() == 2000);

  // Calibration pulse: 300ms neutral -> 1200ms forward -> 300ms neutral
  handheld::StepPlanRunner runner;
  assert(runner.beginCalibrationPulse(false, 1200, cal, 0));
  auto o0 = runner.poll(100);
  assert(o0.steer == 1500 && o0.drive == 1500);
  auto o1 = runner.poll(350);
  assert(o1.steer == 1500 && o1.drive > 1500);
  auto o2 = runner.poll(1550);
  assert(o2.steer == 1500 && o2.drive == 1500);
  auto o3 = runner.poll(1800);
  assert(!runner.active && o3.steer == 1500 && o3.drive == 1500);

  // Step plan: LEFT, LEFT turns once then drives straight twice with neutral pauses
  handheld::StepDir steps[2] = {handheld::StepDir::LEFT, handheld::StepDir::LEFT};
  assert(runner.beginPlan(steps, 2, cal, 5000));
  assert(runner.poll(5100).steer == 1500);  // initial neutral dwell
  assert(runner.poll(5350).steer < 1500);   // 90 deg left turn (500ms)
  assert(runner.poll(5850).steer == 1500);  // neutral pause (300ms)
  assert(runner.poll(6200).drive > 1500);   // 1m forward #1 (2000ms)
  assert(runner.poll(8200).drive == 1500);  // neutral settle (300ms)
  assert(runner.poll(8500).drive > 1500);   // 1m forward #2 (no 2nd turn!)
  runner.cancel();
  assert(!runner.active && runner.poll(8600).drive == 1500);
}

} // namespace

int main() {
  testBridgeProtocolCompatibility();
  testSafetyGateNeutralDwellAndSwitchA();
  testGimbalMappingAndDeadband();
  testOneMeterCalibrationAndStepRunner();
  puts("PASS: handheld MAVLink protocol, CH7 safety gate, 2D gimbal and 1m step runner");
  return 0;
}
