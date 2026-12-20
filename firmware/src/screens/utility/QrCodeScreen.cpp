#include "screens/utility/QrCodeScreen.h"
#include "core/ScreenManager.h"
#include "core/AchievementManager.h"
#include "screens/utility/UtilityMenuScreen.h"
#include "ui/actions/InputTextAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/actions/ShowQrCodeAction.h"

void QrCodeScreen::onInit() {
  _state = STATE_MENU;
  _refreshMenu();
  setItems(_menuItems);
}

void QrCodeScreen::onBack() {
  if (_state == STATE_SELECT_FILE) {
    if (_currentPath == _qrPath || _currentPath.length() == 0) {
      _state = STATE_MENU;
      _refreshMenu();
      setItems(_menuItems, 3, 2);
      return;
    }
    int last = _currentPath.lastIndexOf('/');
    _currentPath = (last > 0) ? _currentPath.substring(0, last) : _qrPath;
    _scanFiles(_currentPath);
    return;
  }
  Screen.goBack();
}

void QrCodeScreen::onItemSelected(uint8_t index) {
  if (_state == STATE_MENU) {
    switch (index) {
      case 0:
        _mode = (_mode == MODE_WRITE) ? MODE_FILE : MODE_WRITE;
        _refreshMenu();
        render();
        break;
      case 1:
        _inverted = !_inverted;
        _refreshMenu();
        render();
        break;
      case 2:
        if (_mode == MODE_WRITE) {
          _generate();
        } else {
          if (!Uni.Storage || !Uni.Storage->isAvailable()) {
            ShowStatusAction::show("No storage available", 1500);
            render();
            return;
          }
          Uni.Storage->makeDir(_qrPath);
          _currentPath = _qrPath;
          _scanFiles(_currentPath);
        }
        break;
    }
  } else if (_state == STATE_SELECT_FILE) {
    if (index >= _browser.count()) return;
    if (_browser.entry(index).isDir) {
      _currentPath = _browser.entry(index).path;
      _scanFiles(_currentPath);
    } else {
      _generateFromFile(_browser.entry(index).path);
    }
  }
}

void QrCodeScreen::_refreshMenu() {
  _menuItems[0].sublabel = (_mode == MODE_WRITE) ? "Write" : "File";
  _menuItems[1].sublabel = _inverted ? "Yes" : "No";
}

void QrCodeScreen::_generate() {
  String text = InputTextAction::popup("QR Content");
  if (text.length() == 0) { render(); return; }
  ShowQrCodeAction::show(text.c_str(), text.c_str(), _inverted);
  int n = Achievement.inc("qr_write_generated");
  if (n == 1) Achievement.unlock("qr_write_generated");
  render();
}

void QrCodeScreen::_scanFiles(const String& path) {
  _state = STATE_SELECT_FILE;
  _currentPath = path;
  _browser.root = _qrPath;
  uint8_t n = _browser.load(this, path, nullptr, "FILE");
  if (n == 0) {
    ShowStatusAction::show("Failed to open directory", 1500);
    _state = STATE_MENU;
    render();
    return;
  }
  setItems(_browser.items(), n);
}

void QrCodeScreen::_generateFromFile(const String& path) {
  String data = Uni.Storage->readFile(path.c_str());
  if (data.isEmpty()) {
    ShowStatusAction::show("Failed", 1500);
    render();
    return;
  }
  if (data.length() > 1800) {
    ShowStatusAction::show("File too large", 1500);
    render();
    return;
  }

  ShowQrCodeAction::show(path.c_str(), data.c_str(), _inverted);
  int n = Achievement.inc("qr_file_generated");
  if (n == 1) Achievement.unlock("qr_file_generated");
  render();
}
