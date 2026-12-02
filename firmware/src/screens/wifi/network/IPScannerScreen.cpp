#include "screens/wifi/network/IPScannerScreen.h"
#include "screens/wifi/network/IPScannerDetailsScreen.h"
#include "screens/wifi/network/PortScannerScreen.h"
#include "ui/wifi/network/NetworkHostActions.h"
#include "screens/wifi/WifiFoxHuntScreen.h"
#include "screens/wifi/network/NetworkMitmScreen.h"
#include <WiFi.h>
#include <lwip/etharp.h>
#include <lwip/ip4_addr.h>
#include <lwip/netif.h>
#include "core/ScreenManager.h"
#include "core/AchievementManager.h"
#include "screens/wifi/network/NetworkMenuScreen.h"
#include "ui/actions/InputNumberAction.h"
#include "ui/actions/InputSelectAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/views/ProgressView.h"
#include "utils/wifi/network/ScanCancelUtil.h"

// ── screen methods ─────────────────────────────────────

IPScannerScreen::IPScannerScreen() {
  memset(_foundIPs,    0, sizeof(_foundIPs));
  memset(_foundItems,  0, sizeof(_foundItems));
  memset(_openPorts,   0, sizeof(_openPorts));
  memset(_openItems,   0, sizeof(_openItems));
  memset(_configItems, 0, sizeof(_configItems));
}

void IPScannerScreen::onInit() {
  _showConfiguration();
}

void IPScannerScreen::onBack() {
  switch (_state) {
    case STATE_RESULT_PORT:
      _state = STATE_RESULT_IP;
      setPreferSublabel(true);
      setItems(_foundItems, (_foundCount == 0) ? 1 : _foundCount, _selectedHost);
      break;
    case STATE_RESULT_IP:
      _showConfiguration();
      break;
    default:
      Screen.goBack();
      break;
  }
}

void IPScannerScreen::onItemSelected(uint8_t index) {
  if (_state == STATE_CONFIGURATION) {
    switch (index) {
      case 0: {
        int value = InputNumberAction::popup("Start IP", 1, _endIp, _startIp);
        if (!InputNumberAction::wasCancelled()) _startIp = value;
        _showConfiguration(index);
        break;
      }
      case 1: {
        int value = InputNumberAction::popup("End IP", _startIp, 254, _endIp);
        if (!InputNumberAction::wasCancelled()) _endIp = value;
        _showConfiguration(index);
        break;
      }
      case 2:
        _resolveName = !_resolveName;
        _showConfiguration(index);
        break;
      case 3:
        _aggressive = !_aggressive;
        _showConfiguration(index);
        break;
      case 4:
        _scanIP();
        break;
    }
  } else if (_state == STATE_RESULT_IP) {
    if (_foundCount == 0 || _foundIPs[index].ip[0] == '\0') {
      _showConfiguration();
    } else {
      _selectedHost = index;
      IPAddress ipAddr;
      if (ipAddr.fromString(_foundIPs[index].ip)) {
        HostTarget t;
        t.ip   = (uint32_t)ipAddr;
        t.name = _foundIPs[index].hostname;
        // IP scan does not retain MACs; the helper resolves from the ARP cache.
        if (!NetworkHostActions::openOptions(t)) render();
      } else {
        render();
      }
    }
  }
}

// ── private ────────────────────────────────────────────

void IPScannerScreen::_showConfiguration(uint8_t selectedIndex) {
  _state = STATE_CONFIGURATION;
  setPreferSublabel(false);
  _startIpSub = String(_startIp);
  _endIpSub   = String(_endIp);
  _configItems[0] = {"Start IP", _startIpSub.c_str()};
  _configItems[1] = {"End IP", _endIpSub.c_str()};
  _configItems[2] = {"Resolve Name", _resolveName ? "On" : "Off"};
  _configItems[3] = {"Profile", _aggressive ? "Aggressive" : "Fast"};
  _configItems[4] = {"Start"};
  setItems(_configItems, 5, selectedIndex);
}

void IPScannerScreen::_scanIP() {
  if (WiFi.localIP() == IPAddress(0, 0, 0, 0)) {
    ShowStatusAction::show("Not connected");
    return;
  }

  _state = STATE_SCANNING_IP;
  memset(_foundIPs,   0, sizeof(_foundIPs));
  memset(_foundItems, 0, sizeof(_foundItems));
  _foundCount = 0;

  int nip = Achievement.inc("wifi_ip_scan_started");
  if (nip == 1) Achievement.unlock("wifi_ip_scan_started");

  ScanCancelUtil::begin();
  ProgressView::init();

  _foundCount = IpScanUtil::scan(
    (uint8_t)_startIp, (uint8_t)_endIp,
    _foundIPs, MAX_FOUND, _resolveName,
    [](uint8_t pct) { ProgressView::progress("Scanning...", pct); },
    []() { return ScanCancelUtil::poll(); },
    _aggressive ? IpScanUtil::Profile::Aggressive : IpScanUtil::Profile::Fast
  );

  ProgressView::finish();

  if (ScanCancelUtil::wasCancelled()) {
    _showConfiguration();
    return;
  }

  if (_foundCount == 0) {
    _foundItems[0] = {"No devices found"};
    _state = STATE_RESULT_IP;
    setPreferSublabel(true);
    setItems(_foundItems, 1);
    return;
  }

  int nh = Achievement.inc("wifi_ip_host_found");
  if (nh == 1) Achievement.unlock("wifi_ip_host_found");

  for (uint8_t i = 0; i < _foundCount; i++) {
    _foundItems[i] = {_foundIPs[i].ip, _foundIPs[i].hostname};
  }

  _state = STATE_RESULT_IP;
  setPreferSublabel(true);
  setItems(_foundItems, _foundCount);
}

void IPScannerScreen::_scanPort(const char* ip) {
  _state = STATE_SCANNING_PORT;

  memset(_openPorts, 0, sizeof(_openPorts));
  memset(_openItems, 0, sizeof(_openItems));

  int nps = Achievement.inc("wifi_port_scan_started");
  if (nps == 1) Achievement.unlock("wifi_port_scan_started");

  ScanCancelUtil::begin();
  ProgressView::init();
  String scanLabel = String("Scanning ") + ip + "...";
  _openCount = PortScanUtil::scan(ip, _openPorts, PortScanUtil::MAX_RESULTS, scanLabel.c_str(), false);
  ProgressView::finish();

  if (ScanCancelUtil::wasCancelled()) {
    _state = STATE_RESULT_IP;
    setPreferSublabel(true);
    setItems(_foundItems, _foundCount, _selectedHost);
    return;
  }

  if (_openCount == 0) {
    _openItems[0] = {"No ports open"};
    _state = STATE_RESULT_PORT;
    setPreferSublabel(false);
    setItems(_openItems, 1);
    return;
  }

  int npo = Achievement.inc("wifi_port_open_found");
  if (npo == 1) Achievement.unlock("wifi_port_open_found");

  for (uint8_t i = 0; i < _openCount; i++) {
    _openItems[i] = {_openPorts[i].label, _openPorts[i].service};
  }

  _state = STATE_RESULT_PORT;
  setPreferSublabel(false);
  setItems(_openItems, _openCount);
}
