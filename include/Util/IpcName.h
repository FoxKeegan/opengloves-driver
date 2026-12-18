#pragma once

#include <string>

// Windows named pipe names are kept as the canonical names throughout the codebase so that the Windows and
// Linux builds share the same logic. On Linux they are mapped onto abstract unix domain socket names:
//
//   \\.\pipe\vrapplication\ffb\curl\right  ->  "\0vrapplication/ffb/curl/right"  (shown as @vrapplication/ffb/curl/right)
//
// Abstract sockets have no filesystem presence, so they work across the Steam Linux Runtime container boundary
// (vrserver runs inside pressure-vessel, which shares the host network namespace) and need no cleanup.
inline std::string PipeNameToIpcName(const std::string& pipeName) {
  static const std::string prefix = R"(\\.\pipe\)";
  std::string name = pipeName.rfind(prefix, 0) == 0 ? pipeName.substr(prefix.length()) : pipeName;
  for (char& c : name)
    if (c == '\\') c = '/';
  return name;
}
