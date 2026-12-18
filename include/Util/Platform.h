#pragma once

#include <string>

// Root folder of the driver (the folder containing driver.vrdrivermanifest), without a trailing separator.
extern std::string GetDriverPath();

// Joins a path relative to the driver root, e.g. GetDriverResourcePath("resources/anims/glove_anim.glb").
// Use forward slashes in `relativePath`; they are converted to the native separator.
extern std::string GetDriverResourcePath(const std::string& relativePath);

// Human-readable description of the last OS error (GetLastError() on Windows, errno elsewhere).
extern std::string GetLastErrorAsString();

// Starts a detached process. Returns false if it could not be started.
extern bool CreateBackgroundProcess(const std::string& path);

// Path of the helper executable (overlay) shipped with the driver.
extern std::string GetOverlayExecutablePath();
