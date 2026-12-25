#include "screens/wifi/WifiAnalyzerScreen.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "core/ConfigManager.h"
#include "core/AchievementManager.h"
#include "screens/wifi/WifiMenuScreen.h"
#include "screens/wifi/WifiTrafficAnalyzerDetailsScreen.h"
#include "ui/wifi/WifiTargetActions.h"
#include "ui/actions/ShowStatusAction.h"
#include "services/VendorResolver.h"
#include "utils/wifi/ClientRule.h"

#include <WiFi.h>
#include <esp_wifi.h>
#include <string.h>

// ── Client sniffer (promiscuous) ─────────────────────────────────────────────
//
// When an AP is selected we lock the radio to its channel, turn on promiscuous
// mode and record the unique station MACs seen talking to/from that BSSID,
// plus the live RSSI of the AP's own frames (beacons alone give ~10 samples/s).
// The callback runs in the WiFi task, so the shared MAC store is guarded with a
// portMUX spinlock; the screen copies it out and renders on the main loop.
// _apRssi is a single aligned word — volatile is enough, no lock needed.

static constexpr uint8_t kMaxClients = 32;  // must match MAX_CLIENTS in the header

static portMUX_TYPE _cliMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t      _cliMacs[kMaxClients][6];
static uint32_t     _cliSeen[kMaxClients];           // millis() of the last proof of association
static constexpr uint32_t kClientTtlMs = 120000;     // drop clients silent this long
static volatile uint8_t _cliCount = 0;
static uint8_t      _targetBssid[6];
static volatile int _apRssi = 0;   // 0 = no frame from the AP seen yet
// -1 = still waiting for a beacon/probe response, 0 = not advertised, 1 = advertised.
static volatile int8_t _apWps = -1;
static volatile uint8_t _apMgmtFrames = 0;

// Multicast/broadcast group bit (LSB of the first octet). Group-addressed
// frames never identify a real station, so they are ignored.
static inline bool _isGroupAddr(const uint8_t* m) { return (m[0] & 0x01) != 0; }

static void _addClient(const uint8_t* mac)
{
  const uint32_t now = millis();
  portENTER_CRITICAL(&_cliMux);
  bool found = false;
  for (uint8_t i = 0; i < _cliCount; i++) {
    if (memcmp(_cliMacs[i], mac, 6) == 0) { _cliSeen[i] = now; found = true; break; }
  }
  if (!found && _cliCount < kMaxClients) {
    memcpy(_cliMacs[_cliCount], mac, 6);
    _cliSeen[_cliCount] = now;
    _cliCount++;
  }
  portEXIT_CRITICAL(&_cliMux);
}

// Drops clients not heard for kClientTtlMs so the count reflects current clients.
static void _pruneClients()
{
  const uint32_t now = millis();
  portENTER_CRITICAL(&_cliMux);
  for (int i = (int)_cliCount - 1; i >= 0; --i) {
    if (now - _cliSeen[i] > kClientTtlMs) {
      for (uint8_t j = (uint8_t)i; j + 1 < _cliCount; ++j) {
        memcpy(_cliMacs[j], _cliMacs[j + 1], 6);
        _cliSeen[j] = _cliSeen[j + 1];
      }
      --_cliCount;
    }
  }
  portEXIT_CRITICAL(&_cliMux);
}

static bool _hasWpsIe(const uint8_t* pl, uint16_t len)
{
  if (len < 36) return false;

  // Beacon and probe-response fixed parameters end 36 bytes from the start
  // of the 802.11 MAC frame. Walk the tagged parameters that follow.
  size_t pos = 36;
  while (pos + 2 <= len) {
    const uint8_t id = pl[pos];
    const uint8_t ieLen = pl[pos + 1];
    pos += 2;
    if (pos + ieLen > len) break;

    // WPS: vendor-specific IE (221), Microsoft OUI 00:50:F2, type 04.
    if (id == 221 && ieLen >= 4 &&
        pl[pos] == 0x00 && pl[pos + 1] == 0x50 &&
        pl[pos + 2] == 0xF2 && pl[pos + 3] == 0x04) {
      return true;
    }
    pos += ieLen;
  }
  return false;
}

static void _clientSnifferCb(void* buf, wifi_promiscuous_pkt_type_t type)
{
  if (type != WIFI_PKT_DATA && type != WIFI_PKT_MGMT) return;

  const auto* pkt = (const wifi_promiscuous_pkt_t*)buf;
  if (pkt->rx_ctrl.sig_len < 24) return;  // need a full 3-address MAC header

  const uint8_t* pl = pkt->payload;
  const uint8_t* a2 = pl + 10;   // addr2

  // Live RSSI: only frames the AP itself transmitted (addr2 == BSSID) measure
  // the AP's signal — a client's uplink frame would report the client's level.
  if (memcmp(a2, _targetBssid, 6) == 0) {
    _apRssi = pkt->rx_ctrl.rssi;

    if (type == WIFI_PKT_MGMT) {
      const uint8_t subtype = (pl[0] >> 4) & 0x0F;
      if (subtype == 8 || subtype == 5) {  // beacon or probe response
        if (_hasWpsIe(pl, pkt->rx_ctrl.sig_len)) {
          _apWps = 1;
        } else if (_apWps < 0 && ++_apMgmtFrames >= 5) {
          _apWps = 0;
        }
      }
    }
  }

  // Only proof of association counts (uplink data or a successful (re)assoc
  // response). Probes, join attempts and downlink traffic do not.
  const uint8_t* sta = nullptr;
  if (!ClientRule::associatedStation(pl, pkt->rx_ctrl.sig_len, _targetBssid, &sta)) return;

  _addClient(sta);
}

// Passive station discovery, matching Fox Hunt's 13-channel dwell and
// station-originated frame filter. The callback is stopped before copying data.
struct AnalyzerStationSample { uint8_t mac[6]; uint8_t bssid[6]; int8_t rssi; uint8_t channel; bool hasAp; };
static AnalyzerStationSample _anStations[32];
static volatile uint8_t _anCount = 0;
static volatile uint8_t _anChannel = 1;
// AP-filtered scan: count only proof of association with _anTarget (ClientRule).
static volatile bool    _anAssocOnly = false;
static uint8_t          _anTarget[6] = {};
// BSSID -> SSID cache collected from Beacon/Probe Response during the same sweep.
struct AnalyzerApName { uint8_t bssid[6]; char ssid[33]; };
static AnalyzerApName _anApNames[40];
static volatile uint8_t _anApNameCount = 0;
static void _anObserveAp(const uint8_t* p, uint16_t len) {
  if (len < 38) return;
  const uint8_t subtype = (p[0] >> 4) & 15;
  if (subtype != 8 && subtype != 5) return;
  const uint8_t* bssid = p + 16;
  if (bssid[0] & 1) return;
  char ssid[33] = {};
  bool found = false;
  for (size_t pos = 36; pos + 2 <= len;) {
    const uint8_t id = p[pos], n = p[pos + 1];
    pos += 2;
    if (n > len - pos) break; // Includes possible trailing FCS.
    if (id == 0 && n <= 32) {
      if (n == 0) return; // Hidden SSID.
      memcpy(ssid, p + pos, n);
      found = true;
      break;
    }
    pos += n;
  }
  if (!found) return;
  uint8_t i = 0;
  for (; i < _anApNameCount; ++i)
    if (memcmp(_anApNames[i].bssid, bssid, 6) == 0) break;
  if (i == 40) return;
  if (i == _anApNameCount) {
    memcpy(_anApNames[i].bssid, bssid, 6);
    ++_anApNameCount;
  }
  memcpy(_anApNames[i].ssid, ssid, sizeof(ssid));
}
// Identify infrastructure stations in both traffic directions, plus
// station-originated management frames. Ignore AP-only management traffic.
static const uint8_t* _anStationAddress(const uint8_t* p, uint16_t len,
                                        const uint8_t** ap) {
  if (len < 24) return nullptr;
  const uint8_t type = (p[0] >> 2) & 3;
  const uint8_t subtype = (p[0] >> 4) & 15;
  if (type == 0) {
    if (subtype != 4 && subtype != 0 && subtype != 2 && subtype != 11)
      return nullptr;
    *ap = (subtype == 4) ? nullptr : p + 16;
    return p + 10;
  }
  if (type != 2) return nullptr;
  const uint8_t ds = p[1] & 3;
  if (ds == 1) { *ap = p + 4; return p + 10; }
  if (ds == 2) { *ap = p + 10; return p + 4; }
  return nullptr;
}
static void _anStationCb(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (type != WIFI_PKT_DATA && type != WIFI_PKT_MGMT) return;
  const auto* pkt = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* p = pkt->payload;
  const uint16_t len = pkt->rx_ctrl.sig_len;
  if (type == WIFI_PKT_MGMT) _anObserveAp(p, len);
  const uint8_t* ap = nullptr;
  const uint8_t* mac = nullptr;
  if (_anAssocOnly) {
    if (!ClientRule::associatedStation(p, len, _anTarget, &mac)) return;
    ap = _anTarget;
  } else {
    mac = _anStationAddress(p, len, &ap);
  }
  if (!mac || (mac[0] & 1)) return;
  bool nonzero = false;
  for (int j = 0; j < 6; ++j) nonzero |= mac[j] != 0;
  if (!nonzero || (ap && memcmp(mac, ap, 6) == 0)) return;
  int i = 0;
  for (; i < _anCount; ++i)
    if (memcmp(_anStations[i].mac, mac, 6) == 0) break;
  if (i == 32) return;
  if (i == _anCount) {
    memcpy(_anStations[i].mac, mac, 6);
    _anStations[i].hasAp = false;
    ++_anCount;
  }
  _anStations[i].rssi = pkt->rx_ctrl.rssi;
  _anStations[i].channel = _anChannel;
  if (ap && !(ap[0] & 1)) {
    memcpy(_anStations[i].bssid, ap, 6);
    _anStations[i].hasAp = true;
  }
}

// ── Lifecycle ────────────────────────────────────────────────────────────────

void WifiAnalyzerScreen::onInit()
{
  _entryCount = 0;
  _menuIndex  = 0;  // Mode, the first row
  _showMenu();
}

void WifiAnalyzerScreen::onUpdate()
{
  _pumpStationVendors();   // no-op unless station mode + AP filter + scan list
  if (_state == STATE_CLIENTS) {
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK) { _stopClients(); _showScan((uint8_t)(_selectedAp + 1)); return; }
#ifndef DEVICE_HAS_KEYBOARD
      if (dir == INavigation::DIR_PRESS) { _stopClients(); _showScan((uint8_t)(_selectedAp + 1)); return; }
#endif
      _scrollView.onNav(dir);
    }
    // 500 ms cadence so the live RSSI reads as a moving value; _refreshClients
    // bails out early when neither the RSSI nor the client count changed.
    if (millis() - _lastClientRefresh >= 500) {
      _lastClientRefresh = millis();
      _refreshClients(false);
    }
    return;
  }

  ListScreen::onUpdate();
}

void WifiAnalyzerScreen::onItemSelected(uint8_t index)
{
  if (_state == STATE_MENU) {
    if (index >= sizeof(_menuRows)) return;
    _menuIndex = index;
    switch (_menuRows[index]) {
      case ROW_MODE:
        _stationMode = !_stationMode;
        _showMenu();  // rows change (Filters only for Access Points)
        break;
      case ROW_FILTERS:  _showFilter();  break;
      case ROW_AP_FILTER: _showApFilter(); break;
      case ROW_CHANNELS: _showChannels(); break;
      case ROW_MIN_SIGNAL:
        _minSignal = _minSignal == 0 ? -60 : _minSignal == -60 ? -70 : _minSignal == -70 ? -80 : 0;
        _showMenu(true);
        break;
      case ROW_START: _doScan(); break;
    }
    return;
  }
  if (_state == STATE_FILTER) {
    if (index == 0) _filterMask = 0;
    else if (index <= FILTER_COUNT) _filterMask ^= (uint8_t)(1u << (index - 1));
    _showFilter(true);
    return;
  }
  if (_state == STATE_CHANNEL) {
    if (index == 0) _channelMask = 0;
    else if (index <= 13) _channelMask ^= (uint16_t)(1u << (index - 1));
    _showChannels(true);
    return;
  }
  if (_state == STATE_AP_FILTER) {
    if (index == 0) {
      _apFilterSet = false;          // "All" — no AP restriction
    } else {
      const int ai = (int)index - 1;
      if (ai >= 0 && ai < _entryCount) {
        unsigned v[6] = {0};
        sscanf(_entries[ai].bssid, "%02x:%02x:%02x:%02x:%02x:%02x",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
        for (int k = 0; k < 6; ++k) _apFilterBssid[k] = (uint8_t)v[k];
        strncpy(_apFilterSsid, _entries[ai].ssid, sizeof(_apFilterSsid) - 1);
        _apFilterSsid[sizeof(_apFilterSsid) - 1] = '\0';
        _apFilterChannel = (uint8_t)atoi(_entries[ai].channel);
        _apFilterSet = true;
      }
    }
    _showMenu();
    return;
  }
  if (_state == STATE_SCAN) {
    if (index == 0) {
      _doScan();
      return;
    }
    const int apIndex = (int)index - 1;
    if (_stationMode) {
      if (apIndex >= 0 && apIndex < _stationCount) _openOptions(apIndex);
    } else if (apIndex >= 0 && apIndex < _entryCount) _openOptions(apIndex);
  }
}

void WifiAnalyzerScreen::onRender()
{
  if (_state == STATE_CLIENTS) {
    _scrollView.render(bodyX(), bodyY(), bodyW(), bodyH());
    return;
  }
  ListScreen::onRender();
}

void WifiAnalyzerScreen::onBack()
{
  if (_state == STATE_CLIENTS) {
    _stopClients();
    _showScan((uint8_t)(_selectedAp + 1));
  } else {
    WiFi.scanDelete();
    if (_state == STATE_SCAN || _state == STATE_FILTER || _state == STATE_CHANNEL ||
        _state == STATE_AP_FILTER) _showMenu();
    else Screen.goBack();
  }
}

// ── Private ────────────────────────────────────────────────────────────────

// ── Scan ─────────────────────────────────────────────────────────────────────
//
// One blocking sweep, same as every other WiFi module (Deauther, EAPOL Capture,
// Evil Twin): the list is a snapshot, not a live radar. BACK from an AP detail
// returns to that cached snapshot; only the explicit Rescan item takes a fresh
// snapshot. Real-time tracking is limited to the RSSI of a selected AP, sampled
// from its own frames by the promiscuous callback.

static const char* _strengthLabel(int rssi)
{
  if (rssi >= -50) return "Very Good";
  if (rssi >= -60) return "Good";
  if (rssi >= -70) return "Better";
  if (rssi >= -80) return "Low";
  return "Very Low";
}

// ── Setup menu (same model as Packet Sniffer) ───────────────────────────────

void WifiAnalyzerScreen::_showMenu(bool preserveSelection)
{
  _state = STATE_MENU;
  strncpy(_title, "Scanner", sizeof(_title));

  snprintf(_modeSub, sizeof(_modeSub), "%s", _stationMode ? "Clients/Stations" : "Access Points");
  snprintf(_filterSub, sizeof(_filterSub), "%s", _filterMask ? "Custom" : "All");
  snprintf(_channelSub, sizeof(_channelSub), "%s", _channelMask ? "Custom" : "All");
  if (_minSignal) snprintf(_signalSub, sizeof(_signalSub), "%d dBm", _minSignal);
  else            snprintf(_signalSub, sizeof(_signalSub), "Any");
  if (!_apFilterSet)       snprintf(_apFilterSub, sizeof(_apFilterSub), "All");
  else if (_apFilterSsid[0]) snprintf(_apFilterSub, sizeof(_apFilterSub), "%s", _apFilterSsid);
  else snprintf(_apFilterSub, sizeof(_apFilterSub), "%02X:%02X:%02X",
                _apFilterBssid[3], _apFilterBssid[4], _apFilterBssid[5]);

  uint8_t n = 0;
  _menuRows[n] = ROW_MODE;       _menuItems[n++] = {"Mode", _modeSub};
  if (!_stationMode) {
    _menuRows[n] = ROW_FILTERS;  _menuItems[n++] = {"Filters", _filterSub};
  } else {
    _menuRows[n] = ROW_AP_FILTER; _menuItems[n++] = {"Access Points", _apFilterSub};
  }
  _menuRows[n] = ROW_CHANNELS;   _menuItems[n++] = {"Channels", _channelSub};
  _menuRows[n] = ROW_MIN_SIGNAL; _menuItems[n++] = {"Min Signal", _signalSub};
  _menuRows[n] = ROW_START;      _menuItems[n++] = {"Start"};

  // Keep the highlight on the same row when the row set changes (Mode).
  if (_menuIndex >= n) _menuIndex = n - 1;
  if (preserveSelection) { setCount(n); render(); }
  else setItems(_menuItems, n, _menuIndex);
}

void WifiAnalyzerScreen::_showFilter(bool preserveSelection)
{
  static constexpr const char* kNames[FILTER_COUNT] = {"WPS only", "Open", "WEP", "WPA/WPA2", "WPA3"};
  _state = STATE_FILTER;
  strncpy(_title, "Scanner", sizeof(_title));
  snprintf(_selectLabels[0], sizeof(_selectLabels[0]), "[%c] All", _filterMask == 0 ? 'x' : ' ');
  _selectItems[0] = {_selectLabels[0]};
  for (uint8_t i = 0; i < FILTER_COUNT; ++i) {
    snprintf(_selectLabels[i + 1], sizeof(_selectLabels[i + 1]), "[%c] %s",
             (_filterMask & (1u << i)) ? 'x' : ' ', kNames[i]);
    _selectItems[i + 1] = {_selectLabels[i + 1]};
  }
  if (preserveSelection) { setCount(FILTER_COUNT + 1); render(); }
  else setItems(_selectItems, FILTER_COUNT + 1);
}

void WifiAnalyzerScreen::_showChannels(bool preserveSelection)
{
  _state = STATE_CHANNEL;
  strncpy(_title, "Scanner", sizeof(_title));
  snprintf(_selectLabels[0], sizeof(_selectLabels[0]), "[%c] All", _channelMask == 0 ? 'x' : ' ');
  _selectItems[0] = {_selectLabels[0]};
  for (uint8_t ch = 1; ch <= 13; ++ch) {
    snprintf(_selectLabels[ch], sizeof(_selectLabels[ch]), "[%c] Channel %u",
             (_channelMask & (1u << (ch - 1))) ? 'x' : ' ', ch);
    _selectItems[ch] = {_selectLabels[ch]};
  }
  if (preserveSelection) { setCount(14); render(); }
  else setItems(_selectItems, 14);
}

// Clients/Stations mode: a one-shot AP scan whose result the user picks from to
// scope the station scan to a single AP. Reuses _entries for the AP records and
// _scanItems for the list ("All" on top, then the APs). Channels / Min Signal
// apply; there is no security filter in this mode.
void WifiAnalyzerScreen::_showApFilter()
{
  _state = STATE_AP_FILTER;
  strncpy(_title, "Scanner", sizeof(_title));
  render();
  ShowStatusAction::show("Scanning...", 0);

  WiFi.mode(WIFI_STA);
  WiFi.scanDelete();
  int total = WiFi.scanNetworks();
  _entryCount = 0;
  for (int i = 0; i < total && _entryCount < MAX_SCAN; ++i) {
    const int rssi = (int)WiFi.RSSI(i);
    if (!_passesFilters((uint8_t)WiFi.encryptionType(i), false, rssi, (uint8_t)WiFi.channel(i)))
      continue;
    WifiEntry& e = _entries[_entryCount++];
    snprintf(e.ssid,    sizeof(e.ssid),    "%s", WiFi.SSID(i).c_str());
    snprintf(e.bssid,   sizeof(e.bssid),   "%s", WiFi.BSSIDstr(i).c_str());
    snprintf(e.channel, sizeof(e.channel), "%d", (int)WiFi.channel(i));
    snprintf(e.bssidDisplay, sizeof(e.bssidDisplay), "%s CH%d", e.bssid, (int)WiFi.channel(i));
    e.rssiValue = rssi;
  }
  WiFi.scanDelete();

  // Build the picker: index 0 = "All" (clear the filter), then one AP per row,
  // laid out exactly like the main scan list. The highlighted row marks the
  // current choice (All, or the AP in effect).
  _scanItems[0] = {"All"};
  uint8_t sel = 0;
  for (int i = 0; i < _entryCount; ++i) {
    _scanItems[i + 1]                 = {_entries[i].ssid, _entries[i].bssidDisplay};
    _scanItems[i + 1].rssi            = (int16_t)_entries[i].rssiValue;
    _scanItems[i + 1].hasRssi         = true;
    _scanItems[i + 1].sublabelMarquee = true;
    if (_apFilterSet) {
      unsigned v[6] = {0};
      sscanf(_entries[i].bssid, "%02x:%02x:%02x:%02x:%02x:%02x",
             &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
      bool match = true;
      for (int k = 0; k < 6; ++k) if ((uint8_t)v[k] != _apFilterBssid[k]) { match = false; break; }
      if (match) sel = (uint8_t)(i + 1);
    }
  }
  if (!_entryCount) ShowStatusAction::show("No networks found");
  setItems(_scanItems, _entryCount + 1, sel);
}

bool WifiAnalyzerScreen::_filtersActive() const
{
  return (!_stationMode && _filterMask) || (_stationMode && _apFilterSet) ||
         _channelMask || _minSignal;
}

// authmode / wps only matter in Access Points mode.
bool WifiAnalyzerScreen::_passesFilters(uint8_t authmode, bool wps, int rssi, uint8_t channel) const
{
  if (_minSignal && rssi < _minSignal) return false;
  if (_channelMask && (channel < 1 || channel > 13 || !(_channelMask & (1u << (channel - 1)))))
    return false;
  if (_stationMode) return true;

  if ((_filterMask & FILTER_WPS) && !wps) return false;
  const uint8_t security = _filterMask & (FILTER_OPEN | FILTER_WEP | FILTER_WPA | FILTER_WPA3);
  if (!security) return true;
  switch (authmode) {
    case WIFI_AUTH_OPEN:         return security & FILTER_OPEN;
    case WIFI_AUTH_WEP:          return security & FILTER_WEP;
    case WIFI_AUTH_WPA_PSK:
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK: return security & FILTER_WPA;
    case WIFI_AUTH_WPA3_PSK:     return security & FILTER_WPA3;
    case WIFI_AUTH_WPA2_WPA3_PSK:return security & (FILTER_WPA | FILTER_WPA3);
    default:                     return false;  // Enterprise, WAPI: not in the list
  }
}

void WifiAnalyzerScreen::_scanStations()
{
  _stationCount = 0;
  _anCount = 0;
  _anAssocOnly = _apFilterSet;
  memcpy(_anTarget, _apFilterBssid, 6);
  _anApNameCount = 0;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();   // drop any STA association/auto-reconnect so the sweep owns the radio
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(&_anStationCb);
  esp_wifi_set_promiscuous(true);
  // With an AP filter set, the clients live on that AP's channel: camp there for
  // the whole budget. A 13-channel hop spends only ~1 s/channel and misses most
  // of a single AP's clients. Without a filter, sweep all channels as before.
  if (_apFilterSet && _apFilterChannel >= 1 && _apFilterChannel <= 13) {
    _anChannel = _apFilterChannel;
    esp_wifi_set_channel(_apFilterChannel, WIFI_SECOND_CHAN_NONE);
    for (uint8_t slice = 0; slice < 26; ++slice) delay(500);   // ~13 s on the AP channel
  } else {
    // Two complete sweeps; retain discoveries between passes.
    for (uint8_t pass = 0; pass < 2; ++pass) {
      for (uint8_t ch = 1; ch <= 13; ++ch) {
        if (_channelMask && !(_channelMask & (1u << (ch - 1)))) continue;  // Channels filter
        _anChannel = ch;
        esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
        delay(500);
      }
    }
  }
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  const uint8_t count = _anCount;
  for (uint8_t i = 0; i < count && _stationCount < MAX_STATIONS; ++i) {
    const auto& src = _anStations[i];
    if (!_passesFilters(0, false, src.rssi, src.channel)) continue;
    // Access Points filter: keep only stations seen associated with that AP.
    if (_apFilterSet && (!src.hasAp || memcmp(src.bssid, _apFilterBssid, 6) != 0)) continue;
    auto& dst = _stations[_stationCount++];
    memcpy(dst.mac, src.mac, 6);
    memcpy(dst.bssid, src.bssid, 6);
    dst.rssi = src.rssi;
    dst.channel = src.channel;
    dst.hasAp = src.hasAp;
    snprintf(dst.macText, sizeof(dst.macText), "%02X:%02X:%02X:%02X:%02X:%02X",
             src.mac[0], src.mac[1], src.mac[2], src.mac[3], src.mac[4], src.mac[5]);
    snprintf(dst.sublabel, sizeof(dst.sublabel), "CH%u", (unsigned)src.channel);
  }
  // Sort only after capture ends: callback indices remain stable during scanning.
  for (uint8_t i = 1; i < _stationCount; ++i) {
    auto station = _stations[i];
    uint8_t j = i;
    while (j > 0 && _stations[j - 1].rssi < station.rssi) {
      _stations[j] = _stations[j - 1];
      --j;
    }
    _stations[j] = station;
  }
  if (!_stationCount)
    ShowStatusAction::show(_filtersActive() && count ? "No stations match the filters"
                                                     : "No stations found");

  // With an AP filter, queue a vendor lookup per station (shown as the sublabel
  // in place of "CHx"); the pump in onUpdate resolves them one at a time.
  _vendorPending = -1;
  if (_apFilterSet) {
    _vendorCount = (uint8_t)_stationCount;
    for (int i = 0; i < _stationCount; ++i) {
      memcpy(_vendorMacs[i], _stations[i].mac, 6);
      if (_stations[i].mac[0] & 0x02) {
        // Locally-administered (randomized) MAC: no real OUI to resolve, so
        // label it as such instead of leaving the channel showing.
        strncpy(_stations[i].sublabel, "Random MAC", sizeof(_stations[i].sublabel) - 1);
        _stations[i].sublabel[sizeof(_stations[i].sublabel) - 1] = '\0';
        _vendorDone[i] = true;
      } else {
        // Real MAC: leave the sublabel blank (not "CHx") until the vendor
        // resolves; unknown OUIs simply stay blank.
        _stations[i].sublabel[0] = '\0';
        _vendorDone[i] = false;
      }
    }
  } else {
    _vendorCount = 0;
  }

  _showScan();
}

void WifiAnalyzerScreen::_showStationDetails(int index)
{
  const auto& sta = _stations[index];
  auto* details = new WifiTrafficAnalyzerDetailsScreen();
  const char* apSsid = nullptr;
  if (sta.hasAp) {
    for (uint8_t i = 0; i < _anApNameCount; ++i) {
      if (memcmp(_anApNames[i].bssid, sta.bssid, 6) == 0) {
        apSsid = _anApNames[i].ssid;
        break;
      }
    }
  }
  details->configureStation(sta.mac, sta.rssi, sta.channel,
                            sta.hasAp ? sta.bssid : nullptr, apSsid);
  Screen.push(details);
}

// The scanner displays a completed snapshot, unlike the live Traffic Monitor.
// A short press on a result opens the same target actions without a pause step.
void WifiAnalyzerScreen::_openOptions(int index)
{
  uint16_t allowed = WifiTargetActions::DETAILS | WifiTargetActions::MONITOR |
                     WifiTargetActions::SNIFFER | WifiTargetActions::FOX_HUNT |
                     WifiTargetActions::DEAUTH | WifiTargetActions::CSA;
  // AP-only extras: join the network, open its live client list, and the
  // AP-targeted Quiet DoS. Clients sits next to Details, Quiet DoS next to CSA.
  if (!_stationMode)
    allowed |= WifiTargetActions::CONNECT | WifiTargetActions::CLIENTS |
               WifiTargetActions::QUIET_DOS;

  const auto action = WifiTargetActions::choose(allowed);
  // The popup wipes its area to black and does not restore the list.
  render();
  if (action == WifiTargetActions::NONE) return;

  // Keep the scanner's existing Details screens and their navigation intact.
  if (action == WifiTargetActions::DETAILS) {
    if (_stationMode) _showStationDetails(index);
    else _showClients(index);
    return;
  }

  WifiTarget target;
  if (_stationMode) {
    const auto& station = _stations[index];
    target.client  = true;
    target.channel = station.channel;
    memcpy(target.mac, station.mac, 6);
    if (station.hasAp) {
      target.hasAp = true;
      memcpy(target.bssid, station.bssid, 6);
      for (uint8_t i = 0; i < _anApNameCount; ++i) {
        if (memcmp(_anApNames[i].bssid, station.bssid, 6) == 0) {
          strncpy(target.ssid, _anApNames[i].ssid, sizeof(target.ssid) - 1);
          break;
        }
      }
    }
  } else {
    const auto& ap = _entries[index];
    unsigned bytes[6] = {};
    if (sscanf(ap.bssid, "%02x:%02x:%02x:%02x:%02x:%02x",
               &bytes[0], &bytes[1], &bytes[2], &bytes[3], &bytes[4], &bytes[5]) != 6)
      return;
    target.client = false;
    for (int i = 0; i < 6; ++i) target.mac[i] = target.bssid[i] = (uint8_t)bytes[i];
    strncpy(target.ssid, ap.ssid, sizeof(target.ssid) - 1);
    target.channel = (uint8_t)atoi(ap.channel);
  }

  WifiTargetActions::open(action, target);
  if (action == WifiTargetActions::CONNECT) render();
}

void WifiAnalyzerScreen::_doScan()
{
  _state = STATE_SCAN;
  strncpy(_title, "Scanner", sizeof(_title));
  render();
  ShowStatusAction::show("Scanning...", 0);
  if (_stationMode) { _scanStations(); return; }

  WiFi.mode(WIFI_STA);
  WiFi.scanDelete();
  int total = WiFi.scanNetworks();

  _entryCount = 0;
  if (total <= 0) {
    ShowStatusAction::show("No networks found");
    _showScan();
    return;
  }

  // Filters apply to every result; the list keeps up to MAX_SCAN matches
  // (the scan is sorted by signal).
  for (int i = 0; i < total && _entryCount < MAX_SCAN; i++) {
    const int rssi = (int)WiFi.RSSI(i);
    const auto* rec = static_cast<const wifi_ap_record_t*>(WiFi.getScanInfoByIndex(i));
    const bool wps = rec && rec->wps;
    if (!_passesFilters((uint8_t)WiFi.encryptionType(i), wps, rssi, (uint8_t)WiFi.channel(i)))
      continue;
    WifiEntry& e = _entries[_entryCount++];

    snprintf(e.ssid,    sizeof(e.ssid),    "%s", WiFi.SSID(i).c_str());
    snprintf(e.bssid,   sizeof(e.bssid),   "%s", WiFi.BSSIDstr(i).c_str());
    snprintf(e.rssi,    sizeof(e.rssi),    "[%d] %s", rssi, _strengthLabel(rssi));
    snprintf(e.channel, sizeof(e.channel), "%d", (int)WiFi.channel(i));
    snprintf(e.bssidDisplay, sizeof(e.bssidDisplay), "%s CH%d", e.bssid, (int)WiFi.channel(i));
    e.rssiValue = rssi;

    switch (WiFi.encryptionType(i)) {
      case WIFI_AUTH_OPEN:           snprintf(e.encryption, sizeof(e.encryption), "OPEN");            break;
      case WIFI_AUTH_WEP:            snprintf(e.encryption, sizeof(e.encryption), "WEP");             break;
      case WIFI_AUTH_WPA_PSK:        snprintf(e.encryption, sizeof(e.encryption), "WPA_PSK");         break;
      case WIFI_AUTH_WPA2_PSK:       snprintf(e.encryption, sizeof(e.encryption), "WPA2_PSK");        break;
      case WIFI_AUTH_WPA_WPA2_PSK:   snprintf(e.encryption, sizeof(e.encryption), "WPA_WPA2_PSK");    break;
      case WIFI_AUTH_WPA2_ENTERPRISE:snprintf(e.encryption, sizeof(e.encryption), "WPA2_ENTERPRISE"); break;
      case WIFI_AUTH_WPA3_PSK:       snprintf(e.encryption, sizeof(e.encryption), "WPA3_PSK");        break;
      default:                       snprintf(e.encryption, sizeof(e.encryption), "UNKNOWN");         break;
    }
  }

  WiFi.scanDelete();
  if (_entryCount == 0) ShowStatusAction::show("No networks match the filters");

  int na = Achievement.inc("wifi_analyzer_scan");
  if (na == 1) Achievement.unlock("wifi_analyzer_scan");
  if (_entryCount >= 20) {
    int n20 = Achievement.inc("wifi_analyzer_20aps");
    if (n20 == 1) Achievement.unlock("wifi_analyzer_20aps");
  }

  _showScan();
}

void WifiAnalyzerScreen::_rebuildScanItems()
{
  // "Filtered" next to Rescan, so a short list isn't mistaken for an empty air.
  _scanItems[0] = {"Rescan", _filtersActive() ? "Filtered" : nullptr};
  if (_stationMode) {
    for (int i = 0; i < _stationCount; ++i) {
      _scanItems[i + 1] = {_stations[i].macText, _stations[i].sublabel};
      _scanItems[i + 1].rssi = _stations[i].rssi;
      _scanItems[i + 1].hasRssi = true;
    }
    return;
  }
  for (int i = 0; i < _entryCount; i++) {
    _scanItems[i + 1]              = {_entries[i].ssid, _entries[i].bssidDisplay};
    _scanItems[i + 1].rssi         = (int16_t)_entries[i].rssiValue;
    _scanItems[i + 1].hasRssi      = true;
    _scanItems[i + 1].sublabelMarquee = true;
  }
}

void WifiAnalyzerScreen::_showScan(uint8_t selIdx)
{
  _state = STATE_SCAN;
  strncpy(_title, "Scanner", sizeof(_title));

  _rebuildScanItems();
  uint8_t count = (_stationMode ? _stationCount : _entryCount) + 1;
  if (selIdx >= count) selIdx = 0;
  setItems(_scanItems, count, selIdx);        // keep the highlight on return from Details
}

void WifiAnalyzerScreen::_showClients(int index)
{
  _selectedAp = index;
  _state      = STATE_CLIENTS;

  // Parse the selected AP's BSSID + channel and reset the shared store.
  unsigned v[6] = {0};
  sscanf(_entries[index].bssid, "%02x:%02x:%02x:%02x:%02x:%02x",
         &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
  portENTER_CRITICAL(&_cliMux);
  for (int i = 0; i < 6; i++) _targetBssid[i] = (uint8_t)v[i];
  _cliCount = 0;
  portEXIT_CRITICAL(&_cliMux);
  _apRssi = 0;
  _apWps = -1;
  _apMgmtFrames = 0;

  _vendorCount = 0;
  _vendorPending = -1;
  memset(_vendorDone, 0, sizeof(_vendorDone));
  memset(_vendorNames, 0, sizeof(_vendorNames));
  _lastClientCount   = -1;
  _lastRssiShown     = 1;
  _lastClientRefresh = millis();
  _scrollView.resetScroll();

  int ch = atoi(_entries[index].channel);
  if (ch < 1) ch = 1;

  WiFi.mode(WIFI_MODE_STA);
  WiFi.disconnect();   // drop any STA association/auto-reconnect so the radio holds the AP channel
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_promiscuous_rx_cb(&_clientSnifferCb);
  esp_wifi_set_channel((uint8_t)ch, WIFI_SECOND_CHAN_NONE);

  setItems(nullptr, 0);     // hand the body over to the scroll view
  _refreshClients(true);    // build the info rows + "Listening..." and render
}

void WifiAnalyzerScreen::_stopClients()
{
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  delay(10);
  esp_wifi_set_promiscuous(false);
}

void WifiAnalyzerScreen::_refreshClients(bool force)
{
  // Details shows the live client count only, so read it under the lock
  // without copying the MAC store (String allocation stays outside the lock).
  _pruneClients();
  uint8_t n;
  portENTER_CRITICAL(&_cliMux);
  n = _cliCount;
  portEXIT_CRITICAL(&_cliMux);

  const int rssi = _apRssi;
  const int wps  = _apWps;

  // Nothing new to show — skip the rebuild and the full-body redraw.
  if (!force && (int)n == _lastClientCount &&
      rssi == _lastRssiShown && wps == _lastWpsShown) return;
  _lastClientCount = n;
  _lastRssiShown   = rssi;
  _lastWpsShown    = wps;

  // Live RSSI from the AP's own frames; falls back to the scan value until the
  // first beacon lands on this channel.
  if (rssi != 0) {
    snprintf(_rssiRow, sizeof(_rssiRow), "[%d] %s", rssi, _strengthLabel(rssi));
  } else {
    snprintf(_rssiRow, sizeof(_rssiRow), "%s", _entries[_selectedAp].rssi);
  }

  // AP details (kept visible regardless of client count).
  _rows[0] = {"SSID",       _entries[_selectedAp].ssid};
  _rows[1] = {"BSSID",      _entries[_selectedAp].bssid};
  _rows[2] = {"RSSI",       _rssiRow};
  _rows[3] = {"Channel",    _entries[_selectedAp].channel};
  _rows[4] = {"Encryption", _entries[_selectedAp].encryption};
  _rows[5] = {"WPS",        wps > 0 ? String("Yes") :
                            (wps == 0 ? String("No") : String("Detecting..."))};

  // Connected-client count only. The MAC list lives in the "Clients" action
  // (the live Traffic Analyzer view); Details stays a summary of the AP.
  _rows[INFO_ROWS] = {"Clients", n > 0 ? String((unsigned)n)
                                       : String("Listening...")};
  _scrollView.setRows(_rows, INFO_ROWS + 1);

  strncpy(_title, "Scanner", sizeof(_title));
  render();
}

void WifiAnalyzerScreen::_pumpStationVendors()
{
  if (!_stationMode || !_apFilterSet || _state != STATE_SCAN) return;
  auto& resolver = VendorResolver::instance();
  if (_vendorPending >= 0) {
    VendorResolver::Result result;
    const int i = _vendorPending;
    if (!resolver.poll(_vendorMacs[i], result)) return;
    _vendorPending = -1;
    _vendorDone[i] = true;
    if (i < _stationCount && memcmp(_vendorMacs[i], _stations[i].mac, 6) == 0) {
      // Overwrite the blank sublabel; the ListItem already points at this buffer,
      // so a redraw shows it without disturbing scroll or selection. A failed
      // lookup reads "Unknown".
      const char* name = (result.found && result.name[0]) ? result.name : "Unknown";
      strncpy(_stations[i].sublabel, name, sizeof(_stations[i].sublabel) - 1);
      _stations[i].sublabel[sizeof(_stations[i].sublabel) - 1] = '\0';
      render();
    }
  }
  for (int i = 0; i < _vendorCount; ++i) {
    if (_vendorDone[i]) continue;
    if (resolver.request(_vendorMacs[i])) _vendorPending = i;
    return;
  }
}

void WifiAnalyzerScreen::_updateClientVendors()
{
  auto& resolver = VendorResolver::instance();
  if (_vendorPending >= 0) {
    VendorResolver::Result result;
    const int i = _vendorPending;
    if (!resolver.poll(_vendorMacs[i], result)) return;
    _vendorPending = -1;
    _vendorDone[i] = true;
    if (result.found && result.name[0]) {
      // Fixed-width column: never overlap the 17-character MAC address.
      strncpy(_vendorNames[i], result.name, sizeof(_vendorNames[i]) - 1);
      _vendorNames[i][sizeof(_vendorNames[i]) - 1] = '\0';
      _refreshClients(true); // setRows preserves scroll offset
    }
  }
  // One outstanding request at a time: the shared resolver has a single
  // pending-result slot, so never overwrite it with a batch of MACs.
  for (uint8_t i = 0; i < _vendorCount; ++i) {
    if (_vendorDone[i]) continue;
    if (resolver.request(_vendorMacs[i])) _vendorPending = i;
    return;
  }
}
