// opengloves_pipe_bridge.exe - runs inside a Wine/Proton prefix next to a Windows game.
//
// Windows mods (Boneworks/Bonelab force feedback, etc.) write to the OpenGloves named pipes,
// e.g. \\.\pipe\vrapplication\ffb\curl\right. Under Proton those pipes only exist inside Wine, while the
// Linux driver listens on abstract unix sockets. This program hosts the pipes inside Wine and forwards every
// connection to the driver's TCP gateway on 127.0.0.1 (IpcTcpGateway_Linux.cpp), which relays it to the socket.
//
// Build (from Linux): zig cc -target x86_64-windows-gnu -O2 -o opengloves_pipe_bridge.exe opengloves_pipe_bridge.c -lws2_32
//                 or: x86_64-w64-mingw32-gcc -O2 -o opengloves_pipe_bridge.exe opengloves_pipe_bridge.c -lws2_32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* c_endpoints[] = {
    "vrapplication\\ffb\\curl\\left",
    "vrapplication\\ffb\\curl\\right",
    "vrapplication\\functions\\autocalibrate\\left",
    "vrapplication\\functions\\autocalibrate\\right",
    "vrapplication\\input\\glove\\v1\\left",
    "vrapplication\\input\\glove\\v1\\right",
    "vrapplication\\input\\glove\\v2\\left",
    "vrapplication\\input\\glove\\v2\\right",
};

static int g_port = 52062;

typedef struct {
  HANDLE pipe;
  char name[128];  // unix-style endpoint name, e.g. vrapplication/ffb/curl/right
} Connection;

static void Log(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vprintf(fmt, args);
  va_end(args);
  printf("\n");
  fflush(stdout);
}

static SOCKET ConnectGateway(const char* name) {
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == INVALID_SOCKET) return INVALID_SOCKET;

  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons((u_short)g_port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  if (connect(s, (struct sockaddr*)&addr, sizeof addr) != 0) {
    closesocket(s);
    return INVALID_SOCKET;
  }

  BOOL noDelay = TRUE;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&noDelay, sizeof noDelay);

  char header[160];
  const int len = snprintf(header, sizeof header, "%s\n", name);
  if (send(s, header, len, 0) != len) {
    closesocket(s);
    return INVALID_SOCKET;
  }
  return s;
}

static DWORD WINAPI ConnectionThread(LPVOID param) {
  Connection* c = (Connection*)param;
  SOCKET s = INVALID_SOCKET;
  char buffer[512];
  DWORD bytesRead = 0;
  int warned = 0;

  for (;;) {
    BOOL ok = ReadFile(c->pipe, buffer, sizeof buffer, &bytesRead, NULL);
    if (!ok && GetLastError() != ERROR_MORE_DATA) break;  // client disconnected
    if (bytesRead == 0) continue;

    // connect lazily, and again if the driver went away (SteamVR restarted)
    for (int attempt = 0; attempt < 2; attempt++) {
      if (s == INVALID_SOCKET) s = ConnectGateway(c->name);
      if (s == INVALID_SOCKET) break;
      if (send(s, buffer, (int)bytesRead, 0) == (int)bytesRead) break;
      closesocket(s);
      s = INVALID_SOCKET;
    }

    if (s == INVALID_SOCKET && !warned) {
      Log("could not reach the OpenGloves driver on 127.0.0.1:%d for %s (is SteamVR running?)", g_port, c->name);
      warned = 1;
    } else if (s != INVALID_SOCKET) {
      warned = 0;
    }
  }

  if (s != INVALID_SOCKET) closesocket(s);
  DisconnectNamedPipe(c->pipe);
  CloseHandle(c->pipe);
  free(c);
  return 0;
}

static DWORD WINAPI PipeServerThread(LPVOID param) {
  const char* endpoint = (const char*)param;
  char pipeName[160];
  snprintf(pipeName, sizeof pipeName, "\\\\.\\pipe\\%s", endpoint);

  char unixName[128];
  snprintf(unixName, sizeof unixName, "%s", endpoint);
  for (char* p = unixName; *p; p++)
    if (*p == '\\') *p = '/';

  BOOL first = TRUE;
  for (;;) {
    HANDLE pipe = CreateNamedPipeA(
        pipeName,
        PIPE_ACCESS_INBOUND | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        512,
        512,
        0,
        NULL);
    if (pipe == INVALID_HANDLE_VALUE) {
      if (first) {
        Log("could not create %s (error %lu) - is another bridge already running in this prefix?", pipeName, GetLastError());
        return 1;
      }
      Sleep(1000);
      continue;
    }
    if (first) Log("hosting %s", pipeName);
    first = FALSE;

    BOOL connected = ConnectNamedPipe(pipe, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
    if (!connected) {
      CloseHandle(pipe);
      continue;
    }

    Connection* c = (Connection*)calloc(1, sizeof(Connection));
    c->pipe = pipe;
    snprintf(c->name, sizeof c->name, "%s", unixName);
    Log("client connected to %s", pipeName);

    HANDLE t = CreateThread(NULL, 0, ConnectionThread, c, 0, NULL);
    if (t) CloseHandle(t);
    else {
      CloseHandle(pipe);
      free(c);
    }
  }
}

int main(void) {
  const char* port = getenv("OPENGLOVES_TCP_PORT");
  if (port && atoi(port) > 0) g_port = atoi(port);

  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    Log("WSAStartup failed");
    return 1;
  }

  Log("OpenGloves pipe bridge: forwarding named pipes to 127.0.0.1:%d", g_port);

  const int count = (int)(sizeof c_endpoints / sizeof c_endpoints[0]);
  HANDLE threads[sizeof c_endpoints / sizeof c_endpoints[0]];
  for (int i = 0; i < count; i++) threads[i] = CreateThread(NULL, 0, PipeServerThread, (LPVOID)c_endpoints[i], 0, NULL);

  WaitForMultipleObjects(count, threads, TRUE, INFINITE);
  return 1;  // only reached if every server thread failed to start
}
