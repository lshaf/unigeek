#include "screens/wifi/WifiApScreen.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "core/ConfigManager.h"
#include "core/AchievementManager.h"
#include "screens/wifi/WifiMenuScreen.h"
#include "ui/actions/InputTextAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/actions/ShowQrCodeAction.h"
#include "ui/components/QrCodeRenderer.h"
#include <WiFi.h>

// ── Lifecycle ──────────────────────────────────────────────────────────────

void WifiApScreen::onInit()
{
  _showMenu();
}

void WifiApScreen::onUpdate()
{
  if (_state == STATE_LOG && millis() - _lastDraw > 500) {
    render();
    _lastDraw = millis();
  }

  if (_state == STATE_MENU) {
    ListScreen::onUpdate();
  } else if (_state == STATE_QR) {
    // Keep services running, wait for dismiss
#ifdef DEVICE_HAS_KEYBOARD
    if (Uni.Keyboard && Uni.Keyboard->available()) {
      Uni.Keyboard->getKey();
      QrCodeRenderer::clear();
      _state = STATE_LOG;
      render();
      return;
    }
#endif
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_UP || dir == INavigation::DIR_DOWN) {
        _qrInverted = !_qrInverted;
        _showWifiQR();
      } else {
        QrCodeRenderer::clear();
        _state = STATE_LOG;
        render();
      }
    }
  } else {
    // STATE_LOG
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) {
        _stopAP();
      } else if (dir == INavigation::DIR_DOWN) {
        unsigned long now = millis();
        if (now - _firstPress > 2000) {
          _pressCount = 0;
        }
        if (_pressCount == 0) _firstPress = now;
        _pressCount++;
        if (_pressCount >= 3) {
          _pressCount = 0;
          _showWifiQR();
        }
      } else {
        _pressCount = 0;
      }
    }
  }
}

void WifiApScreen::onRender()
{
  if (_state == STATE_LOG || _state == STATE_QR) { _drawLog(); return; }
  ListScreen::onRender();
}

void WifiApScreen::onItemSelected(uint8_t index)
{
  if (_state != STATE_MENU) return;

  switch (index) {
    case 0: { // SSID
      String ssid = InputTextAction::popup("SSID", Config.get(APP_CONFIG_WIFI_AP_SSID, APP_CONFIG_WIFI_AP_SSID_DEFAULT));
      render();
      if (InputTextAction::wasCancelled()) { render(); return; }
      if (ssid.isEmpty()) {
        ShowStatusAction::show("SSID not set");
        render();
        return;
      }
      if (ssid.length() > 32) {
        ShowStatusAction::show("SSID too long (max 32)", 1500);
        render();
        return;
      }
      Config.set(APP_CONFIG_WIFI_AP_SSID, ssid);
      Config.save(Uni.Storage);
      _showMenu();
      break;
    }
    case 1: { // Password
      String pwd = InputTextAction::popup("Password", Config.get(APP_CONFIG_WIFI_AP_PASSWORD, APP_CONFIG_WIFI_AP_PASSWORD_DEFAULT));
      render();
      if (InputTextAction::wasCancelled()) { render(); return; }
      if (pwd.length() > 0 && pwd.length() < 8) {
        ShowStatusAction::show("Min 8 chars or empty for Open", 1500);
        render();
        return;
      }
      if (pwd.length() > 63) {
        ShowStatusAction::show("Password too long (max 63)", 1500);
        render();
        return;
      }
      Config.set(APP_CONFIG_WIFI_AP_PASSWORD, pwd);
      Config.save(Uni.Storage);
      _showMenu();
      break;
    }
    case 2: { // Hidden toggle
      _hidden = !_hidden;
      _menuItems[2].sublabel = _hidden ? "On" : "Off";
      render();
      break;
    }
    case 3: { // File Manager toggle
      if (!_fileManagerEnabled) {
        String indexPath = String(SharedWebServer::FM_PATH) + "/index.htm";
        if (!Uni.Storage || !Uni.Storage->exists(indexPath.c_str())) {
          ShowStatusAction::show("Web files not installed", 1500);
          render();
          break;
        }
      }
      _fileManagerEnabled = !_fileManagerEnabled;
      _menuItems[3].sublabel = _fileManagerEnabled ? "On" : "Off";
      render();
      break;
    }
    case 4: { // Start
      _startAP();
      break;
    }
  }
}

void WifiApScreen::onBack()
{
  if (_state == STATE_LOG) {
    _stopAP();
    return;
  }
  Screen.goBack();
}

// ── Private ────────────────────────────────────────────────────────────────

void WifiApScreen::_showMenu()
{
  _state       = STATE_MENU;
  _ssidSub     = Config.get(APP_CONFIG_WIFI_AP_SSID, APP_CONFIG_WIFI_AP_SSID_DEFAULT);
  String pwd   = Config.get(APP_CONFIG_WIFI_AP_PASSWORD, APP_CONFIG_WIFI_AP_PASSWORD_DEFAULT);
  _passwordSub = pwd.isEmpty() ? "-" : pwd;
  _menuItems[0] = {"SSID",         _ssidSub.isEmpty() ? "-" : _ssidSub.c_str()};
  _menuItems[1] = {"Password",     _passwordSub.c_str()};
  _menuItems[2] = {"Hidden",       _hidden ? "On" : "Off"};
  _menuItems[3] = {"File Manager", _fileManagerEnabled ? "On" : "Off"};
  _menuItems[4] = {"Start"};
  setItems(_menuItems, 5);
}

void WifiApScreen::_startAP()
{
  String ssid = Config.get(APP_CONFIG_WIFI_AP_SSID, APP_CONFIG_WIFI_AP_SSID_DEFAULT);
  String pwd  = Config.get(APP_CONFIG_WIFI_AP_PASSWORD, APP_CONFIG_WIFI_AP_PASSWORD_DEFAULT);

  WiFi.mode(WIFI_MODE_AP);
  WiFi.softAPConfig(
    IPAddress(10, 0, 0, 1),
    IPAddress(10, 0, 0, 1),
    IPAddress(255, 255, 255, 0)
  );
  WiFi.softAP(ssid.c_str(), pwd.c_str(), 1, _hidden);

  // Start File Manager if enabled
  if (_fileManagerEnabled) {
    if (!Uni.Server.enableFileManager()) {
      _fileManagerEnabled = false;
    }
  }

  int n = Achievement.inc("wifi_ap_started");
  if (n == 1) Achievement.unlock("wifi_ap_started");

  _showLog();
}

void WifiApScreen::_stopAP()
{
  if (_fileManagerEnabled) {
    Uni.Server.disableFileManager();
  }
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_MODE_STA);
  _fileManagerEnabled = false;
  _log.clear();
  _lastDraw    = 0;
  _pressCount  = 0;
  _firstPress  = 0;
  _qrInverted  = false;
  ShowStatusAction::show("Stopped", 1500);
  _showMenu();
}

void WifiApScreen::_showWifiQR()
{
  _state = STATE_QR;
  String ssid = Config.get(APP_CONFIG_WIFI_AP_SSID, APP_CONFIG_WIFI_AP_SSID_DEFAULT);
  String pwd  = Config.get(APP_CONFIG_WIFI_AP_PASSWORD, APP_CONFIG_WIFI_AP_PASSWORD_DEFAULT);
  String content = "WIFI:T:";
  if (pwd.isEmpty()) {
    content += "nopass;S:" + ssid + ";;";
  } else {
    content += "WPA;S:" + ssid + ";P:" + pwd + ";;";
  }
  QrCodeRenderer::draw(ssid.c_str(), content.c_str(), _qrInverted);
}

void WifiApScreen::_showLog()
{
  _state = STATE_LOG;
  _log.clear();

  String ssid = Config.get(APP_CONFIG_WIFI_AP_SSID, APP_CONFIG_WIFI_AP_SSID_DEFAULT);
  char apLabel[60];
  snprintf(apLabel, sizeof(apLabel), "AP: %s", ssid.c_str());
  _log.addLine(apLabel);

  if (_fileManagerEnabled) {
    char fmBuf[60];
    snprintf(fmBuf, sizeof(fmBuf), "File Manager: unigeek.local / %s:8000",
             WiFi.softAPIP().toString().c_str());
    _log.addLine(fmBuf);
  }

  _log.addLine("");
  _log.addLine("[Down 3x (2 s)] WiFi QR");
  _log.addLine("Waiting for clients...");

  _pressCount = 0;
  _firstPress = 0;
  _drawLog();
}

// ── Log ────────────────────────────────────────────────────────────────────

void WifiApScreen::_drawLog()
{
  auto* self = this;
  _log.draw(Uni.Lcd, bodyX(), bodyY(), bodyW(), bodyH(),
    [](Sprite& sp, int barY, int w, void* ud) {
      auto* s = static_cast<WifiApScreen*>(ud);
      sp.setTextColor(TFT_GREEN, TFT_BLACK);
      sp.setTextDatum(TL_DATUM);
      sp.drawString("AP", 2, barY);
      sp.setTextDatum(TR_DATUM);
      sp.drawString(WiFi.softAPIP().toString(), w - 2, barY);
    }, self);
}
