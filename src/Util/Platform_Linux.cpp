#include <dlfcn.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "DriverLog.h"
#include "Util/Platform.h"

namespace {
  // Any symbol inside this shared object will do for dladdr().
  void DriverPathAnchor() {}

  void CloseFdsFrom(const int first) {
#ifdef SYS_close_range
    if (syscall(SYS_close_range, first, ~0U, 0) == 0) return;
#endif
    const long maxFd = sysconf(_SC_OPEN_MAX);
    for (long fd = first; fd < (maxFd > 0 ? maxFd : 4096); fd++) close(static_cast<int>(fd));
  }
}  // namespace

std::string GetDriverPath() {
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(&DriverPathAnchor), &info) == 0 || info.dli_fname == nullptr) {
    DriverLog("dladdr failed, could not determine driver path");
    return std::string();
  }

  // <driver root>/bin/linux64/driver_openglove.so -> <driver root>
  std::string path(info.dli_fname);
  path = path.substr(0, path.find_last_of('/'));  // strip file name

  const std::string unwanted = "/bin/linux64";
  if (const size_t pos = path.rfind(unwanted); pos != std::string::npos && pos + unwanted.length() == path.length()) path.erase(pos);

  return path;
}

std::string GetDriverResourcePath(const std::string& relativePath) {
  return GetDriverPath() + "/" + relativePath;
}

std::string GetOverlayExecutablePath() {
  return GetDriverPath() + "/bin/linux64/openglove_overlay";
}

std::string GetLastErrorAsString() {
  if (errno == 0) return std::string();
  return std::string(strerror(errno));
}

// Double-fork so that the helper is re-parented to init and never becomes a zombie of vrserver.
// A CLOEXEC pipe reports exec() failures back to us.
bool CreateBackgroundProcess(const std::string& path) {
  int errorPipe[2];
  if (pipe2(errorPipe, O_CLOEXEC) != 0) return false;

  const pid_t child = fork();
  if (child < 0) {
    close(errorPipe[0]);
    close(errorPipe[1]);
    return false;
  }

  if (child == 0) {
    // Only async-signal-safe calls from here on.
    setsid();
    const pid_t grandchild = fork();
    if (grandchild != 0) _exit(grandchild < 0 ? 1 : 0);

    // keep the error pipe on fd 3, close everything else vrserver had open
    close(errorPipe[0]);
    if (errorPipe[1] != 3) {
      dup3(errorPipe[1], 3, O_CLOEXEC);
    }
    CloseFdsFrom(4);

    const int devNull = open("/dev/null", O_RDWR);
    if (devNull >= 0) {
      dup2(devNull, STDIN_FILENO);
      dup2(devNull, STDOUT_FILENO);
      dup2(devNull, STDERR_FILENO);
      if (devNull > 3) close(devNull);
    }

    char* const argv[] = {const_cast<char*>(path.c_str()), nullptr};
    execv(path.c_str(), argv);

    const int err = errno;
    (void)!write(3, &err, sizeof err);
    _exit(127);
  }

  close(errorPipe[1]);
  int status = 0;
  waitpid(child, &status, 0);

  int execErrno = 0;
  ssize_t n;
  do {
    n = read(errorPipe[0], &execErrno, sizeof execErrno);
  } while (n < 0 && errno == EINTR);
  close(errorPipe[0]);

  if (n == sizeof execErrno) {
    errno = execErrno;
    return false;
  }

  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
