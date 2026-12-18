// Lists Bluetooth devices known to BlueZ, using the same lookup code as the driver.
// Use it to check that your paired glove is visible, and to find its exact name or address.
#include <cstdio>

#include "Communication/BluezDevices_Linux.h"

int main() {
  std::vector<BluezDevice> devices;
  std::string error;
  if (!GetBluezDevices(devices, error)) {
    fprintf(stderr, "error: %s\n", error.c_str());
    return 1;
  }

  printf("%-17s  %-6s  %-9s  %s\n", "ADDRESS", "PAIRED", "CONNECTED", "NAME (alias)");
  for (const BluezDevice& d : devices) {
    printf("%-17s  %-6s  %-9s  %s%s%s%s\n", d.address.c_str(), d.paired ? "yes" : "no", d.connected ? "yes" : "no", d.name.c_str(),
           d.alias != d.name ? " (" : "", d.alias != d.name ? d.alias.c_str() : "", d.alias != d.name ? ")" : "");
  }
  printf("\nUse the NAME of a paired glove (or its ADDRESS) as left_name/right_name in communication_btserial.\n");
  return 0;
}
