// mimics a Windows FFB mod: NamedPipeClientStream("vrapplication\\ffb\\curl\\right").Connect(); Write(10 bytes)
#include <windows.h>
#include <stdio.h>
int main(void) {
  short ffb[5] = {111, 222, 333, 444, 555};
  HANDLE h = INVALID_HANDLE_VALUE;
  for (int i = 0; i < 50 && h == INVALID_HANDLE_VALUE; i++) {
    h = CreateFileA("\\\\.\\pipe\\vrapplication\\ffb\\curl\\right", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) Sleep(200);
  }
  if (h == INVALID_HANDLE_VALUE) { printf("client: could not open pipe\n"); return 1; }
  DWORD w; WriteFile(h, ffb, sizeof ffb, &w, NULL);
  Sleep(300);
  ffb[0] = 999; WriteFile(h, ffb, sizeof ffb, &w, NULL);
  printf("client: wrote %lu bytes twice\n", w);
  Sleep(500);
  CloseHandle(h);
  return 0;
}
