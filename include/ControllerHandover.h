#pragma once
// Hand a glove's hand role over to a real controller while that controller is held, and take it back once it is put
// down: wearing the gloves you can pick up your controllers and use them as normal.
//
// The detection (HeldDetector) and the way the role is handed over follow UmeFrame's frame-hand-tracking driver
// (https://github.com/Minty245/UmeFrame, src/output/controller_handover.h, MIT License, Copyright (c) 2026 UmeFrame
// contributors), which solved the same problem for tracked hands. Lessons carried over from it:
//  - SteamVR only re-picks the device for a hand when a device connects or disconnects, so the glove reports itself
//    disconnected (and drops its hand selection priority) while the controller is held.
//  - Every role change makes SteamVR reload every application's input bindings, and after ~185 of them it refuses the
//    compositor's (dashboard and lasers die until SteamVR restarts). So the detector is deliberately sticky: a held
//    controller stays held until it is put down, and a controller pose that goes invalid is ignored, not taken as
//    "put down" (Steam Link's copies of controllers lose tracking whenever the headset's own role holder changes).
// What the gloves add: they always know where the palm is and how curled the fingers are, so picking a controller up
// needs the palm at the controller with the fingers closed around it; an open hand brushing past doesn't count.

#include <openvr_driver.h>

#include <chrono>
#include <cstdint>
#include <string>

struct VRHandoverConfiguration {
  bool enabled;
  float holdRadius;  // palm this close to the controller (metres) can be holding it
  float gripCurl;    // average curl of middle, ring and pinky (0..1) needed to pick a controller up

  bool operator==(const VRHandoverConfiguration&) const = default;
};

struct HandoverVec3 {
  float x = 0, y = 0, z = 0;
};

using HandoverClock = std::chrono::steady_clock;

// One hand: is a controller in it? Pure logic, no OpenVR calls, so it can be tested on its own.
class HeldDetector {
 public:
  struct Settings {
    float holdRadius = 0.15f;  // palm this close to the controller = can be holding it
    float gripCurl = 0.4f;     // fingers curled at least this much to pick it up
    float movingMps = 0.10f;   // controller moving this fast while the palm pose is unknown = in use
    int releaseMs = 1500;      // keep the controller in the hand this long after it stops counting as held
    float restMm = 2.0f;       // a controller within restMm and restDeg for restMs is lying still
    float restDeg = 1.0f;
    int restMs = 400;
    int awayMs = 300;          // resting controller, palm seen away from it this long = put down
  };

  void Configure(const Settings& settings) {
    settings_ = settings;
  }

  // controller: a controller for this hand exists and has a valid pose. palmKnown: the glove's own pose is valid.
  // controllerDir: any axis of the controller (for the resting check). gripCurl: 0 open .. 1 fist.
  bool Update(HandoverClock::time_point now, bool controller, HandoverVec3 controllerPos, HandoverVec3 controllerVel, HandoverVec3 controllerDir,
              bool palmKnown, HandoverVec3 palm, float gripCurl);

  // Why the controller last stopped counting as held (for the log).
  const char* Why() const {
    return why_;
  }

 private:
  Settings settings_;
  HandoverClock::time_point heldUntil_{}, anchorTime_{};
  HandoverVec3 anchor_{}, anchorDir_{};
  bool anchorOk_ = false, wasHeld_ = false;
  char why_[96] = "";
};

// Finds the controller for one hand and runs the detector on it.
class ControllerHandover {
 public:
  ControllerHandover(vr::ETrackedControllerRole role, const VRHandoverConfiguration& configuration);

  // glovePose: this glove's pose as sent to SteamVR. ownDeviceId: this glove. followedDeviceId: the device the glove's
  // pose comes from (never a candidate: it moves with the hand by definition). Returns true while a controller is
  // in this hand, i.e. while the glove should stay out of the hand role.
  bool Update(const vr::DriverPose_t& glovePose, float gripCurl, uint32_t ownDeviceId, uint32_t followedDeviceId);

  // Short description of the last change, for the log.
  const std::string& Reason() const {
    return reason_;
  }

 private:
  void ScanForController(uint32_t ownDeviceId, uint32_t followedDeviceId);

  vr::ETrackedControllerRole role_;
  HeldDetector detector_;
  uint32_t controllerId_ = vr::k_unTrackedDeviceIndexInvalid;
  std::string controllerName_;
  HandoverClock::time_point lastScan_{};
  bool held_ = false;
  std::string reason_;
};
