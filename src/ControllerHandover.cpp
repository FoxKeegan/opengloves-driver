#include "ControllerHandover.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "DeviceConfiguration.h"
#include "DriverLog.h"

static float Length(const HandoverVec3& v) {
  return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

static float Distance(const HandoverVec3& a, const HandoverVec3& b) {
  return Length({a.x - b.x, a.y - b.y, a.z - b.z});
}

static float AngleDeg(const HandoverVec3& a, const HandoverVec3& b) {
  const float la = Length(a), lb = Length(b);
  if (la < 0.5f || lb < 0.5f) return 0;
  const float cosine = std::clamp((a.x * b.x + a.y * b.y + a.z * b.z) / (la * lb), -1.0f, 1.0f);
  return std::acos(cosine) * 57.2958f;
}

// Adapted from UmeFrame's HeldDetector (MIT, see the header); the palm test also needs the fingers closed.
bool HeldDetector::Update(HandoverClock::time_point now, bool controller, HandoverVec3 controllerPos, HandoverVec3 controllerVel, HandoverVec3 controllerDir,
                          bool palmKnown, HandoverVec3 palm, float gripCurl) {
  const bool held = now < heldUntil_;
  bool resting = false;

  if (controller) {
    if (!anchorOk_ || Distance(controllerPos, anchor_) > settings_.restMm * 0.001f || AngleDeg(controllerDir, anchorDir_) > settings_.restDeg) {
      anchor_ = controllerPos;
      anchorDir_ = controllerDir;
      anchorTime_ = now;
      anchorOk_ = true;
    }
    resting = now - anchorTime_ >= std::chrono::milliseconds(settings_.restMs);
  } else {
    anchorOk_ = false;
  }

  bool inHand = false;
  if (controller) {
    if (palmKnown) {
      const bool atPalm = Distance(palm, controllerPos) < settings_.holdRadius;
      // picking up needs a closed hand at the controller; once held it stays held until it is put down (rests),
      // whatever the fingers do (relaxed fingers on a held controller are normal)
      inHand = (atPalm && gripCurl >= settings_.gripCurl) || (held && !resting) || (held && atPalm);
    } else {
      // glove pose unknown (the device it follows isn't tracked): a moving controller is in use, and a held one stays
      // held (lying still is no proof it was put down: aiming holds it still too) until the palm is seen away from it
      inHand = held || Length(controllerVel) > settings_.movingMps;
    }
  }

  if (inHand) {
    heldUntil_ = now + std::chrono::milliseconds(settings_.releaseMs);
  } else if (resting && palmKnown) {
    // lying still with the hand seen away from it: put down
    heldUntil_ = std::min(heldUntil_, now + std::chrono::milliseconds(settings_.awayMs));
  }

  const bool heldNow = now < heldUntil_;
  if (wasHeld_ && !heldNow) {
    const int restedMs = anchorOk_ ? static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(now - anchorTime_).count()) : -1;
    const char* what = !controller ? "the controller disappeared"
                       : !resting  ? "it stopped counting as held"
                       : palmKnown ? "the hand moved away from it"
                                   : "it is lying still";
    if (restedMs >= 0)
      std::snprintf(why_, sizeof why_, "%s, after %.1f s lying still", what, restedMs / 1000.0);
    else
      std::snprintf(why_, sizeof why_, "%s", what);
  }
  wasHeld_ = heldNow;
  return heldNow;
}

ControllerHandover::ControllerHandover(vr::ETrackedControllerRole role, const VRHandoverConfiguration& configuration) : role_(role) {
  HeldDetector::Settings settings;
  settings.holdRadius = configuration.holdRadius;
  settings.gripCurl = configuration.gripCurl;
  detector_.Configure(settings);
}

static std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

void ControllerHandover::ScanForController(const uint32_t ownDeviceId, const uint32_t followedDeviceId) {
  vr::CVRPropertyHelpers* props = vr::VRProperties();
  uint32_t found = vr::k_unTrackedDeviceIndexInvalid;
  std::string foundName;

  for (uint32_t i = 1; i < vr::k_unMaxTrackedDeviceCount; i++) {
    if (i == ownDeviceId || i == followedDeviceId) continue;

    const vr::PropertyContainerHandle_t container = props->TrackedDeviceToPropertyContainer(i);
    vr::ETrackedPropertyError error = vr::TrackedProp_Success;
    const int32_t deviceClass = props->GetInt32Property(container, vr::Prop_DeviceClass_Int32, &error);
    if (error != vr::TrackedProp_Success || deviceClass != vr::TrackedDeviceClass_Controller) continue;

    const std::string manufacturer = props->GetStringProperty(container, vr::Prop_ManufacturerName_String);
    const std::string serial = props->GetStringProperty(container, vr::Prop_SerialNumber_String);
    if (manufacturer == c_deviceManufacturer) continue;  // our own gloves
    if (serial.rfind("FHT-HAND", 0) == 0) continue;      // tracked hands, and Steam Link's stand-ins for them

    int32_t roleHint = props->GetInt32Property(container, vr::Prop_ControllerRoleHint_Int32, &error);
    if (error != vr::TrackedProp_Success) roleHint = vr::TrackedControllerRole_Invalid;

    const std::string type = props->GetStringProperty(container, vr::Prop_ControllerType_String);
    const std::string model = props->GetStringProperty(container, vr::Prop_ModelNumber_String);

    bool ours = roleHint == role_;
    if (roleHint != vr::TrackedControllerRole_LeftHand && roleHint != vr::TrackedControllerRole_RightHand) {
      const std::string names = Lower(type + " " + model + " " + serial);
      ours = names.find(role_ == vr::TrackedControllerRole_LeftHand ? "left" : "right") != std::string::npos;
    }

    if (ours) {
      found = i;
      foundName = model.empty() ? type : model;
      break;
    }
  }

  if (found != controllerId_) {
    controllerId_ = found;
    controllerName_ = foundName;
    if (found != vr::k_unTrackedDeviceIndexInvalid)
      DriverLog("Controller handover: %s controller found (device %u, %s); it takes over this hand while held",
                role_ == vr::TrackedControllerRole_LeftHand ? "left" : "right", found, foundName.c_str());
  }
}

static HandoverVec3 Rotate(const vr::HmdQuaternion_t& q, const double v[3]) {
  // q * v * q^-1
  const double x = v[0], y = v[1], z = v[2];
  const double tx = 2 * (q.y * z - q.z * y), ty = 2 * (q.z * x - q.x * z), tz = 2 * (q.x * y - q.y * x);
  return {static_cast<float>(x + q.w * tx + (q.y * tz - q.z * ty)), static_cast<float>(y + q.w * ty + (q.z * tx - q.x * tz)),
          static_cast<float>(z + q.w * tz + (q.x * ty - q.y * tx))};
}

bool ControllerHandover::Update(const vr::DriverPose_t& glovePose, const float gripCurl, const uint32_t ownDeviceId, const uint32_t followedDeviceId) {
  const HandoverClock::time_point now = HandoverClock::now();
  if (now - lastScan_ > std::chrono::seconds(1)) {
    lastScan_ = now;
    ScanForController(ownDeviceId, followedDeviceId);
  }

  if (controllerId_ == vr::k_unTrackedDeviceIndexInvalid) {
    const bool heldNow = detector_.Update(now, false, {}, {}, {}, false, {}, gripCurl);
    if (held_ && !heldNow) reason_ = detector_.Why();
    held_ = heldNow;
    return held_;
  }

  vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
  vr::VRServerDriverHost()->GetRawTrackedDevicePoses(0, poses, vr::k_unMaxTrackedDeviceCount);
  const vr::TrackedDevicePose_t& controller = poses[controllerId_];

  // A controller that exists but has (for now) no valid pose: ignore this sample, keep the current state.
  if (!controller.bPoseIsValid || !controller.bDeviceIsConnected) return held_;

  const auto& m = controller.mDeviceToAbsoluteTracking.m;
  const HandoverVec3 controllerPos{m[0][3], m[1][3], m[2][3]};
  const HandoverVec3 controllerDir{m[0][2], m[1][2], m[2][2]};
  const HandoverVec3 controllerVel{controller.vVelocity.v[0], controller.vVelocity.v[1], controller.vVelocity.v[2]};

  const bool palmKnown = glovePose.poseIsValid;
  HandoverVec3 palm{};
  if (palmKnown) {
    const HandoverVec3 offset = Rotate(glovePose.qWorldFromDriverRotation, glovePose.vecPosition);
    palm = {static_cast<float>(glovePose.vecWorldFromDriverTranslation[0]) + offset.x,
            static_cast<float>(glovePose.vecWorldFromDriverTranslation[1]) + offset.y,
            static_cast<float>(glovePose.vecWorldFromDriverTranslation[2]) + offset.z};
  }

  const bool heldNow = detector_.Update(now, true, controllerPos, controllerVel, controllerDir, palmKnown, palm, gripCurl);
  if (heldNow != held_) {
    char buf[160];
    if (heldNow)
      std::snprintf(buf, sizeof buf, "%s picked up (%.0f cm from the palm, grip %.2f)", controllerName_.c_str(),
                    palmKnown ? Distance(palm, controllerPos) * 100 : -1.0f, gripCurl);
    else
      std::snprintf(buf, sizeof buf, "%s put down (%s)", controllerName_.c_str(), detector_.Why());
    reason_ = buf;
  }
  held_ = heldNow;
  return held_;
}
