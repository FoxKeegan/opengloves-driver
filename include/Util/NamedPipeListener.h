#pragma once

// NamedPipeListener<T>: receives fixed-size T messages from external applications
// (force feedback, calibration, controller discovery, input injection).
//   Windows: a Win32 named pipe, e.g. \\.\pipe\vrapplication\ffb\curl\right
//   Linux:   an abstract unix domain socket with the equivalent name, e.g. @vrapplication/ffb/curl/right
//            (see Util/IpcName.h for the mapping)
#ifdef _WIN32
#include "Util/NamedPipeListener_Win.h"
#else
#include "Util/NamedPipeListener_Linux.h"
#endif
