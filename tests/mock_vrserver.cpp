// mock_vrserver: loads driver_openglove.so the way SteamVR's vrserver does and implements just enough of the
// OpenVR driver API to exercise it headless, without SteamVR or a headset.
//
//   mock_vrserver <driver root folder> [options]
//     --set section.key=value   override a setting (type inferred: true/false, int, float, otherwise string)
//     --seconds N               how long to run (default 5)
//     --haptic-at S             inject a haptic vibration event on every device after S seconds
//     --reload-at S             inject VREvent_OtherSectionSettingChanged after S seconds (applies --set-later values)
//     --set-later section.key=value   setting applied right before the reload event
//     --held-controller         add a right-hand controller (device 12) that is picked up at the right glove's palm
//                               at --pick-up-at S (default 2) and put back on a table at --put-down-at S (default 5)
//     --expect-input            exit 1 unless every device received skeleton and input updates
//     --quiet                   don't print the periodic input summary
//
// Settings start from <driver root>/resources/settings/default.vrsettings, exactly like SteamVR.
#include <dlfcn.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "json.hpp"
#include "openvr_driver.h"

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

static std::mutex g_printMutex;
static void Print(const char* fmt, ...) {
  std::lock_guard lock(g_printMutex);
  va_list args;
  va_start(args, fmt);
  vprintf(fmt, args);
  va_end(args);
  fflush(stdout);
}

// ---------------------------------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------------------------------
static std::string StripJsonComments(const std::string& in) {
  std::string out;
  bool inString = false;
  for (size_t i = 0; i < in.size(); i++) {
    const char c = in[i];
    if (inString) {
      out += c;
      if (c == '\\' && i + 1 < in.size()) out += in[++i];
      else if (c == '"') inString = false;
    } else if (c == '"') {
      inString = true;
      out += c;
    } else if (c == '/' && i + 1 < in.size() && in[i + 1] == '/') {
      while (i < in.size() && in[i] != '\n') i++;
      out += '\n';
    } else {
      out += c;
    }
  }
  return out;
}

static json ParseSettingValue(const std::string& v) {
  if (v == "true") return true;
  if (v == "false") return false;
  char* end = nullptr;
  const long l = strtol(v.c_str(), &end, 10);
  if (*end == '\0' && !v.empty()) return l;
  const double d = strtod(v.c_str(), &end);
  if (*end == '\0' && !v.empty()) return d;
  return v;
}

class MockSettings : public vr::IVRSettings {
 public:
  json data = json::object();
  std::mutex mutex;

  void Apply(const std::string& assignment) {
    const size_t dot = assignment.find('.');
    const size_t eq = assignment.find('=');
    if (dot == std::string::npos || eq == std::string::npos || dot > eq) {
      Print("bad --set '%s' (want section.key=value)\n", assignment.c_str());
      exit(2);
    }
    std::lock_guard lock(mutex);
    data[assignment.substr(0, dot)][assignment.substr(dot + 1, eq - dot - 1)] = ParseSettingValue(assignment.substr(eq + 1));
  }

  const json* Find(const char* section, const char* key, vr::EVRSettingsError* err) {
    std::lock_guard lock(mutex);
    if (data.count(section) && data[section].count(key)) {
      if (err) *err = vr::VRSettingsError_None;
      return &data[section][key];
    }
    if (err) *err = vr::VRSettingsError_UnsetSettingHasNoDefault;
    return nullptr;
  }

  const char* GetSettingsErrorNameFromEnum(vr::EVRSettingsError e) override {
    return e == vr::VRSettingsError_None ? "None" : "Error";
  }
  void SetBool(const char* s, const char* k, bool v, vr::EVRSettingsError* e) override { Set(s, k, v, e); }
  void SetInt32(const char* s, const char* k, int32_t v, vr::EVRSettingsError* e) override { Set(s, k, v, e); }
  void SetFloat(const char* s, const char* k, float v, vr::EVRSettingsError* e) override { Set(s, k, v, e); }
  void SetString(const char* s, const char* k, const char* v, vr::EVRSettingsError* e) override { Set(s, k, std::string(v), e); }

  bool GetBool(const char* s, const char* k, vr::EVRSettingsError* e) override {
    const json* j = Find(s, k, e);
    return j && (j->is_boolean() ? j->get<bool>() : j->is_number() ? j->get<double>() != 0 : false);
  }
  int32_t GetInt32(const char* s, const char* k, vr::EVRSettingsError* e) override {
    const json* j = Find(s, k, e);
    return j && j->is_number() ? static_cast<int32_t>(j->get<double>()) : 0;
  }
  float GetFloat(const char* s, const char* k, vr::EVRSettingsError* e) override {
    const json* j = Find(s, k, e);
    return j && j->is_number() ? j->get<float>() : 0.0f;
  }
  void GetString(const char* s, const char* k, char* out, uint32_t len, vr::EVRSettingsError* e) override {
    const json* j = Find(s, k, e);
    const std::string v = j && j->is_string() ? j->get<std::string>() : "";
    if (len > 0) {
      strncpy(out, v.c_str(), len - 1);
      out[len - 1] = 0;
    }
  }
  void RemoveSection(const char* s, vr::EVRSettingsError* e) override {
    std::lock_guard lock(mutex);
    data.erase(s);
    if (e) *e = vr::VRSettingsError_None;
  }
  void RemoveKeyInSection(const char* s, const char* k, vr::EVRSettingsError* e) override {
    std::lock_guard lock(mutex);
    if (data.count(s)) data[s].erase(k);
    if (e) *e = vr::VRSettingsError_None;
  }

 private:
  template <typename T>
  void Set(const char* s, const char* k, T v, vr::EVRSettingsError* e) {
    std::lock_guard lock(mutex);
    data[s][k] = v;
    Print("[settings] driver wrote %s.%s = %s\n", s, k, json(v).dump().c_str());
    if (e) *e = vr::VRSettingsError_None;
  }
};

// ---------------------------------------------------------------------------------------------------------------------
// Devices, properties, input
// ---------------------------------------------------------------------------------------------------------------------
struct Component {
  std::string device;
  std::string name;
  enum { Boolean, Scalar, Haptic, Skeleton } kind;
  double value = 0;
  uint64_t updates = 0;
  vr::VRBoneTransform_t bones[31]{};
};

struct Device {
  std::string serial;
  vr::ITrackedDeviceServerDriver* driver = nullptr;
  std::map<vr::ETrackedDeviceProperty, std::string> props;
  vr::DriverPose_t lastPose{};
  uint64_t poseUpdates = 0;
};

static std::mutex g_stateMutex;
static std::vector<Device> g_devices;  // index = tracked device index - 1 (0 is the HMD)
static std::vector<Component> g_components;
static std::vector<vr::VREvent_t> g_eventQueue;
static std::atomic<bool> g_exiting = false;

static constexpr vr::PropertyContainerHandle_t c_containerBase = 0x1000;

// --held-controller: a right-hand controller from another driver at device index 12, scripted to lie on a table, be
// held at the right glove's palm (device 11's position when the glove follows it with zero offsets), then be put back.
static bool g_heldController = false;
static constexpr uint32_t c_heldControllerIndex = 12;
static std::chrono::steady_clock::time_point g_start = std::chrono::steady_clock::now();
static double g_pickUpAt = 2.0, g_putDownAt = 5.0;

static std::string PropName(vr::ETrackedDeviceProperty p) {
  switch (p) {
    case vr::Prop_SerialNumber_String: return "SerialNumber";
    case vr::Prop_ModelNumber_String: return "ModelNumber";
    case vr::Prop_ManufacturerName_String: return "ManufacturerName";
    case vr::Prop_ControllerType_String: return "ControllerType";
    case vr::Prop_InputProfilePath_String: return "InputProfilePath";
    case vr::Prop_ControllerRoleHint_Int32: return "ControllerRoleHint";
    case vr::Prop_RenderModelName_String: return "RenderModelName";
    case vr::Prop_TrackingSystemName_String: return "TrackingSystemName";
    case vr::Prop_DeviceClass_Int32: return "DeviceClass";
    default: return "prop" + std::to_string(static_cast<int>(p));
  }
}

class MockProperties : public vr::IVRProperties {
 public:
  vr::ETrackedPropertyError ReadPropertyBatch(vr::PropertyContainerHandle_t container, vr::PropertyRead_t* batch, uint32_t count) override {
    for (uint32_t i = 0; i < count; i++) {
      vr::PropertyRead_t& r = batch[i];
      r.eError = vr::TrackedProp_UnknownProperty;
      if (!g_heldController || container != c_containerBase + c_heldControllerIndex) continue;
      auto setInt = [&](int32_t v) {
        r.unTag = vr::k_unInt32PropertyTag;
        r.unRequiredBufferSize = sizeof v;
        if (r.unBufferSize >= sizeof v) memcpy(r.pvBuffer, &v, sizeof v), r.eError = vr::TrackedProp_Success;
        else r.eError = vr::TrackedProp_BufferTooSmall;
      };
      auto setString = [&](const char* v) {
        r.unTag = vr::k_unStringPropertyTag;
        r.unRequiredBufferSize = strlen(v) + 1;
        if (r.unBufferSize >= r.unRequiredBufferSize) memcpy(r.pvBuffer, v, r.unRequiredBufferSize), r.eError = vr::TrackedProp_Success;
        else r.eError = vr::TrackedProp_BufferTooSmall;
      };
      switch (r.prop) {
        case vr::Prop_DeviceClass_Int32: setInt(vr::TrackedDeviceClass_Controller); break;
        case vr::Prop_ControllerRoleHint_Int32: setInt(vr::TrackedControllerRole_RightHand); break;
        case vr::Prop_ManufacturerName_String: setString("Valve"); break;
        case vr::Prop_SerialNumber_String: setString("MOCK-CONTROLLER-R"); break;
        case vr::Prop_ModelNumber_String: setString("Mock Controller Right"); break;
        case vr::Prop_ControllerType_String: setString("mock_controller"); break;
        default: break;
      }
    }
    return vr::TrackedProp_Success;
  }

  vr::ETrackedPropertyError WritePropertyBatch(vr::PropertyContainerHandle_t container, vr::PropertyWrite_t* batch, uint32_t count) override {
    std::lock_guard lock(g_stateMutex);
    const size_t idx = container - c_containerBase - 1;
    if (idx >= g_devices.size()) return vr::TrackedProp_InvalidContainer;

    for (uint32_t i = 0; i < count; i++) {
      const vr::PropertyWrite_t& w = batch[i];
      std::string value;
      if (w.writeType == vr::PropertyWrite_Set) {
        switch (w.unTag) {
          case vr::k_unStringPropertyTag: value = std::string(static_cast<const char*>(w.pvBuffer)); break;
          case vr::k_unInt32PropertyTag: value = std::to_string(*static_cast<const int32_t*>(w.pvBuffer)); break;
          case vr::k_unBoolPropertyTag: value = *static_cast<const bool*>(w.pvBuffer) ? "true" : "false"; break;
          case vr::k_unFloatPropertyTag: value = std::to_string(*static_cast<const float*>(w.pvBuffer)); break;
          case vr::k_unUint64PropertyTag: value = std::to_string(*static_cast<const uint64_t*>(w.pvBuffer)); break;
          default: value = "<tag " + std::to_string(w.unTag) + ">";
        }
      }
      if (w.prop == vr::Prop_ControllerHandSelectionPriority_Int32 && g_devices[idx].props.count(w.prop) && g_devices[idx].props[w.prop] != value)
        Print("[prop] %s hand selection priority %s -> %s\n", g_devices[idx].serial.c_str(), g_devices[idx].props[w.prop].c_str(), value.c_str());
      g_devices[idx].props[w.prop] = value;
      batch[i].eError = vr::TrackedProp_Success;
      batch[i].eSetError = vr::TrackedProp_Success;
    }
    return vr::TrackedProp_Success;
  }

  const char* GetPropErrorNameFromEnum(vr::ETrackedPropertyError) override {
    return "error";
  }

  vr::PropertyContainerHandle_t TrackedDeviceToPropertyContainer(vr::TrackedDeviceIndex_t device) override {
    return c_containerBase + device;
  }
};

class MockDriverInput : public vr::IVRDriverInput {
 public:
  vr::EVRInputError Create(vr::PropertyContainerHandle_t container, const char* name, vr::VRInputComponentHandle_t* handle, decltype(Component::kind) kind) {
    std::lock_guard lock(g_stateMutex);
    const size_t idx = container - c_containerBase - 1;
    Component c;
    c.device = idx < g_devices.size() ? g_devices[idx].serial : "?";
    c.name = name;
    c.kind = kind;
    g_components.push_back(c);
    *handle = g_components.size();  // never 0 (k_ulInvalidInputComponentHandle)
    return vr::VRInputError_None;
  }

  Component* Get(vr::VRInputComponentHandle_t h) {
    return h >= 1 && h <= g_components.size() ? &g_components[h - 1] : nullptr;
  }

  vr::EVRInputError CreateBooleanComponent(vr::PropertyContainerHandle_t c, const char* n, vr::VRInputComponentHandle_t* h) override {
    return Create(c, n, h, Component::Boolean);
  }
  vr::EVRInputError UpdateBooleanComponent(vr::VRInputComponentHandle_t h, bool v, double) override {
    std::lock_guard lock(g_stateMutex);
    if (Component* c = Get(h)) {
      c->value = v;
      c->updates++;
      return vr::VRInputError_None;
    }
    return vr::VRInputError_InvalidHandle;
  }
  vr::EVRInputError CreateScalarComponent(
      vr::PropertyContainerHandle_t c, const char* n, vr::VRInputComponentHandle_t* h, vr::EVRScalarType, vr::EVRScalarUnits) override {
    return Create(c, n, h, Component::Scalar);
  }
  vr::EVRInputError UpdateScalarComponent(vr::VRInputComponentHandle_t h, float v, double) override {
    std::lock_guard lock(g_stateMutex);
    if (Component* c = Get(h)) {
      if (!std::isfinite(v)) Print("!! non-finite scalar on %s %s\n", c->device.c_str(), c->name.c_str());
      c->value = v;
      c->updates++;
      return vr::VRInputError_None;
    }
    return vr::VRInputError_InvalidHandle;
  }
  vr::EVRInputError CreateHapticComponent(vr::PropertyContainerHandle_t c, const char* n, vr::VRInputComponentHandle_t* h) override {
    return Create(c, n, h, Component::Haptic);
  }
  vr::EVRInputError CreateSkeletonComponent(
      vr::PropertyContainerHandle_t c,
      const char* n,
      const char*,
      const char*,
      vr::EVRSkeletalTrackingLevel,
      const vr::VRBoneTransform_t*,
      uint32_t,
      vr::VRInputComponentHandle_t* h) override {
    return Create(c, n, h, Component::Skeleton);
  }
  vr::EVRInputError UpdateSkeletonComponent(
      vr::VRInputComponentHandle_t h, vr::EVRSkeletalMotionRange range, const vr::VRBoneTransform_t* t, uint32_t count) override {
    std::lock_guard lock(g_stateMutex);
    if (Component* c = Get(h)) {
      if (getenv("MOCK_DUMP_BONES") && c->updates % 100 == 0 && count == 31) {
        std::string line;
        char buf[96];
        for (int b : {2, 3, 7, 8, 12, 17, 22}) {  // thumb1/2, index1/2, middle1, ring1, pinky1
          snprintf(buf, sizeof buf, " b%d=(%.2f %.2f %.2f %.2f)", b, t[b].orientation.w, t[b].orientation.x, t[b].orientation.y, t[b].orientation.z);
          line += buf;
        }
        Print("[bones] %s range=%d%s\n", c->device.c_str(), (int)range, line.c_str());
      }
      if (count != 31) Print("!! skeleton update with %u bones\n", count);
      for (uint32_t i = 0; i < count && i < 31; i++) {
        const auto& q = t[i].orientation;
        if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z))
          Print("!! non-finite bone %u on %s\n", i, c->device.c_str());
        c->bones[i] = t[i];
      }
      c->updates++;
      return vr::VRInputError_None;
    }
    return vr::VRInputError_InvalidHandle;
  }
};

class MockServerDriverHost : public vr::IVRServerDriverHost {
 public:
  bool TrackedDeviceAdded(const char* serial, vr::ETrackedDeviceClass cls, vr::ITrackedDeviceServerDriver* driver) override {
    uint32_t index;
    {
      std::lock_guard lock(g_stateMutex);
      Device d;
      d.serial = serial;
      d.driver = driver;
      g_devices.push_back(d);
      index = static_cast<uint32_t>(g_devices.size());  // 0 is reserved for the HMD
    }
    Print("[host] TrackedDeviceAdded serial=%s class=%d -> index %u\n", serial, cls, index);
    // vrserver activates devices right away
    const vr::EVRInitError err = driver->Activate(index);
    Print("[host] Activate(%u) -> %d\n", index, err);
    return true;
  }

  void TrackedDevicePoseUpdated(uint32_t which, const vr::DriverPose_t& pose, uint32_t size) override {
    std::lock_guard lock(g_stateMutex);
    if (size != sizeof(vr::DriverPose_t)) Print("!! pose struct size %u\n", size);
    if (which >= 1 && which <= g_devices.size()) {
      if (g_devices[which - 1].poseUpdates > 0 && g_devices[which - 1].lastPose.deviceIsConnected != pose.deviceIsConnected)
        Print("[pose] %s reports %s\n", g_devices[which - 1].serial.c_str(), pose.deviceIsConnected ? "connected" : "disconnected");
      g_devices[which - 1].lastPose = pose;
      g_devices[which - 1].poseUpdates++;
    }
  }

  void VsyncEvent(double) override {}
  void VendorSpecificEvent(uint32_t, vr::EVREventType, const vr::VREvent_Data_t&, double) override {}
  bool IsExiting() override {
    return g_exiting;
  }

  bool PollNextEvent(vr::VREvent_t* event, uint32_t size) override {
    std::lock_guard lock(g_stateMutex);
    if (g_eventQueue.empty()) return false;
    memcpy(event, &g_eventQueue.front(), std::min<size_t>(size, sizeof(vr::VREvent_t)));
    g_eventQueue.erase(g_eventQueue.begin());
    return true;
  }

  // Pretend there are two tracked controllers at index 10 (left) and 11 (right), at fixed positions.
  void GetRawTrackedDevicePoses(float, vr::TrackedDevicePose_t* poses, uint32_t count) override {
    for (uint32_t i = 0; i < count; i++) {
      poses[i] = {};
      poses[i].mDeviceToAbsoluteTracking.m[0][0] = 1;
      poses[i].mDeviceToAbsoluteTracking.m[1][1] = 1;
      poses[i].mDeviceToAbsoluteTracking.m[2][2] = 1;
      if (i == 10 || i == 11) {
        poses[i].bPoseIsValid = true;
        poses[i].bDeviceIsConnected = true;
        poses[i].eTrackingResult = vr::TrackingResult_Running_OK;
        poses[i].mDeviceToAbsoluteTracking.m[0][3] = i == 10 ? -0.3f : 0.3f;
        poses[i].mDeviceToAbsoluteTracking.m[1][3] = 1.0f;
      }
      if (g_heldController && i == c_heldControllerIndex) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count();
        poses[i].bPoseIsValid = true;
        poses[i].bDeviceIsConnected = true;
        poses[i].eTrackingResult = vr::TrackingResult_Running_OK;
        if (t >= g_pickUpAt && t < g_putDownAt) {
          // in the hand: at the palm, moving a little
          const double wobble = 0.01 * std::sin(t * 6.0);
          poses[i].mDeviceToAbsoluteTracking.m[0][3] = 0.3f + static_cast<float>(wobble);
          poses[i].mDeviceToAbsoluteTracking.m[1][3] = 1.0f;
          poses[i].mDeviceToAbsoluteTracking.m[2][3] = 0.03f;
          poses[i].vVelocity.v[0] = static_cast<float>(0.06 * std::cos(t * 6.0));
        } else {
          // on the table, half a metre away, perfectly still
          poses[i].mDeviceToAbsoluteTracking.m[0][3] = 0.3f;
          poses[i].mDeviceToAbsoluteTracking.m[1][3] = 0.8f;
          poses[i].mDeviceToAbsoluteTracking.m[2][3] = -0.5f;
        }
      }
    }
  }

  void RequestRestart(const char*, const char*, const char*, const char*) override {}
  uint32_t GetFrameTimings(vr::Compositor_FrameTiming*, uint32_t) override {
    return 0;
  }
  void SetDisplayEyeToHead(uint32_t, const vr::HmdMatrix34_t&, const vr::HmdMatrix34_t&) override {}
  void SetDisplayProjectionRaw(uint32_t, const vr::HmdRect2_t&, const vr::HmdRect2_t&) override {}
  void SetRecommendedRenderTargetSize(uint32_t, uint32_t, uint32_t) override {}
};

class MockDriverLog : public vr::IVRDriverLog {
 public:
  void Log(const char* msg) override {
    std::string s(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    Print("[driver] %s\n", s.c_str());
  }
};

class MockDriverManager : public vr::IVRDriverManager {
 public:
  uint32_t GetDriverCount() const override {
    return 1;
  }
  uint32_t GetDriverName(vr::DriverId_t, char* value, uint32_t size) override {
    if (size > 0) snprintf(value, size, "openglove");
    return 10;
  }
  vr::DriverHandle_t GetDriverHandle(const char*) override {
    return 1;
  }
  bool IsEnabled(vr::DriverId_t) const override {
    return true;
  }
};

class MockResources : public vr::IVRResources {
 public:
  uint32_t LoadSharedResource(const char*, char*, uint32_t) override {
    return 0;
  }
  uint32_t GetResourceFullPath(const char*, const char*, char* buffer, uint32_t size) override {
    if (size > 0) buffer[0] = 0;
    return 0;
  }
};

static MockDriverManager g_driverManager;
static MockResources g_resources;
static MockSettings g_settings;
static MockProperties g_properties;
static MockDriverInput g_input;
static MockServerDriverHost g_host;
static MockDriverLog g_log;

class MockDriverContext : public vr::IVRDriverContext {
 public:
  void* GetGenericInterface(const char* version, vr::EVRInitError* err) override {
    if (err) *err = vr::VRInitError_None;
    if (!strcmp(version, vr::IVRSettings_Version)) return &g_settings;
    if (!strcmp(version, vr::IVRProperties_Version)) return &g_properties;
    if (!strcmp(version, vr::IVRDriverInput_Version)) return &g_input;
    if (!strcmp(version, vr::IVRServerDriverHost_Version)) return &g_host;
    if (!strcmp(version, vr::IVRDriverLog_Version)) return &g_log;
    if (!strcmp(version, vr::IVRDriverManager_Version)) return &g_driverManager;
    if (!strcmp(version, vr::IVRResources_Version)) return &g_resources;
    Print("[host] driver asked for unsupported interface %s\n", version);
    if (err) *err = vr::VRInitError_Init_InterfaceNotFound;
    return nullptr;
  }
  vr::DriverHandle_t GetDriverHandle() override {
    return 1;
  }
};

static void PushEvent(const vr::VREvent_t& e) {
  std::lock_guard lock(g_stateMutex);
  g_eventQueue.push_back(e);
}

static void PrintSummary() {
  std::lock_guard lock(g_stateMutex);
  for (size_t i = 0; i < g_devices.size(); i++) {
    const Device& d = g_devices[i];
    std::ostringstream line;
    line << "[state] " << d.serial << " poses=" << d.poseUpdates << (d.lastPose.poseIsValid ? " (valid)" : " (invalid)");
    for (const Component& c : g_components) {
      if (c.device != d.serial) continue;
      if (c.kind == Component::Skeleton) {
        line << " skel=" << c.updates;
      } else if (c.kind == Component::Scalar && (c.name.find("/finger/") != std::string::npos || c.name == "/input/trigger/value" ||
                                                 c.name == "/input/thumbstick/x" || c.name == "/input/thumbstick/y")) {
        char buf[64];
        snprintf(buf, sizeof buf, " %s=%.2f", c.name.substr(7).c_str(), c.value);
        line << buf;
      } else if (c.kind == Component::Boolean && c.value != 0) {
        line << " [" << c.name.substr(7) << "]";
      }
    }
    Print("%s\n", line.str().c_str());
  }
}

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <driver root> [--set s.k=v]... [--seconds N] [--haptic-at S] [--reload-at S] [--set-later s.k=v]... [--expect-input]\n", argv[0]);
    return 2;
  }

  const std::string root = argv[1];
  double seconds = 5, hapticAt = -1, reloadAt = -1;
  bool expectInput = false, quiet = false;
  std::vector<std::string> sets, laterSets;
  for (int i = 2; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--set" && i + 1 < argc) sets.push_back(argv[++i]);
    else if (a == "--set-later" && i + 1 < argc) laterSets.push_back(argv[++i]);
    else if (a == "--seconds" && i + 1 < argc) seconds = atof(argv[++i]);
    else if (a == "--haptic-at" && i + 1 < argc) hapticAt = atof(argv[++i]);
    else if (a == "--reload-at" && i + 1 < argc) reloadAt = atof(argv[++i]);
    else if (a == "--expect-input") expectInput = true;
    else if (a == "--quiet") quiet = true;
    else if (a == "--held-controller") g_heldController = true;
    else if (a == "--pick-up-at" && i + 1 < argc) g_pickUpAt = atof(argv[++i]);
    else if (a == "--put-down-at" && i + 1 < argc) g_putDownAt = atof(argv[++i]);
    else {
      fprintf(stderr, "unknown argument %s\n", a.c_str());
      return 2;
    }
  }

  // default settings, like SteamVR loads them from the driver's resources
  {
    std::ifstream f(root + "/resources/settings/default.vrsettings");
    if (!f) {
      fprintf(stderr, "cannot read %s/resources/settings/default.vrsettings\n", root.c_str());
      return 2;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    g_settings.data = json::parse(StripJsonComments(ss.str()));
  }
  for (const auto& s : sets) g_settings.Apply(s);

  // never let the driver's overlay helper attach to a real SteamVR that may be running
  setenv("OPENGLOVES_DISABLE_OVERLAY", "1", 1);

  const std::string soPath = root + "/bin/linux64/driver_openglove.so";
  void* lib = dlopen(soPath.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    fprintf(stderr, "dlopen failed: %s\n", dlerror());
    return 1;
  }

  using Factory = void* (*)(const char*, int*);
  auto factory = reinterpret_cast<Factory>(dlsym(lib, "HmdDriverFactory"));
  if (!factory) {
    fprintf(stderr, "HmdDriverFactory not exported\n");
    return 1;
  }

  int rc = 0;
  auto* provider = static_cast<vr::IServerTrackedDeviceProvider*>(factory(vr::IServerTrackedDeviceProvider_Version, &rc));
  if (!provider) {
    fprintf(stderr, "factory returned null for %s\n", vr::IServerTrackedDeviceProvider_Version);
    return 1;
  }

  MockDriverContext context;
  const vr::EVRInitError initErr = provider->Init(&context);
  Print("[host] provider Init -> %d\n", initErr);
  if (initErr != vr::VRInitError_None) return 1;

  const auto start = Clock::now();
  auto nextSummary = start;
  bool hapticSent = false, reloadSent = false;

  while (true) {
    const double t = std::chrono::duration<double>(Clock::now() - start).count();
    if (t >= seconds) break;

    if (hapticAt >= 0 && !hapticSent && t >= hapticAt) {
      hapticSent = true;
      std::lock_guard lock(g_stateMutex);
      for (size_t i = 0; i < g_components.size(); i++) {
        if (g_components[i].kind != Component::Haptic) continue;
        vr::VREvent_t e{};
        e.eventType = vr::VREvent_Input_HapticVibration;
        e.data.hapticVibration.componentHandle = i + 1;
        e.data.hapticVibration.fDurationSeconds = 0.25f;
        e.data.hapticVibration.fFrequency = 160.0f;
        e.data.hapticVibration.fAmplitude = 0.8f;
        g_eventQueue.push_back(e);
        Print("[host] injected haptic event for %s\n", g_components[i].device.c_str());
      }
    }

    if (reloadAt >= 0 && !reloadSent && t >= reloadAt) {
      reloadSent = true;
      for (const auto& s : laterSets) g_settings.Apply(s);
      vr::VREvent_t e{};
      e.eventType = vr::VREvent_OtherSectionSettingChanged;
      PushEvent(e);
      Print("[host] injected settings-changed event\n");
    }

    provider->RunFrame();

    if (!quiet && Clock::now() >= nextSummary) {
      PrintSummary();
      nextSummary += std::chrono::milliseconds(1000);
    }

    std::this_thread::sleep_for(std::chrono::microseconds(11111));  // ~90 Hz
  }

  PrintSummary();

  bool ok = true;
  if (expectInput) {
    std::lock_guard lock(g_stateMutex);
    if (g_devices.empty()) ok = false;
    for (const Device& d : g_devices) {
      uint64_t skel = 0, inputs = 0;
      for (const Component& c : g_components) {
        if (c.device != d.serial) continue;
        if (c.kind == Component::Skeleton) skel += c.updates;
        if (c.kind == Component::Scalar || c.kind == Component::Boolean) inputs += c.updates;
      }
      // the driver pushes one skeleton update per motion range at startup; real data means many more
      if (skel < 10 || inputs == 0 || d.poseUpdates == 0) {
        Print("[check] FAIL %s: skeleton updates=%llu input updates=%llu pose updates=%llu\n", d.serial.c_str(), (unsigned long long)skel,
              (unsigned long long)inputs, (unsigned long long)d.poseUpdates);
        ok = false;
      } else {
        Print("[check] ok   %s: skeleton updates=%llu input updates=%llu pose updates=%llu\n", d.serial.c_str(), (unsigned long long)skel,
              (unsigned long long)inputs, (unsigned long long)d.poseUpdates);
      }
    }
  }

  // shutdown like vrserver: deactivate devices, then Cleanup
  g_exiting = true;
  Print("[host] shutting down\n");
  for (Device& d : g_devices) d.driver->Deactivate();
  provider->Cleanup();
  Print("[host] done\n");

  // Note: like vrserver we don't dlclose while driver threads might linger.
  return ok ? 0 : 1;
}
