#pragma once

#ifdef _WIN32
#include <WinSock2.h>
#include <bluetoothapis.h>
#endif

#include <atomic>
#include <memory>
#include <string>

#include "Communication/CommunicationManager.h"
#include "DeviceConfiguration.h"
#include "Encode/EncodingManager.h"

class BTSerialCommunicationManager : public CommunicationManager {
 public:
  BTSerialCommunicationManager(const VRCommunicationConfiguration& configuration, std::unique_ptr<EncodingManager> encodingManager);

  bool IsConnected() override;

 protected:
  bool Connect() override;
  bool DisconnectFromDevice() override;
  void LogError(const char* message) override;
  void LogMessage(const char* message) override;
  bool ReceiveNextPacket(std::string& buff) override;
  bool SendMessageToDevice() override;

 private:
#ifdef _WIN32
  bool ConnectToDevice(const BTH_ADDR& deviceBtAddress);
  bool GetPairedDeviceBtAddress(BTH_ADDR* deviceBtAddress);
  bool StartupWindowsSocket();

  VRCommunicationBTSerialConfiguration btSerialConfiguration_;

  std::atomic<bool> isConnected_ = false;

  std::atomic<SOCKET> btClientSocket_ = NULL;
#else
  // Resolves the configured name (or "AA:BB:CC:DD:EE:FF" address) to the address of a paired device via BlueZ.
  bool GetPairedDeviceBtAddress(std::string& address);
  bool ConnectToDevice(const std::string& address);
  int TryConnectChannel(const std::string& address, int channel);

  VRCommunicationBTSerialConfiguration btSerialConfiguration_;

  std::atomic<bool> isConnected_ = false;

  std::atomic<int> btClientSocket_ = -1;

  std::string readBuffer_;
  std::string lastLoggedError_;
#endif
};