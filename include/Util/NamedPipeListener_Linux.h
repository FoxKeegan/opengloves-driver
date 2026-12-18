#pragma once

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "DriverLog.h"
#include "Util/IpcName.h"

// Linux replacement for the Win32 named pipe listener.
//
// Listens on an abstract SOCK_STREAM unix socket. Every client may send any number of messages; each message is
// exactly sizeof(T) bytes (the same raw struct a Windows client would WriteFile() into the pipe). Several clients
// may be connected at once, frames are reassembled per client so partial writes are handled.

static const int c_namedPipePollMs = 50;

class IListener {
 public:
  virtual ~IListener() = default;
  virtual bool StartListening() = 0;
  virtual void StopListening() = 0;
};

template <typename T>
class NamedPipeListener : public IListener {
 public:
  explicit NamedPipeListener(std::string pipeName, const std::function<void(T*)>& callback)
      : pipeName_(std::move(pipeName)), ipcName_(PipeNameToIpcName(pipeName_)), callback_(callback), threadActive_(false) {}

  ~NamedPipeListener() override {
    StopListening();
  }

  bool StartListening() override {
    if (threadActive_.exchange(true)) return false;  // already running

    thread_ = std::thread(&NamedPipeListener<T>::ListenerThread, this);
    return true;
  }

  void StopListening() override {
    if (threadActive_.exchange(false)) thread_.join();
  }

  bool IsConnected() const {
    return threadActive_;
  }

  void LogError(const char* error) const {
    DriverLog("%s (@%s) - Error: %s", error, ipcName_.c_str(), strerror(errno));
  }

  void LogMessage(const char* message) const {
    DriverLog("%s (@%s)", message, ipcName_.c_str());
  }

 private:
  struct Client {
    int fd;
    std::vector<char> buffer;
  };

  int CreateListenSocket() const {
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
      LogError("Failed to create socket");
      return -1;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    // abstract namespace: sun_path[0] == '\0'
    const size_t nameLength = std::min(ipcName_.length(), sizeof(addr.sun_path) - 1);
    memcpy(addr.sun_path + 1, ipcName_.data(), nameLength);
    const auto addrLength = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + nameLength);

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), addrLength) != 0) {
      LogError("Failed to bind socket (is another instance of the driver running?)");
      close(fd);
      return -1;
    }

    if (listen(fd, 8) != 0) {
      LogError("Failed to listen on socket");
      close(fd);
      return -1;
    }

    return fd;
  }

  // returns false if the client should be dropped
  bool ReadFromClient(Client& client) {
    char chunk[sizeof(T) * 8];
    bool keep = true;
    while (true) {
      const ssize_t n = recv(client.fd, chunk, sizeof chunk, 0);
      if (n > 0) {
        client.buffer.insert(client.buffer.end(), chunk, chunk + n);
        continue;
      }
      if (n == 0) {
        // orderly shutdown; clients commonly connect, write one message and close, so still dispatch what we got
        keep = false;
        break;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      LogError("Failed to read from client");
      keep = false;
      break;
    }

    DispatchFrames(client);
    return keep;
  }

  void DispatchFrames(Client& client) {
    size_t offset = 0;
    while (client.buffer.size() - offset >= sizeof(T)) {
      alignas(T) char message[sizeof(T)];
      memcpy(message, client.buffer.data() + offset, sizeof(T));
      callback_(reinterpret_cast<T*>(message));
      offset += sizeof(T);
    }
    client.buffer.erase(client.buffer.begin(), client.buffer.begin() + static_cast<std::ptrdiff_t>(offset));
  }

  void ListenerThread() {
    int listenFd = -1;
    // retry binding: a previous vrserver instance may still be shutting down
    while (threadActive_ && (listenFd = CreateListenSocket()) < 0) std::this_thread::sleep_for(std::chrono::seconds(1));
    if (listenFd < 0) return;

    LogMessage("Listening for connections");

    std::vector<Client> clients;
    std::vector<pollfd> pollFds;

    while (threadActive_) {
      pollFds.clear();
      pollFds.push_back({listenFd, POLLIN, 0});
      for (const Client& client : clients) pollFds.push_back({client.fd, POLLIN, 0});

      const int ready = poll(pollFds.data(), pollFds.size(), c_namedPipePollMs);
      if (ready < 0) {
        if (errno == EINTR) continue;
        LogError("poll failed");
        break;
      }
      if (ready == 0) continue;

      // existing clients first (indices in pollFds are offset by one)
      for (size_t i = clients.size(); i-- > 0;) {
        const short revents = pollFds[i + 1].revents;
        if (revents == 0) continue;

        bool keep = true;
        if (revents & POLLIN) keep = ReadFromClient(clients[i]);
        if (revents & (POLLERR | POLLNVAL)) keep = false;
        else if ((revents & POLLHUP) && !(revents & POLLIN)) keep = false;

        if (!keep) {
          close(clients[i].fd);
          clients.erase(clients.begin() + static_cast<std::ptrdiff_t>(i));
        }
      }

      if (pollFds[0].revents & POLLIN) {
        int clientFd;
        while ((clientFd = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)) >= 0) {
          // read straight away: one-shot clients have often already written (and closed)
          Client client{clientFd, {}};
          if (ReadFromClient(client)) clients.push_back(std::move(client));
          else close(clientFd);
        }
      }
    }

    for (const Client& client : clients) close(client.fd);
    close(listenFd);
  }

  const std::string pipeName_;
  const std::string ipcName_;

  std::function<void(T*)> callback_;

  std::atomic<bool> threadActive_;
  std::thread thread_;
};
