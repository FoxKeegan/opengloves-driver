// Non-standard baud rates on Linux need termios2/BOTHER. <asm/termbits.h> conflicts with <termios.h>,
// so this lives in its own translation unit.
#include <asm/termbits.h>
#include <sys/ioctl.h>

bool SetArbitraryBaudRate(const int fd, const int baudRate) {
  struct termios2 tio {};
  if (ioctl(fd, TCGETS2, &tio) != 0) return false;

  tio.c_cflag &= ~CBAUD;
  tio.c_cflag |= BOTHER;
  tio.c_ispeed = static_cast<speed_t>(baudRate);
  tio.c_ospeed = static_cast<speed_t>(baudRate);

  return ioctl(fd, TCSETS2, &tio) == 0;
}
