#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <algorithm>

// Control — Pure C++17 core for TeleRC ESP32-32E Handheld Controller.
// Independently host-tested with ASan/UBSan and wire-verified against bridge/TeleRCBridge/FieldProtocol.h.

namespace handheld {

constexpr uint16_t PWM_MIN = 1100;
constexpr uint16_t PWM_NEUTRAL = 1500;
constexpr uint16_t PWM_MAX = 1900;
constexpr uint16_t RECEIVER_DEADBAND_US = 35;

constexpr uint32_t HEARTBEAT_TIMEOUT_MS = 1500;
constexpr uint32_t CH7_TIMEOUT_MS = 750;
constexpr uint32_t NEUTRAL_DWELL_MS = 300;
constexpr uint32_t RC_PERIOD_MS = 20;       // 50 Hz RC override cadence
constexpr uint32_t HB_PERIOD_MS = 1000;     // 1 Hz GCS heartbeat
constexpr uint32_t RC_REQ_PERIOD_MS = 2000; // Re-request RC_CHANNELS (msg 65) at 5 Hz

// -----------------------------------------------------------------------------
// Protocol — MAVLink v1 encoder & v1/v2 telemetry parser (matches GoProtocol.kt & FieldProtocol.h)
// -----------------------------------------------------------------------------
inline uint16_t crcAcc(uint16_t crc, uint8_t b) {
  uint8_t tmp = b ^ static_cast<uint8_t>(crc & 0xFF);
  tmp ^= static_cast<uint8_t>(tmp << 4);
  return static_cast<uint16_t>((crc >> 8) ^ (static_cast<uint16_t>(tmp) << 8) ^
                               (static_cast<uint16_t>(tmp) << 3) ^ (tmp >> 4));
}

inline uint16_t readU16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32(const uint8_t* p) {
  return static_cast<uint32_t>(readU16(p)) | (static_cast<uint32_t>(readU16(p + 2)) << 16);
}

inline void writeU16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v & 0xFF);
  p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

inline void writeFloat(uint8_t* p, float v) {
  uint32_t bits = 0;
  memcpy(&bits, &v, sizeof(bits));
  p[0] = static_cast<uint8_t>(bits & 0xFF);
  p[1] = static_cast<uint8_t>((bits >> 8) & 0xFF);
  p[2] = static_cast<uint8_t>((bits >> 16) & 0xFF);
  p[3] = static_cast<uint8_t>((bits >> 24) & 0xFF);
}

inline bool verifyCrc(const uint8_t* frame, size_t len, uint8_t crcExtra) {
  if (len < 8) return false;
  uint16_t c = 0xFFFF;
  for (size_t i = 1; i < len - 2; ++i) c = crcAcc(c, frame[i]);
  c = crcAcc(c, crcExtra);
  return c == readU16(frame + len - 2);
}

inline void finalizeCrc(uint8_t* frame, size_t len, uint8_t crcExtra) {
  uint16_t c = 0xFFFF;
  for (size_t i = 1; i < len - 2; ++i) c = crcAcc(c, frame[i]);
  c = crcAcc(c, crcExtra);
  writeU16(frame + len - 2, c);
}

/** GCS HEARTBEAT (msg 0, 17 bytes, CRC extra 50). */
inline size_t buildHeartbeat(uint8_t seq, uint8_t out[17]) {
  static constexpr uint8_t payload[9] = {0, 0, 0, 0, 6, 8, 0, 0, 3};
  out[0] = 0xFE;
  out[1] = 9;
  out[2] = seq;
  out[3] = 255;
  out[4] = 190;
  out[5] = 0;
  memcpy(out + 6, payload, 9);
  finalizeCrc(out, 17, 50);
  return 17;
}

/** MAV_CMD_SET_MESSAGE_INTERVAL (511) requesting RC_CHANNELS (msg 65) at 5 Hz (200,000 us). */
inline size_t buildRequestRcChannels(uint8_t seq, uint8_t targetSys, uint8_t out[41]) {
  memset(out, 0, 41);
  out[0] = 0xFE;
  out[1] = 33;
  out[2] = seq;
  out[3] = 255;
  out[4] = 190;
  out[5] = 76;
  writeFloat(out + 6, 65.0f);
  writeFloat(out + 10, 200000.0f);
  writeU16(out + 34, 511);
  out[36] = targetSys;
  out[37] = 1;
  out[38] = 0;
  finalizeCrc(out, 41, 152);
  return 41;
}

/** MAV_CMD_COMPONENT_ARM_DISARM (400), normal (non-forced) arm/disarm. */
inline size_t buildArmDisarm(uint8_t seq, uint8_t targetSys, bool arm, uint8_t out[41]) {
  memset(out, 0, 41);
  out[0] = 0xFE;
  out[1] = 33;
  out[2] = seq;
  out[3] = 255;
  out[4] = 190;
  out[5] = 76;
  writeFloat(out + 6, arm ? 1.0f : 0.0f);
  writeU16(out + 34, 400);
  out[36] = targetSys;
  out[37] = 1;
  out[38] = 0;
  finalizeCrc(out, 41, 152);
  return 41;
}

/** RC_CHANNELS_OVERRIDE (msg 70, 26 bytes, CRC extra 124). CH1=steer, CH2=drive; CH3..CH8=0xFFFF ignore. */
inline size_t buildRcOverride(uint8_t seq, uint8_t targetSys, uint16_t steerUs, uint16_t driveUs, uint8_t out[26]) {
  const uint16_t s = (steerUs == 0) ? 0 : std::clamp<uint16_t>(steerUs, PWM_MIN, PWM_MAX);
  const uint16_t d = (driveUs == 0) ? 0 : std::clamp<uint16_t>(driveUs, PWM_MIN, PWM_MAX);
  out[0] = 0xFE;
  out[1] = 18;
  out[2] = seq;
  out[3] = 255;
  out[4] = 190;
  out[5] = 70;
  writeU16(out + 6, s);
  writeU16(out + 8, d);
  for (int ch = 2; ch < 8; ++ch) writeU16(out + 6 + ch * 2, 0xFFFF);
  out[22] = targetSys;
  out[23] = 1;
  finalizeCrc(out, 26, 124);
  return 26;
}

/** Explicit release of CH1-CH4 (0) while keeping CH5-CH8 untouched (0xFFFF). */
inline size_t buildRcRelease(uint8_t seq, uint8_t targetSys, uint8_t out[26]) {
  out[0] = 0xFE;
  out[1] = 18;
  out[2] = seq;
  out[3] = 255;
  out[4] = 190;
  out[5] = 70;
  for (int ch = 0; ch < 4; ++ch) writeU16(out + 6 + ch * 2, 0);
  for (int ch = 4; ch < 8; ++ch) writeU16(out + 6 + ch * 2, 0xFFFF);
  out[22] = targetSys;
  out[23] = 1;
  finalizeCrc(out, 26, 124);
  return 26;
}

// -----------------------------------------------------------------------------
// Safety — Authority gate & telemetry freshness (no auto-arm, mandatory neutral dwell)
// -----------------------------------------------------------------------------
struct RoverTelemetry {
  uint8_t targetSystem = 1;
  bool seenHeartbeat = false;
  bool isArduRoverFc = false;
  bool armed = false;
  uint32_t lastHeartbeatMs = 0;

  bool seenCh7 = false;
  bool ch7Allowed = false;
  uint32_t lastCh7Ms = 0;
  uint32_t lastCh7BootMs = 0;

  void reset() {
    seenHeartbeat = false;
    isArduRoverFc = false;
    armed = false;
    lastHeartbeatMs = 0;
    seenCh7 = false;
    ch7Allowed = false;
    lastCh7Ms = 0;
    lastCh7BootMs = 0;
  }

  bool heartbeatFresh(uint32_t nowMs) const {
    return seenHeartbeat && (nowMs - lastHeartbeatMs) < HEARTBEAT_TIMEOUT_MS;
  }

  bool ch7Fresh(uint32_t nowMs) const {
    return seenCh7 && (nowMs - lastCh7Ms) < CH7_TIMEOUT_MS;
  }

  bool switchPermitsHandheld(uint32_t nowMs) const {
    if (!heartbeatFresh(nowMs)) return false;
    if (!isArduRoverFc) return true; // Standalone Go/Mini Wi-Fi rover has no RC_CHANNELS CH7 switch
    return ch7Fresh(nowMs) && ch7Allowed;
  }

  bool radioBlocked(uint32_t nowMs) const {
    return isArduRoverFc && ch7Fresh(nowMs) && !ch7Allowed;
  }

  /** Parse one or more concatenated MAVLink v1/v2 frames from a UDP datagram. */
  void observeDatagram(const uint8_t* data, size_t len, uint32_t nowMs) {
    size_t cursor = 0;
    while (cursor < len) {
      const uint8_t magic = data[cursor];
      const bool v1 = (magic == 0xFE);
      const bool v2 = (magic == 0xFD);
      const size_t header = v1 ? 6 : (v2 ? 10 : 0);
      if (header == 0 || cursor + header > len) {
        ++cursor;
        continue;
      }
      const uint8_t payloadLen = data[cursor + 1];
      const bool hasSig = v2 && ((data[cursor + 2] & 0x01) != 0);
      const size_t frameSize = header + payloadLen + 2 + (hasSig ? 13 : 0);
      if (cursor + frameSize > len) {
        ++cursor;
        continue;
      }
      if (!hasSig) {
        observeFrame(data + cursor, frameSize, nowMs);
      }
      cursor += frameSize;
    }
  }

 private:
  void observeFrame(const uint8_t* p, size_t n, uint32_t nowMs) {
    const bool v2 = (p[0] == 0xFD);
    const size_t h = v2 ? 10 : 6;
    if (v2 && (p[2] != 0 || p[8] != 0 || p[9] != 0)) return;
    const uint8_t src = p[v2 ? 5 : 3];
    const uint8_t comp = p[v2 ? 6 : 4];
    const uint8_t msgId = p[v2 ? 7 : 5];
    const uint8_t plen = p[1];
    const uint8_t* q = p + h;
    if (src == 0 || src == 255 || comp != 1) return;
    if (targetSystem != 0 && src != targetSystem) return;

    if (msgId == 0 && plen == 9 && verifyCrc(p, n, 50)) {
      seenHeartbeat = true;
      lastHeartbeatMs = nowMs;
      isArduRoverFc = (q[4] == 10 && q[5] == 3); // MAV_TYPE_GROUND_ROVER + MAV_AUTOPILOT_ARDUPILOTMEGA
      armed = (q[6] & 0x80) != 0;
      return;
    }

    if (msgId == 65 && plen >= (v2 ? 41 : 42) && plen <= 42 && verifyCrc(p, n, 118)) {
      if (q[40] < 7) return;
      const uint32_t bootMs = readU32(q);
      if (seenCh7 && static_cast<int32_t>(bootMs - lastCh7BootMs) <= 0) {
        if (bootMs < lastCh7BootMs) {
          seenCh7 = false;
          ch7Allowed = false;
        }
        return;
      }
      const uint16_t ch7 = readU16(q + 16);
      lastCh7BootMs = bootMs;
      lastCh7Ms = nowMs;
      seenCh7 = true;
      ch7Allowed = (ch7 > 1800 && ch7 <= 2200);
    }
  }
};

struct HandheldGate {
  bool wifiConnected = false;
  bool controlEnabled = false;
  bool armPending = false;
  uint32_t armRequestedAtMs = 0;
  uint32_t neutralSinceMs = 0;
  bool neutralReady = false;
  bool estopLatched = false;
  uint32_t estopUntilMs = 0;

  void reset() {
    controlEnabled = false;
    armPending = false;
    armRequestedAtMs = 0;
    neutralSinceMs = 0;
    neutralReady = false;
  }

  void triggerEstop(uint32_t nowMs) {
    reset();
    estopLatched = true;
    estopUntilMs = nowMs + 600;
  }

  /** Must be called every control tick with raw desired axes to maintain 300ms neutral dwell. */
  void update(const RoverTelemetry& telem, uint16_t rawSteer, uint16_t rawDrive, uint32_t nowMs) {
    if (estopLatched && static_cast<int32_t>(nowMs - estopUntilMs) >= 0) {
      estopLatched = false;
    }

    const bool inputsNeutral = (rawSteer == PWM_NEUTRAL && rawDrive == PWM_NEUTRAL);
    if (inputsNeutral) {
      if (neutralSinceMs == 0) neutralSinceMs = nowMs;
      if ((nowMs - neutralSinceMs) >= NEUTRAL_DWELL_MS) neutralReady = true;
    } else {
      neutralSinceMs = 0;
      neutralReady = false;
    }

    const bool linkOk = wifiConnected && telem.switchPermitsHandheld(nowMs) && !estopLatched;
    if (!linkOk) {
      controlEnabled = false;
      armPending = false;
      return;
    }

    if (armPending) {
      if (telem.armed) {
        armPending = false;
        controlEnabled = true;
      } else if ((nowMs - armRequestedAtMs) > 2500) {
        armPending = false;
      }
    }

    if (!telem.armed) {
      controlEnabled = false;
    }
  }

  bool canArm(const RoverTelemetry& telem, uint32_t nowMs) const {
    return wifiConnected && !estopLatched && !telem.armed &&
           telem.switchPermitsHandheld(nowMs) && neutralReady;
  }

  bool beginArm(const RoverTelemetry& telem, uint32_t nowMs) {
    if (!canArm(telem, nowMs)) return false;
    armPending = true;
    armRequestedAtMs = nowMs;
    return true;
  }

  bool canSendLiveAxes(const RoverTelemetry& telem, uint32_t nowMs) const {
    return wifiConnected && !estopLatched && telem.armed &&
           controlEnabled && telem.switchPermitsHandheld(nowMs);
  }
};

// -----------------------------------------------------------------------------
// Input — Single-touch 2D Gimbal (X=Steer, Y=Drive) with 8% neutral guard & deadband breakaway
// -----------------------------------------------------------------------------
struct AxisOutput {
  uint16_t steer = PWM_NEUTRAL;
  uint16_t drive = PWM_NEUTRAL;
};

inline uint16_t mapNormalizedAxis(float norm, uint8_t sensitivityPercent) {
  if (!isfinite(norm)) return PWM_NEUTRAL;
  const float clamped = std::clamp(norm, -1.0f, 1.0f);
  constexpr float NEUTRAL_GUARD = 0.08f;
  if (fabsf(clamped) <= NEUTRAL_GUARD) return PWM_NEUTRAL;

  const float sign = (clamped >= 0.0f) ? 1.0f : -1.0f;
  const float mag = (fabsf(clamped) - NEUTRAL_GUARD) / (1.0f - NEUTRAL_GUARD);
  const float sens = static_cast<float>(std::clamp<int>(sensitivityPercent, 25, 100)) / 100.0f;
  const float maxDelta = 400.0f * sens;
  const float effective = (maxDelta <= RECEIVER_DEADBAND_US)
                              ? maxDelta * mag
                              : (static_cast<float>(RECEIVER_DEADBAND_US) +
                                 (maxDelta - static_cast<float>(RECEIVER_DEADBAND_US)) * mag);
  const int pwm = static_cast<int>(lroundf(1500.0f + sign * effective));
  return static_cast<uint16_t>(std::clamp<int>(pwm, PWM_MIN, PWM_MAX));
}

inline AxisOutput mapGimbalToPwm(bool touched, int tx, int ty, int boxX, int boxY, int boxW, int boxH,
                                 uint8_t steerSensPct, uint8_t driveSensPct) {
  if (!touched || boxW <= 2 || boxH <= 2) return {PWM_NEUTRAL, PWM_NEUTRAL};
  const float cx = static_cast<float>(boxX) + static_cast<float>(boxW) * 0.5f;
  const float cy = static_cast<float>(boxY) + static_cast<float>(boxH) * 0.5f;
  const float rx = static_cast<float>(boxW) * 0.44f;
  const float ry = static_cast<float>(boxH) * 0.44f;
  const float nx = (static_cast<float>(tx) - cx) / rx;
  // Screen Y increases downward; pushing UP means forward (+drive).
  const float ny = (cy - static_cast<float>(ty)) / ry;
  return {mapNormalizedAxis(nx, steerSensPct), mapNormalizedAxis(ny, driveSensPct)};
}

// -----------------------------------------------------------------------------
// Planner — 1-meter calibration & bounded open-loop step runner (matches StepPlan.kt)
// -----------------------------------------------------------------------------
enum class StepDir : uint8_t { FWD = 0, RIGHT = 1, BACK = 2, LEFT = 3 };

struct StepCalibration {
  float metersPerSecond = 0.65f;
  uint8_t drivePercent = 35;
  uint8_t steerPercent = 45;
  uint16_t turn90Ms = 800;
  uint16_t pauseMs = 300;
  uint16_t testPulseMs = 1500;
  bool calibrated = false;

  static constexpr float MIN_SPEED_MPS = 0.15f;
  static constexpr float MAX_SPEED_MPS = 2.0f;
  static constexpr uint16_t MIN_PULSE_MS = 300;
  static constexpr uint16_t MAX_PULSE_MS = 5000;

  float safeSpeedMps() const {
    return isfinite(metersPerSecond) ? std::clamp(metersPerSecond, MIN_SPEED_MPS, MAX_SPEED_MPS) : 0.65f;
  }
  uint8_t safeDrivePct() const { return static_cast<uint8_t>(std::clamp<int>(drivePercent, 25, 70)); }
  uint8_t safeSteerPct() const { return static_cast<uint8_t>(std::clamp<int>(steerPercent, 25, 70)); }
  uint16_t safeTurn90Ms() const { return static_cast<uint16_t>(std::clamp<int>(turn90Ms, 200, 3000)); }
  uint16_t safePauseMs() const { return static_cast<uint16_t>(std::clamp<int>(pauseMs, 200, 1500)); }

  uint16_t oneMeterMs() const {
    const float ms = (1.0f / safeSpeedMps()) * 1000.0f;
    return static_cast<uint16_t>(std::clamp<int>(static_cast<int>(lroundf(ms)), 200, 6700));
  }

  uint16_t driveUs(bool reverse) const {
    const int delta = RECEIVER_DEADBAND_US +
                      std::max(1, static_cast<int>(lroundf((400 - RECEIVER_DEADBAND_US) * (safeDrivePct() / 100.0f))));
    const int pwm = reverse ? (PWM_NEUTRAL - delta) : (PWM_NEUTRAL + delta);
    return static_cast<uint16_t>(std::clamp<int>(pwm, PWM_MIN, PWM_MAX));
  }

  uint16_t steerUs(bool turnRight) const {
    const int delta = RECEIVER_DEADBAND_US +
                      std::max(1, static_cast<int>(lroundf((400 - RECEIVER_DEADBAND_US) * (safeSteerPct() / 100.0f))));
    const int pwm = turnRight ? (PWM_NEUTRAL + delta) : (PWM_NEUTRAL - delta);
    return static_cast<uint16_t>(std::clamp<int>(pwm, PWM_MIN, PWM_MAX));
  }

  static bool fromMeasuredPulse(uint16_t pulseMs, uint16_t measuredCm, uint8_t drivePct,
                                uint8_t steerPct, uint16_t turnMs, uint16_t pause,
                                StepCalibration& out) {
    if (pulseMs < MIN_PULSE_MS || pulseMs > MAX_PULSE_MS) return false;
    if (measuredCm < 10 || measuredCm > 500) return false;
    const float meters = static_cast<float>(measuredCm) / 100.0f;
    const float speed = meters / (static_cast<float>(pulseMs) / 1000.0f);
    if (!isfinite(speed)) return false;
    out.metersPerSecond = std::clamp(speed, MIN_SPEED_MPS, MAX_SPEED_MPS);
    out.drivePercent = static_cast<uint8_t>(std::clamp<int>(drivePct, 25, 70));
    out.steerPercent = static_cast<uint8_t>(std::clamp<int>(steerPct, 25, 70));
    out.turn90Ms = static_cast<uint16_t>(std::clamp<int>(turnMs, 200, 3000));
    out.pauseMs = static_cast<uint16_t>(std::clamp<int>(pause, 200, 1500));
    out.testPulseMs = pulseMs;
    out.calibrated = true;
    return true;
  }
};

struct StepPlanRunner {
  static constexpr size_t MAX_STEPS = 40;
  static constexpr size_t MAX_SEGMENTS = 165;
  static constexpr uint32_t MAX_TOTAL_MS = 120000;

  struct Segment {
    uint8_t stepIndex = 0; // 1-based
    uint16_t steer = PWM_NEUTRAL;
    uint16_t drive = PWM_NEUTRAL;
    uint16_t durationMs = 0;
  };

  bool active = false;
  uint8_t totalSteps = 0;
  uint8_t currentStep = 0;
  Segment segments[MAX_SEGMENTS];
  size_t segmentCount = 0;
  size_t cursor = 0;
  uint32_t startedAtMs = 0;
  uint32_t segmentStartedAtMs = 0;

  void cancel() {
    active = false;
    segmentCount = 0;
    cursor = 0;
    currentStep = 0;
    totalSteps = 0;
  }

  bool beginCalibrationPulse(bool turnOnly, uint16_t durationMs, const StepCalibration& cal, uint32_t nowMs) {
    if (active) return false;
    const uint16_t safeMs = std::clamp<uint16_t>(durationMs, StepCalibration::MIN_PULSE_MS, StepCalibration::MAX_PULSE_MS);
    const uint16_t pause = cal.safePauseMs();
    segmentCount = 0;
    pushSeg(1, PWM_NEUTRAL, PWM_NEUTRAL, pause);
    pushSeg(1, turnOnly ? cal.steerUs(true) : PWM_NEUTRAL, turnOnly ? PWM_NEUTRAL : cal.driveUs(false), safeMs);
    pushSeg(1, PWM_NEUTRAL, PWM_NEUTRAL, pause);
    totalSteps = 1;
    currentStep = 1;
    cursor = 0;
    startedAtMs = nowMs;
    segmentStartedAtMs = nowMs;
    active = true;
    return true;
  }

  bool beginPlan(const StepDir* steps, size_t count, const StepCalibration& cal, uint32_t nowMs) {
    if (active || count == 0 || count > MAX_STEPS) return false;
    segmentCount = 0;
    const uint16_t pause = cal.safePauseMs();
    const uint16_t turnMs = cal.safeTurn90Ms();
    const uint16_t driveMs = cal.oneMeterMs();
    const uint16_t fwdUs = cal.driveUs(false);
    const uint16_t revUs = cal.driveUs(true);
    const uint16_t rightUs = cal.steerUs(true);
    const uint16_t leftUs = cal.steerUs(false);

    if (!pushSeg(1, PWM_NEUTRAL, PWM_NEUTRAL, pause)) return false;

    int facing = 0; // 0=FWD, 1=RIGHT, 2=BACK, 3=LEFT
    for (size_t i = 0; i < count; ++i) {
      const uint8_t stepNum = static_cast<uint8_t>(i + 1);
      const int target = static_cast<int>(steps[i]);
      const int diff = (target - facing + 4) % 4;
      if (diff == 0) {
        if (!pushSeg(stepNum, PWM_NEUTRAL, fwdUs, driveMs)) return false;
      } else if (diff == 2) {
        if (!pushSeg(stepNum, PWM_NEUTRAL, revUs, driveMs)) return false;
      } else if (diff == 1) {
        if (!pushSeg(stepNum, rightUs, PWM_NEUTRAL, turnMs)) return false;
        if (!pushSeg(stepNum, PWM_NEUTRAL, PWM_NEUTRAL, pause)) return false;
        if (!pushSeg(stepNum, PWM_NEUTRAL, fwdUs, driveMs)) return false;
        facing = target;
      } else {
        if (!pushSeg(stepNum, leftUs, PWM_NEUTRAL, turnMs)) return false;
        if (!pushSeg(stepNum, PWM_NEUTRAL, PWM_NEUTRAL, pause)) return false;
        if (!pushSeg(stepNum, PWM_NEUTRAL, fwdUs, driveMs)) return false;
        facing = target;
      }
      if (!pushSeg(stepNum, PWM_NEUTRAL, PWM_NEUTRAL, pause)) return false;
    }

    totalSteps = static_cast<uint8_t>(count);
    currentStep = 1;
    cursor = 0;
    startedAtMs = nowMs;
    segmentStartedAtMs = nowMs;
    active = true;
    return true;
  }

  AxisOutput poll(uint32_t nowMs) {
    if (!active) return {PWM_NEUTRAL, PWM_NEUTRAL};
    if ((nowMs - startedAtMs) >= MAX_TOTAL_MS) {
      cancel();
      return {PWM_NEUTRAL, PWM_NEUTRAL};
    }
    while (cursor < segmentCount) {
      const Segment& seg = segments[cursor];
      if ((nowMs - segmentStartedAtMs) < seg.durationMs) {
        currentStep = seg.stepIndex;
        return {seg.steer, seg.drive};
      }
      segmentStartedAtMs += seg.durationMs;
      ++cursor;
    }
    cancel();
    return {PWM_NEUTRAL, PWM_NEUTRAL};
  }

 private:
  bool pushSeg(uint8_t stepIndex, uint16_t steer, uint16_t drive, uint16_t durMs) {
    if (segmentCount >= MAX_SEGMENTS) return false;
    segments[segmentCount++] = {stepIndex, steer, drive, durMs};
    return true;
  }
};

} // namespace handheld
