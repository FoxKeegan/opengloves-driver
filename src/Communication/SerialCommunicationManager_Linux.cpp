#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include "Communication/SerialCommunicationManager.h"
#include "DriverLog.h"

// Defined in SerialBaud_Linux.cpp (needs <asm/termbits.h>, which clashes with <termios.h>)
extern bool SetArbitraryBaudRate(int fd, int baudRate);

static const int c_serialPollTimeoutMs = 50;

static speed_t BaudRateToSpeed(const int baudRate) {
  switch (baudRate) {
    case 9600: return B9600;
    case 19200: return B19200;
    case 38400: return B38400;
    case 57600: return B57600;
    case 115200: return B115200;
    case 230400: return B230400;
    case 460800: return B460800;
    case 500000: return B500000;
    case 576000: return B576000;
    case 921600: return B921600;
    case 1000000: return B1000000;
    case 1152000: return B1152000;
    case 1500000: return B1500000;
    case 2000000: return B2000000;
    default: return 0;
  }
}

SerialCommunicationManager::SerialCommunicationManager(
    const VRCommunicationConfiguration& configuration, std::unique_ptr<EncodingManager> encodingManager)
    : CommunicationManager(configuration, std::move(encodingManager)),
      serialConfiguration_(std::get<VRCommunicationSerialConfiguration>(configuration.configuration)),
      isConnected_(false),
      fd_(-1),
      lastErrno_(0) {}

bool SerialCommunicationManager::IsConnected() {
  return isConnected_;
}

bool SerialCommunicationManager::ConfigurePort() {
  termios tty{};
  if (tcgetattr(fd_, &tty) != 0) {
    LogError("Failed to get current port parameters");
    return false;
  }

  // raw 8N1, no flow control, ignore modem control lines, enable receiver
  cfmakeraw(&tty);
  tty.c_cflag &= ~(PARENB | CSTOPB | CSIZE | CRTSCTS);
  tty.c_cflag |= CS8 | CLOCAL | CREAD | HUPCL;
  tty.c_iflag &= ~(IXON | IXOFF | IXANY);

  // reads are driven by poll(), so make read() return whatever is available
  tty.c_cc[VMIN] = 0;
  tty.c_cc[VTIME] = 0;

  const speed_t speed = BaudRateToSpeed(serialConfiguration_.baudRate);
  if (speed != 0) {
    cfsetispeed(&tty, speed);
    cfsetospeed(&tty, speed);
  }

  if (tcsetattr(fd_, TCSANOW, &tty) != 0) {
    LogError("Failed to set serial parameters");
    return false;
  }

  if (speed == 0 && !SetArbitraryBaudRate(fd_, serialConfiguration_.baudRate)) {
    LogError("Failed to set non-standard baud rate");
    return false;
  }

  // Assert DTR (Windows: DTR_CONTROL_ENABLE). This resets most Arduino-style boards on connection.
  int modemBits = TIOCM_DTR;
  ioctl(fd_, TIOCMBIS, &modemBits);

  return true;
}

bool SerialCommunicationManager::Connect() {
  isConnected_ = false;

  const int fd = open(serialConfiguration_.port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    LogError(errno == EACCES ? "Permission denied opening port (is your user in the 'dialout' group?)" : "Received error connecting to port");
    return false;
  }
  fd_ = fd;

  // equivalent of the Windows share mode 0: nobody else may open the port while we hold it
  if (ioctl(fd_, TIOCEXCL) != 0) LogError("Could not get exclusive access to port");

  if (!ConfigurePort()) {
    ioctl(fd_, TIOCNXCL);
    close(fd_);
    fd_ = -1;
    return false;
  }

  PurgeBuffer();
  readBuffer_.clear();

  if (!threadActive_) {
    ioctl(fd_, TIOCNXCL);
    close(fd_);
    fd_ = -1;
    return false;
  }

  isConnected_ = true;
  lastErrno_ = 0;
  LogMessage("Successfully connected to device");

  return true;
}

void SerialCommunicationManager::PrepareDisconnection() {
  // Reads are poll()-based with a short timeout and check threadActive_, so there is nothing to cancel.
}

bool SerialCommunicationManager::DisconnectFromDevice() {
  const int fd = fd_.exchange(-1);
  // Drop exclusive mode first: some ttys (ptys, ports another process keeps open) keep the flag after we close, and our
  // own reconnect, e.g. after a settings change, would then fail with EBUSY.
  if (fd >= 0) ioctl(fd, TIOCNXCL);
  if (fd >= 0 && close(fd) != 0) {
    LogError("Error disconnecting from device");
  }

  isConnected_ = false;
  LogMessage("Successfully disconnected from device");
  return true;
}

bool SerialCommunicationManager::ReceiveNextPacket(std::string& buff) {
  while (threadActive_) {
    // complete line already buffered?
    if (const size_t newline = readBuffer_.find('\n'); newline != std::string::npos) {
      std::string line = readBuffer_.substr(0, newline);
      readBuffer_.erase(0, newline + 1);

      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) continue;  // the Windows implementation also skips empty lines

      buff += line;
      return true;
    }

    pollfd pfd{fd_, POLLIN, 0};
    const int ready = poll(&pfd, 1, c_serialPollTimeoutMs);
    if (ready < 0) {
      if (errno == EINTR) continue;
      LogError("Error waiting for data");
      return false;
    }
    if (ready == 0) continue;

    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
      errno = EIO;
      LogError("Device disconnected");
      return false;
    }

    char chunk[256];
    const ssize_t n = read(fd_, chunk, sizeof chunk);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      LogError("Error reading from port");
      return false;
    }
    if (n == 0) {
      // a tty returning 0 after poll() said readable means hang-up (e.g. the board was unplugged)
      errno = EIO;
      LogError("Device disconnected");
      return false;
    }

    readBuffer_.append(chunk, static_cast<size_t>(n));

    // Guard against a device that never sends a newline
    if (readBuffer_.size() > 4096) readBuffer_.clear();
  }

  return false;
}

bool SerialCommunicationManager::SendMessageToDevice() {
  size_t written = 0;
  while (written < writeString_.length()) {
    const ssize_t n = write(fd_, writeString_.data() + written, writeString_.length() - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN) {
        pollfd pfd{fd_, POLLOUT, 0};
        if (poll(&pfd, 1, c_serialPollTimeoutMs) > 0) continue;
      }
      LogError("Error writing to port");
      return false;
    }
    written += static_cast<size_t>(n);
  }

  return true;
}

bool SerialCommunicationManager::PurgeBuffer() const {
  return tcflush(fd_, TCIOFLUSH) == 0;
}

void SerialCommunicationManager::LogError(const char* message) {
  // only log each distinct error once, so a missing port doesn't spam the log every second
  const int thisErrno = errno;
  if (thisErrno == lastErrno_) return;

  lastErrno_ = thisErrno;
  DriverLog("%s (%s) - Error: %s", message, serialConfiguration_.port.c_str(), strerror(thisErrno));
}

void SerialCommunicationManager::LogMessage(const char* message) {
  DriverLog("%s (%s)", message, serialConfiguration_.port.c_str());
}
