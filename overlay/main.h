#pragma once
#ifdef _WIN32
#include <Windows.h>
#endif
#include <openvr.h>

#include <string>

struct ControllerPipeData {
  short controllerId;
};

class PipeHelper {
 public:
  PipeHelper(const std::string& pipeName);

  bool SendPipe(const ControllerPipeData& data);

  void WaitCreatePipe();

  void ClosePipe();

 private:
  std::string pipeName_;
#ifdef _WIN32
  HANDLE pipeHandle_;
#else
  int socketFd_;
#endif
};