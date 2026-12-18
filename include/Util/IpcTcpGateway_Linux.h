#pragma once

#include <atomic>
#include <thread>

// Relays TCP connections on 127.0.0.1 to the driver's abstract unix sockets.
//
// Windows programs running under Wine/Proton (game mods sending force feedback) can't reach abstract unix sockets,
// but they can reach localhost TCP. tools/proton-bridge (a Windows exe running in the game's prefix) hosts the
// usual \\.\pipe\vrapplication\... named pipes and forwards each connection here.
//
// Protocol: the client sends the endpoint name terminated by '\n' (e.g. "vrapplication/ffb/curl/right\n"),
// then the raw bytes it would have written to the named pipe. Only names under "vrapplication/" are accepted.
class IpcTcpGateway {
 public:
  static constexpr int c_defaultPort = 52062;  // override with OPENGLOVES_TCP_PORT, 0 disables

  void Start();
  void Stop();

 private:
  void Run(int listenFd);

  std::atomic<bool> running_ = false;
  std::thread thread_;
};
