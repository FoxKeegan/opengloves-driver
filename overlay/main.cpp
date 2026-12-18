#include "main.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <thread>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstddef>

#include "Util/IpcName.h"
#endif

std::atomic<bool> appActive = true;

const std::string ourManufacturer = "LucidVR";

#ifdef _WIN32
std::string GetLastErrorAsString() {
  const DWORD errorMessageId = ::GetLastError();
  if (errorMessageId == 0) {
    return std::string();
  }

  LPSTR messageBuffer = nullptr;

  const size_t size = FormatMessageA(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr,
      errorMessageId,
      MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
      reinterpret_cast<LPSTR>(&messageBuffer),
      0,
      nullptr);

  std::string message(messageBuffer, size);

  LocalFree(messageBuffer);

  return message;
}
#endif

void DiscoverControllerThread(const vr::ETrackedControllerRole role) {
  std::string pipeName;

  if (role == vr::ETrackedControllerRole::TrackedControllerRole_LeftHand) {
    pipeName = R"(\\.\pipe\vrapplication\discovery\left)";
  } else {
    pipeName = R"(\\.\pipe\vrapplication\discovery\right)";
  }

  const auto pipeHelper = std::make_unique<PipeHelper>(pipeName);
  pipeHelper->WaitCreatePipe();

  short controllerId = -1;

  while (appActive) {
    for (short i = 1; i < vr::k_unMaxTrackedDeviceCount; i++) {
      char thisManufacturer[1024];

      vr::VRSystem()->GetStringTrackedDeviceProperty(
          i, vr::ETrackedDeviceProperty::Prop_ManufacturerName_String, thisManufacturer, sizeof thisManufacturer);

      std::string sThisManufacturer(thisManufacturer);
      if (ourManufacturer == sThisManufacturer) continue;

      const int32_t controllerHint = vr::VRSystem()->GetInt32TrackedDeviceProperty(i, vr::ETrackedDeviceProperty::Prop_ControllerRoleHint_Int32);
      if (controllerHint == role) {
        controllerId = i;
        break;
      }

      const int controllerType = vr::VRSystem()->GetInt32TrackedDeviceProperty(i, vr::ETrackedDeviceProperty::Prop_DeviceClass_Int32);
      const short deviceRole = vr::VRSystem()->GetControllerRoleForTrackedDeviceIndex(i);

      if ((controllerType == vr::ETrackedDeviceClass::TrackedDeviceClass_GenericTracker ||
           controllerType == vr::ETrackedDeviceClass::TrackedDeviceClass_Controller) &&
          role == deviceRole) {
        controllerId = i;
      }
    }

    while (!pipeHelper->SendPipe({controllerId})) pipeHelper->WaitCreatePipe();

    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  }
}

#ifdef _WIN32
int APIENTRY WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPTSTR lpCmdLine, int nCmdShow) {
#else
int main() {
#endif
  vr::EVRInitError error;
  VR_Init(&error, vr::VRApplication_Background);

  // The driver starts us while vrserver is still initialising, so it may refuse us for a while: until it is ready,
  // and with wireless headsets (ALVR, Quest Link, ...) until the headset connects, which can take minutes.
  // Keep waiting while vrserver is up; give up only once it has been unreachable for a minute.
  int secondsWithoutServer = 0;
  while (error != vr::EVRInitError::VRInitError_None && secondsWithoutServer < 60) {
    vr::VR_Shutdown();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    VR_Init(&error, vr::VRApplication_Background);
    if (error == vr::EVRInitError::VRInitError_Init_NoServerForBackgroundApp) secondsWithoutServer += 2;
    else secondsWithoutServer = 0;
  }

  if (error == vr::EVRInitError::VRInitError_None) {
    auto leftControllerThread = std::thread(&DiscoverControllerThread, vr::ETrackedControllerRole::TrackedControllerRole_LeftHand);

    auto rightControllerThread = std::thread(&DiscoverControllerThread, vr::ETrackedControllerRole::TrackedControllerRole_RightHand);

    while (appActive) {
      vr::VREvent_t event{};
      while (vr::VRSystem() && vr::VRSystem()->PollNextEvent(&event, sizeof event)) {
        switch (event.eventType) {
          case vr::VREvent_Quit:

            appActive = false;
            vr::VRSystem()->AcknowledgeQuit_Exiting();

            leftControllerThread.join();
            rightControllerThread.join();
            vr::VR_Shutdown();
            return 0;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
  } else {
    vr::VR_Shutdown();
  }
  return 0;
}

#ifdef _WIN32
PipeHelper::PipeHelper(const std::string& pipeName) : pipeName_(pipeName), pipeHandle_(nullptr){};

void PipeHelper::WaitCreatePipe() {
  while (appActive) {
    pipeHandle_ = CreateFile(
        pipeName_.c_str(),             // pipe name
        GENERIC_READ | GENERIC_WRITE,  // read and write access
        0,                             // no sharing
        nullptr,                       // default security attributes
        OPEN_EXISTING,                 // opens existing pipe
        0,                             // default attributes
        nullptr);                      // no template file

    if (pipeHandle_ != INVALID_HANDLE_VALUE) break;

    WaitNamedPipe(pipeName_.c_str(), 1000);
  }
}

bool PipeHelper::SendPipe(const ControllerPipeData& data) {
  DWORD dwWritten;

  bool success = WriteFile(pipeHandle_, &data, sizeof(ControllerPipeData), &dwWritten, nullptr);

  return success;
}

void PipeHelper::ClosePipe() {
  CloseHandle(pipeHandle_);
}
#else
// Linux: the driver listens on an abstract unix socket named after the Windows pipe (see Util/IpcName.h)

PipeHelper::PipeHelper(const std::string& pipeName) : pipeName_(PipeNameToIpcName(pipeName)), socketFd_(-1){};

void PipeHelper::WaitCreatePipe() {
  ClosePipe();

  while (appActive) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0) {
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      const size_t nameLength = std::min(pipeName_.length(), sizeof(addr.sun_path) - 1);
      memcpy(addr.sun_path + 1, pipeName_.data(), nameLength);

      if (connect(fd, reinterpret_cast<sockaddr*>(&addr), static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + nameLength)) == 0) {
        socketFd_ = fd;
        return;
      }
      close(fd);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
  }
}

bool PipeHelper::SendPipe(const ControllerPipeData& data) {
  if (socketFd_ < 0) return false;
  return send(socketFd_, &data, sizeof(ControllerPipeData), MSG_NOSIGNAL) == static_cast<ssize_t>(sizeof(ControllerPipeData));
}

void PipeHelper::ClosePipe() {
  if (socketFd_ >= 0) close(socketFd_);
  socketFd_ = -1;
}
#endif
