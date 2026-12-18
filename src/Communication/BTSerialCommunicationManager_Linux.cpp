// Bluetooth Classic (SPP / RFCOMM) communication on Linux through BlueZ kernel sockets.
//
// The glove must be paired first (e.g. through the desktop Bluetooth settings or `bluetoothctl pair <addr>`), the same
// requirement as on Windows. The bluez development headers are not needed: the handful of definitions used are
// declared below.
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <regex>
#include <utility>

#include "Communication/BTSerialCommunicationManager.h"
#include "Communication/BluezDevices_Linux.h"
#include "DriverLog.h"

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif

namespace {
  constexpr int c_btprotoRfcomm = 3;

  struct __attribute__((packed)) BdAddr {
    uint8_t b[6];  // little endian: b[0] is the last byte of "AA:BB:CC:DD:EE:FF"
  };

  struct SockAddrRc {
    sa_family_t rc_family;
    BdAddr rc_bdaddr;
    uint8_t rc_channel;
  };

  constexpr int c_connectTimeoutMs = 10000;
  constexpr int c_receivePollMs = 50;
  // the firmware streams continuously; this long without a byte means the link is gone
  constexpr auto c_receiveSilenceTimeout = std::chrono::seconds(5);

  bool IsBluetoothAddress(const std::string& s) {
    static const std::regex re("^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$");
    return std::regex_match(s, re);
  }

  bool ParseAddress(const std::string& s, BdAddr& out) {
    unsigned int bytes[6];
    if (sscanf(s.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x", &bytes[5], &bytes[4], &bytes[3], &bytes[2], &bytes[1], &bytes[0]) != 6) return false;
    for (int i = 0; i < 6; i++) out.b[i] = static_cast<uint8_t>(bytes[i]);
    return true;
  }
}  // namespace

BTSerialCommunicationManager::BTSerialCommunicationManager(
    const VRCommunicationConfiguration& configuration, std::unique_ptr<EncodingManager> encodingManager)
    : CommunicationManager(configuration, std::move(encodingManager)),
      btSerialConfiguration_(std::get<VRCommunicationBTSerialConfiguration>(configuration.configuration)) {}

bool BTSerialCommunicationManager::IsConnected() {
  return isConnected_;
}

bool BTSerialCommunicationManager::Connect() {
  isConnected_ = false;

  std::string address;
  if (!GetPairedDeviceBtAddress(address) || !ConnectToDevice(address)) {
    return false;
  }

  readBuffer_.clear();
  lastLoggedError_.clear();
  isConnected_ = true;
  LogMessage("Connected to bluetooth");
  return true;
}

bool BTSerialCommunicationManager::DisconnectFromDevice() {
  const int fd = btClientSocket_.exchange(-1);
  if (fd >= 0) {
    shutdown(fd, SHUT_RDWR);
    close(fd);
  }

  isConnected_ = false;
  LogMessage("Disconnected from socket successfully");
  return true;
}

bool BTSerialCommunicationManager::GetPairedDeviceBtAddress(std::string& address) {
  // A plain address in the settings skips the lookup (and works without D-Bus).
  if (IsBluetoothAddress(btSerialConfiguration_.name)) {
    address = btSerialConfiguration_.name;
    return true;
  }

  std::vector<BluezDevice> devices;
  std::string error;
  if (!GetBluezDevices(devices, error)) {
    LogError(("Could not list bluetooth devices: " + error).c_str());
    return false;
  }

  bool foundUnpaired = false;
  for (const BluezDevice& device : devices) {
    if (device.name != btSerialConfiguration_.name && device.alias != btSerialConfiguration_.name) continue;

    if (device.paired) {
      address = device.address;
      DriverLog("Bluetooth Device found: %s (%s)", btSerialConfiguration_.name.c_str(), address.c_str());
      return true;
    }
    foundUnpaired = true;
  }

  LogError(
      foundUnpaired ? "This Bluetooth Device is not paired. Please pair with it first"
                    : "Could not find paired Bluetooth Device (pair it in your Bluetooth settings first)");
  return false;
}

int BTSerialCommunicationManager::TryConnectChannel(const std::string& address, const int channel) {
  const int fd = socket(AF_BLUETOOTH, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, c_btprotoRfcomm);
  if (fd < 0) {
    errno = errno ? errno : EAFNOSUPPORT;
    return -1;
  }

  SockAddrRc addr{};
  addr.rc_family = AF_BLUETOOTH;
  addr.rc_channel = static_cast<uint8_t>(channel);
  ParseAddress(address, addr.rc_bdaddr);

  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 && errno != EINPROGRESS) {
    const int err = errno;
    close(fd);
    errno = err;
    return -1;
  }

  // wait for the connection, staying responsive to shutdown
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(c_connectTimeoutMs);
  while (threadActive_ && std::chrono::steady_clock::now() < deadline) {
    pollfd pfd{fd, POLLOUT, 0};
    const int ready = poll(&pfd, 1, 100);
    if (ready < 0 && errno != EINTR) break;
    if (ready <= 0) continue;

    int soError = 0;
    socklen_t len = sizeof soError;
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &soError, &len);
    if (soError == 0) return fd;

    close(fd);
    errno = soError;
    return -1;
  }

  close(fd);
  errno = ETIMEDOUT;
  return -1;
}

bool BTSerialCommunicationManager::ConnectToDevice(const std::string& address) {
  int fd = -1;

  if (btSerialConfiguration_.channel > 0) {
    fd = TryConnectChannel(address, btSerialConfiguration_.channel);
  } else {
    // ESP32 BluetoothSerial registers its SPP server on channel 1, but probe the rest in case another stack is used.
    // A wrong channel is refused immediately; any other error means the device itself is unreachable.
    for (int channel = 1; channel <= 30 && threadActive_; channel++) {
      fd = TryConnectChannel(address, channel);
      if (fd >= 0) {
        if (channel != 1) DriverLog("Bluetooth device %s accepted RFCOMM channel %d", address.c_str(), channel);
        break;
      }
      if (errno != ECONNREFUSED) break;
    }
  }

  if (fd < 0) {
    LogError("Could not connect socket to Bluetooth Device");
    return false;
  }

  btClientSocket_ = fd;
  return true;
}

bool BTSerialCommunicationManager::ReceiveNextPacket(std::string& buff) {
  auto lastData = std::chrono::steady_clock::now();

  while (threadActive_) {
    if (const size_t newline = readBuffer_.find('\n'); newline != std::string::npos) {
      std::string line = readBuffer_.substr(0, newline);
      readBuffer_.erase(0, newline + 1);

      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;

      buff += line;
      return true;
    }

    pollfd pfd{btClientSocket_, POLLIN, 0};
    const int ready = poll(&pfd, 1, c_receivePollMs);
    if (ready < 0 && errno != EINTR) {
      LogError("Socket error while receiving data over Bluetooth");
      return false;
    }

    if (ready <= 0) {
      if (std::chrono::steady_clock::now() - lastData > c_receiveSilenceTimeout) {
        errno = ETIMEDOUT;
        LogError("No data received over Bluetooth");
        return false;
      }
      continue;
    }

    char chunk[256];
    const ssize_t n = recv(btClientSocket_, chunk, sizeof chunk, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
    if (n <= 0) {
      if (n == 0) errno = ECONNRESET;
      LogError("Socket error while receiving data over Bluetooth");
      return false;
    }

    lastData = std::chrono::steady_clock::now();
    readBuffer_.append(chunk, static_cast<size_t>(n));
    if (readBuffer_.size() > 4096) readBuffer_.clear();
  }

  return false;
}

bool BTSerialCommunicationManager::SendMessageToDevice() {
  size_t sent = 0;
  int attempts = 0;
  while (sent < writeString_.length()) {
    const ssize_t n = send(btClientSocket_, writeString_.data() + sent, writeString_.length() - sent, MSG_NOSIGNAL);
    if (n >= 0) {
      sent += static_cast<size_t>(n);
      continue;
    }
    if ((errno == EAGAIN || errno == EINTR) && attempts++ < 5) {
      pollfd pfd{btClientSocket_, POLLOUT, 0};
      poll(&pfd, 1, 10);
      continue;
    }

    // the receive side will notice the dead link and reconnect
    LogError("Sending to Bluetooth Device failed");
    return false;
  }

  return true;
}

void BTSerialCommunicationManager::LogError(const char* message) {
  // only log a given error once in a row, Connect() is retried every second while the glove is off
  const std::string text = std::string(message) + " - Error: " + strerror(errno);
  if (text == lastLoggedError_) return;
  lastLoggedError_ = text;

  DriverLog("%s (%s)", text.c_str(), btSerialConfiguration_.name.c_str());
}

void BTSerialCommunicationManager::LogMessage(const char* message) {
  DriverLog("%s (%s)", message, btSerialConfiguration_.name.c_str());
}
