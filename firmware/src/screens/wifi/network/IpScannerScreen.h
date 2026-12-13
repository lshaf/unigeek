#pragma once
#include "ui/templates/ListScreen.h"
#include "utils/wifi/network/IpScanUtil.h"
#include "utils/wifi/network/PortScanUtil.h"

class IpScannerScreen : public ListScreen {
public:
  IpScannerScreen();

  const char* title()         override { return "IP Scan"; }
  bool inhibitPowerOff()      override { return _state == STATE_SCANNING_IP || _state == STATE_SCANNING_PORT; }

  void onInit() override;
  void onUpdate() override;
  void onBack() override;
  void onItemSelected(uint8_t index) override;

private:
  enum State {
    STATE_CONFIGURATION,
    STATE_SCANNING_IP,
    STATE_SCANNING_PORT,
    STATE_RESULT_IP,
    STATE_RESULT_PORT
  };

  State _state       = STATE_CONFIGURATION;
  bool  _resolveName = true;
  bool  _aggressive  = false;  // Profile: Fast / Aggressive

  int     _startIp = 1;
  int     _endIp   = 254;
  String  _startIpSub;
  String  _endIpSub;

  static constexpr uint8_t MAX_FOUND = 64;

  IpScanUtil::Host _foundIPs[MAX_FOUND];
  uint8_t          _foundCount = 0;
  ListItem         _foundItems[MAX_FOUND];

  // Vendor lookup shown right-aligned where a host has no resolved hostname.
  char _vendorText[MAX_FOUND][16] = {};
  bool _vendorDone[MAX_FOUND]     = {};
  int  _vendorPending             = -1;
  void _pumpVendors();

  PortScanUtil::Result _openPorts[PortScanUtil::MAX_RESULTS];
  uint8_t              _openCount = 0;
  ListItem             _openItems[PortScanUtil::MAX_RESULTS];

  ListItem _configItems[5];
  uint8_t _selectedHost = 0;

  void _showConfiguration(uint8_t selectedIndex = 0);
  void _scanIP();
  void _scanPort(const char* ip);
};
