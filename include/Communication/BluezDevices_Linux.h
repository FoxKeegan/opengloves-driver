#pragma once

#include <string>
#include <vector>

struct BluezDevice {
  std::string address;  // "AA:BB:CC:DD:EE:FF"
  std::string name;
  std::string alias;
  bool paired = false;
  bool connected = false;
};

// Lists the Bluetooth devices BlueZ knows about (paired or recently seen). Returns false and fills `error` on failure.
bool GetBluezDevices(std::vector<BluezDevice>& devices, std::string& error);
