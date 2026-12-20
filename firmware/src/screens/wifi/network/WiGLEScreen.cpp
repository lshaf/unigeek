#include "screens/wifi/network/WiGLEScreen.h"
#include <WiFi.h>
#include "core/ScreenManager.h"
#include "core/AchievementManager.h"
#include "screens/wifi/network/NetworkMenuScreen.h"
#include "ui/actions/InputTextAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "utils/gps/MapPickerUtil.h"

void WiGLEScreen::onInit() {
  int n = Achievement.inc("wifi_wigle_visit");
  if (n == 1) Achievement.unlock("wifi_wigle_visit");
  _showMenu();
}

void WiGLEScreen::onUpdate() {
  if (_state == STATE_STATS) {
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) {
        _showMenu();
      } else {
        _statsView.onNav(dir);
      }
    }
    return;
  }
  if (_state == STATE_MAP) {
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK) {
        _map.reset();
        _showMapPickMenu();
        render();
        return;
      }
      if (_map.onNav(dir) == WardriveMapView::NAV_HANDLED) render();
    }
    return;
  }
  ListScreen::onUpdate();
}

void WiGLEScreen::onRender() {
  if (_state == STATE_STATS) {
    _statsView.render(bodyX(), bodyY(), bodyW(), bodyH());
    return;
  }
  if (_state == STATE_MAP) {
    _map.render(bodyX(), bodyY(), bodyW(), bodyH());
    return;
  }
  ListScreen::onRender();
}

void WiGLEScreen::onBack() {
  if (_state == STATE_UPLOAD || _state == STATE_MAP_PICK) {
    _showMenu();
    return;
  }
  if (_state == STATE_MAP) {
    _map.reset();
    _showMapPickMenu();
    render();
    return;
  }
  Screen.goBack();
}

void WiGLEScreen::onItemSelected(uint8_t index) {
  if (_state == STATE_MENU) {
    _menuIndex = index;
    switch (index) {
      case 0:
        _editToken();
        render();
        break;
      case 1:
        _showStats();
        render();
        break;
      case 2:
        _showUploadMenu();
        render();
        break;
      case 3:
        _showMapPickMenu();
        render();
        break;
    }
  } else if (_state == STATE_UPLOAD) {
    _uploadFile(index);
    render();
  } else if (_state == STATE_MAP_PICK) {
    _openMap(index);
  }
}

void WiGLEScreen::_showMenu() {
  _state = STATE_MENU;
  _tokenSub = WiGLEUtil::tokenSublabel(Uni.Storage);
  _menuItems[0] = {"WiGLE Token", _tokenSub.c_str()};
  setItems(_menuItems, 4, _menuIndex);
}

void WiGLEScreen::_editToken() {
  String current = WiGLEUtil::readToken(Uni.Storage);
  String token = InputTextAction::popup("WiGLE API Token", current);
  if (token.length() == 0) return;
  token.trim();
  WiGLEUtil::saveToken(Uni.Storage, token);
  _tokenSub = WiGLEUtil::tokenSublabel(Uni.Storage);
  _menuItems[0] = {"WiGLE Token", _tokenSub.c_str()};
  render();
  ShowStatusAction::show("Saved");
}

void WiGLEScreen::_showStats() {
  uint8_t count = WiGLEUtil::fetchStats(_statsRows, WiGLEUtil::MAX_STAT_ROWS);
  if (count == 0) return;

  _statsView.setRows(_statsRows, count);
  _state = STATE_STATS;
  render();
}

void WiGLEScreen::_showUploadMenu() {
  if (WiFi.status() != WL_CONNECTED) {
    ShowStatusAction::show("Not connected");
    return;
  }
  String token = WiGLEUtil::readToken(Uni.Storage);
  if (token.length() == 0) {
    ShowStatusAction::show("Token not set");
    return;
  }

  _state = STATE_UPLOAD;
  _fileCount = WiGLEUtil::listFiles(Uni.Storage, _fileNames, _fileLabels,
                                     _fileUploaded, WiGLEUtil::MAX_FILES);

  if (_fileCount == 0) {
    ShowStatusAction::show("No wardrive files");
    _showMenu();
    return;
  }

  for (uint8_t i = 0; i < _fileCount; i++) {
    _uploadItems[i] = {_fileLabels[i].c_str(), _fileUploaded[i] ? "Uploaded" : nullptr};
  }
  setItems(_uploadItems, _fileCount);
}

void WiGLEScreen::_showMapPickMenu() {
  if (!MapPickerUtil::ensureWifi()) return;

  _state = STATE_MAP_PICK;
  _fileCount = WiGLEUtil::listFiles(Uni.Storage, _fileNames, _fileLabels,
                                     _fileUploaded, WiGLEUtil::MAX_FILES);

  if (_fileCount == 0) {
    ShowStatusAction::show("No wardrive files");
    _showMenu();
    return;
  }

  for (uint8_t i = 0; i < _fileCount; i++) {
    _uploadItems[i] = {_fileLabels[i].c_str(), nullptr};
  }
  setItems(_uploadItems, _fileCount);
}

void WiGLEScreen::_openMap(uint8_t index) {
  if (index >= _fileCount) return;
  if (!_map.init(Uni.Storage, _fileNames[index])) {
    ShowStatusAction::show("No GPS fixes in file");
    return;
  }
  _state = STATE_MAP;
  render();
}

void WiGLEScreen::_uploadFile(uint8_t index) {
  if (index >= _fileCount) return;
  WiGLEUtil::uploadFile(Uni.Storage, _fileNames[index]);
  int n = Achievement.inc("gps_wigle_upload");
  if (n == 1)   Achievement.unlock("gps_wigle_upload");
  if (n == 5)   Achievement.unlock("gps_wigle_5");
  if (n == 20)  Achievement.unlock("gps_wigle_20");
  if (n == 50)  Achievement.unlock("gps_wigle_50");
  if (n == 100) Achievement.unlock("gps_wigle_100");
  _showUploadMenu();
}
