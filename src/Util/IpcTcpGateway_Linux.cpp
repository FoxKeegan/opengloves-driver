#include "Util/IpcTcpGateway_Linux.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "DriverLog.h"

namespace {
  constexpr size_t c_maxHeader = 128;
  const std::string c_allowedPrefix = "vrapplication/";

  struct Relay {
    int tcpFd;
    int unixFd = -1;  // -1 until the header line has been received
    std::string header;
    std::string pending;  // bytes received with the header, or not yet accepted by the unix socket
  };

  int ConnectAbstract(const std::string& name) {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const size_t length = std::min(name.length(), sizeof(addr.sun_path) - 1);
    memcpy(addr.sun_path + 1, name.data(), length);

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + length)) != 0) {
      close(fd);
      return -1;
    }
    return fd;
  }

  bool ValidName(const std::string& name) {
    if (name.rfind(c_allowedPrefix, 0) != 0) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '_' || c == '-'; });
  }

  bool SendAll(int fd, const char* data, size_t length) {
    while (length > 0) {
      const ssize_t n = send(fd, data, length, MSG_NOSIGNAL);
      if (n < 0) {
        if (errno == EINTR) continue;
        return false;
      }
      data += n;
      length -= static_cast<size_t>(n);
    }
    return true;
  }
}  // namespace

void IpcTcpGateway::Start() {
  int port = c_defaultPort;
  if (const char* env = std::getenv("OPENGLOVES_TCP_PORT")) port = std::atoi(env);
  if (port <= 0) {
    DriverLog("TCP gateway for Wine/Proton programs disabled");
    return;
  }

  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return;

  const int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(fd, 8) != 0) {
    DriverLog("TCP gateway could not listen on 127.0.0.1:%d: %s (Proton game mods won't reach the driver)", port, strerror(errno));
    close(fd);
    return;
  }

  DriverLog("TCP gateway for Wine/Proton programs listening on 127.0.0.1:%d", port);
  running_ = true;
  thread_ = std::thread(&IpcTcpGateway::Run, this, fd);
}

void IpcTcpGateway::Stop() {
  if (running_.exchange(false) && thread_.joinable()) thread_.join();
}

void IpcTcpGateway::Run(const int listenFd) {
  std::vector<Relay> relays;
  std::vector<pollfd> fds;

  auto closeRelay = [](Relay& r) {
    close(r.tcpFd);
    if (r.unixFd >= 0) close(r.unixFd);
  };

  while (running_) {
    fds.clear();
    fds.push_back({listenFd, POLLIN, 0});
    for (const Relay& r : relays) fds.push_back({r.tcpFd, POLLIN, 0});

    const int ready = poll(fds.data(), fds.size(), 100);
    if (ready <= 0) continue;

    for (size_t i = relays.size(); i-- > 0;) {
      const short revents = fds[i + 1].revents;
      if (revents == 0) continue;
      Relay& r = relays[i];

      bool keep = true;
      char buffer[1024];
      const ssize_t n = recv(r.tcpFd, buffer, sizeof buffer, 0);
      if (n <= 0) {
        keep = n < 0 && (errno == EINTR || errno == EAGAIN);
      } else if (r.unixFd < 0) {
        r.header.append(buffer, static_cast<size_t>(n));
        if (const size_t newline = r.header.find('\n'); newline != std::string::npos) {
          std::string name = r.header.substr(0, newline);
          if (!name.empty() && name.back() == '\r') name.pop_back();
          r.pending = r.header.substr(newline + 1);

          if (!ValidName(name)) {
            DriverLog("TCP gateway: rejected endpoint name");
            keep = false;
          } else if ((r.unixFd = ConnectAbstract(name)) < 0) {
            DriverLog("TCP gateway: endpoint @%s is not available", name.c_str());
            keep = false;
          } else {
            DriverLog("TCP gateway: relaying a connection to @%s", name.c_str());
            keep = r.pending.empty() || SendAll(r.unixFd, r.pending.data(), r.pending.size());
            r.pending.clear();
          }
        } else if (r.header.size() > c_maxHeader) {
          keep = false;
        }
      } else {
        keep = SendAll(r.unixFd, buffer, static_cast<size_t>(n));
      }

      if (!keep) {
        closeRelay(r);
        relays.erase(relays.begin() + static_cast<std::ptrdiff_t>(i));
      }
    }

    if (fds[0].revents & POLLIN) {
      const int client = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
      if (client >= 0) {
        const int one = 1;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        relays.push_back({client});
      }
    }
  }

  for (Relay& r : relays) closeRelay(r);
  close(listenFd);
}
