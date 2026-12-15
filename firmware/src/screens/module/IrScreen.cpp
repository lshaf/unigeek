//
// IR Remote Screen
//

#include "screens/module/IrScreen.h"
#include "ui/actions/ConfirmAction.h"
#include "ui/actions/ShowStatusAction.h"

#if defined(DEVICE_M5STICK_S3)
#include <M5PM1.h>
#include <Wire.h>
extern M5PM1 pm1;
static void _irAmpEnable(bool on) {
  // Class-D amp enable via M5PM1 GPIO3
  pm1.gpioSet(M5PM1_GPIO_NUM_3, M5PM1_GPIO_MODE_OUTPUT, on ? 1 : 0,
              M5PM1_GPIO_PULL_NONE, M5PM1_GPIO_DRIVE_PUSHPULL);
}
#endif

#include "core/AchievementManager.h"
#include "core/Device.h"
#include "core/IStorage.h"
#include "core/ScreenManager.h"
#include "core/PinConfigManager.h"
#include "screens/module/ModuleMenuScreen.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/actions/InputTextAction.h"
#include "ui/views/ProgressView.h"
#include "ui/actions/InputNumberAction.h"
#include "ui/actions/InputSelectAction.h"

IrScreen* IrScreen::_activeInstance = nullptr;

void IrScreen::onInit() {
  _txPin = (int8_t)PinConfig.getInt(PIN_CONFIG_IR_TX, PIN_CONFIG_IR_TX_DEFAULT);
  _rxPin = (int8_t)PinConfig.getInt(PIN_CONFIG_IR_RX, PIN_CONFIG_IR_RX_DEFAULT);

  render();
  ProgressView::init();
  ProgressView::progress("Starting IR...", 30);

  if (_pendingSendFile.length() > 0) {
    _openPendingSendFile();
    return;
  }
  ProgressView::finish();
  _showMenu();
}

// Launched from the File Manager: skip the menu and open the Send signal-list
// for a specific .ir file, ready to fire each command.
void IrScreen::_openPendingSendFile() {
  String file = _pendingSendFile;
  _pendingSendFile = "";

  if (_txPin < 0) {
    ShowStatusAction::show("TX pin not set");
    Screen.goBack();
    return;
  }
  #if defined(DEVICE_M5STICK_S3)
  if (_txPin == IR_TX_PIN) Uni.Power.setExtOutput(true);
  _irAmpEnable(true);
  #endif
  _ir.beginTx(_txPin);

  // Parent folder so BACK from the send-list returns to a browse of that dir.
  int slash = file.lastIndexOf('/');
  _browsePath = (slash > 0) ? file.substring(0, slash) : String(kRootPath);

  _loadAndShowSignals(file);
  if (_state != STATE_SEND_LIST) {   // read/parse failed — bounce back
    _ir.end();
    Screen.goBack();
  }
}

void IrScreen::_showMenu() {
  _state = STATE_MENU;
  _ir.end();
  #if defined(DEVICE_M5STICK_S3)
  Uni.Power.setExtOutput(false);
  _irAmpEnable(true);
  #endif
  strncpy(_titleBuf, "IR Remote", sizeof(_titleBuf));
  // Re-read pins in case they were changed under Settings > Pin Setting.
  _txPin = (int8_t)PinConfig.getInt(PIN_CONFIG_IR_TX, PIN_CONFIG_IR_TX_DEFAULT);
  _rxPin = (int8_t)PinConfig.getInt(PIN_CONFIG_IR_RX, PIN_CONFIG_IR_RX_DEFAULT);
  setItems(_menuItems, 3, _menuReturnIndex);
}

void IrScreen::onUpdate() {
  if (_state == STATE_RECEIVING) {
    IrUtil::Signal sig;
    if (_ir.receive(sig)) {
      if (_capturedCount < IrUtil::MAX_SIGNALS && !_isDuplicate(sig)) {
        sig.name = "Signal " + String(_capturedCount + 1);
        _captured[_capturedCount] = sig;
        _capturedCount++;
        #if defined(DEVICE_M5STICK_S3) && defined(IR_RX_PIN)
        if (Uni.Speaker && _rxPin != IR_RX_PIN) Uni.Speaker->playNotification();
        #else
        if (Uni.Speaker) Uni.Speaker->playNotification();
        #endif
        if (_capturedCount == 1) {
          int n = Achievement.inc("ir_receive_first");
          if (n == 1) Achievement.unlock("ir_receive_first");
        }
        _showReceiveList();
      }
      _ir.resumeReceive();
    }

    // Blink indicator
    if (millis() - _lastRender > 500) {
      _lastRender = millis();
      render();
    }
  }

  // Long-press to open action menu on send list signals
  if (_state == STATE_SEND_LIST && !_holdFired &&
      Uni.Nav->isPressed() && Uni.Nav->heldDuration() >= 1000) {
    _holdFired = true;
    if (_selectedIndex < _sendCount) {
      _onSendItemAction(_selectedIndex);
    }
    return;
  }

  if (_holdFired) {
    if (Uni.Nav->wasPressed()) {
      Uni.Nav->readDirection();
      _holdFired = false;
    }
    return;
  }

  ListScreen::onUpdate();
}

void IrScreen::onRender() {
  ListScreen::onRender();
  // While receiving with nothing captured yet the list is empty, so show a
  // prompt (like the NFC "Waiting for tag..."). Once a signal is captured the
  // list takes over and keeps growing as more arrive.
  if (_state == STATE_RECEIVING && _capturedCount == 0) {
    auto& lcd = Uni.Lcd;
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setTextDatum(MC_DATUM);
    lcd.drawString("Waiting for signal...", bodyX() + bodyW() / 2, bodyY() + bodyH() / 2);
    lcd.setTextDatum(TL_DATUM);
  }
}

void IrScreen::onBack() {
  if (_state == STATE_MENU) {
    _ir.end();
    #if defined(DEVICE_M5STICK_S3)
    Uni.Power.setExtOutput(GROVE_5V_OUTPUT);
    #endif
    Screen.goBack();
  } else if (_state == STATE_RECEIVING) {
    _ir.end();
    _showMenu();
  } else if (_state == STATE_SEND_BROWSE) {
    // Climb to parent if below kRootPath; at the screen's root, exit to menu.
    // Keeps the picker confined to /unigeek/ir — no whole-SD-card browse.
    if (_browsePath == kRootPath || _browsePath.length() == 0) {
      _showMenu();
    } else {
      int slash = _browsePath.lastIndexOf('/');
      String parent = (slash > 0) ? _browsePath.substring(0, slash) : kRootPath;
      _loadBrowseDir(parent);
    }
  } else if (_state == STATE_SEND_LIST) {
    _loadBrowseDir(_browsePath);
  } else {
    _showMenu();
  }
}

void IrScreen::onItemSelected(uint8_t index) {
  if (_state == STATE_MENU) {
    _menuReturnIndex = index;
    switch (index) {
      case 0: { // Receive
        if (_rxPin < 0) {
          ShowStatusAction::show("RX pin not set");
          render();
          return;
        }
        #if defined(DEVICE_M5STICK_S3)
        if (_rxPin == IR_RX_PIN || _txPin == IR_TX_PIN) {
          Uni.Power.setExtOutput(true);
          if (_rxPin == IR_RX_PIN) {
            _irAmpEnable(false);
            ShowStatusAction::show("Starting...", 2000);
          }
        }
        #endif
        _ir.beginRx(_rxPin);
        if (_txPin >= 0) _ir.beginTx(_txPin);
        _capturedCount = 0;
        _state = STATE_RECEIVING;
        setItems(_recvItems, 0);  // prime pointer once; _showReceiveList uses setCount after this
        break;
      }
      case 1: { // Send
        if (_txPin < 0) {
          ShowStatusAction::show("TX pin not set");
          render();
          return;
        }
        #if defined(DEVICE_M5STICK_S3)
        if (_txPin == IR_TX_PIN) Uni.Power.setExtOutput(true);
        #endif
        _ir.beginTx(_txPin);
        Uni.Storage->makeDir(kRootPath);
        _loadBrowseDir(kRootPath);
        break;
      }
      case 2: { // TV-B-Gone
        if (_txPin < 0) {
          ShowStatusAction::show("TX pin not set");
          render();
          return;
        }

        static constexpr InputSelectAction::Option regionOpts[] = {
          {"North America", "na"},
          {"Europe", "eu"},
        };
        const char* sel = InputSelectAction::popup("Region", regionOpts, 2);
        if (!sel) { render(); return; }
        render();

        #if defined(DEVICE_M5STICK_S3)
        if (_txPin == IR_TX_PIN) Uni.Power.setExtOutput(true);
        #endif
        _ir.beginTx(_txPin);
        _tvbCancelled = false;
        _activeInstance = this;
        _state = STATE_TVBGONE;
        {
          int n = Achievement.inc("ir_tvbgone");
          if (n == 1) Achievement.unlock("ir_tvbgone");
        }

        uint8_t region = (strcmp(sel, "na") == 0) ? 1 : 0;
        ProgressView::init();
        _ir.startTvBGone(region, _tvbProgressCb, _tvbCancelCb);

        _ir.end();
        ProgressView::finish();
        _activeInstance = nullptr;

        if (_tvbCancelled) {
          ShowStatusAction::show("Stopped", 1000);
        } else {
          ShowStatusAction::show("All codes sent", 1500);
          int n = Achievement.inc("ir_tvbgone_complete");
          if (n == 1) Achievement.unlock("ir_tvbgone_complete");
        }
        _showMenu();
        break;
      }
    }
    return;
  }

  if (_state == STATE_RECEIVING) {
    // Last item is "Save Remote"
    if (index == _capturedCount) {
      if (_capturedCount == 0) {
        ShowStatusAction::show("No signals captured");
        render();
        return;
      }
      String filename = InputTextAction::popup("File Name", "remote");
      if (filename.length() == 0) { render(); return; }

      String content = IrUtil::saveToString(_captured, _capturedCount);
      String path = String(kRootPath) + "/" + filename + ".ir";
      render();  // the name popup blanked the screen; restore the frame behind the status box
      Uni.Storage->makeDir(kRootPath);
      if (Uni.Storage->writeFile(path.c_str(), content.c_str())) {
        ShowStatusAction::show("Saved");
        {
          int n = Achievement.inc("ir_signal_saved");
          if (n == 1)  Achievement.unlock("ir_signal_saved");
          if (n == 5)  Achievement.unlock("ir_signal_saved_5");
          if (n == 20) Achievement.unlock("ir_signal_saved_20");
        }
        if (_capturedCount >= 20) {
          int n = Achievement.inc("ir_remote_collection");
          if (n == 1) Achievement.unlock("ir_remote_collection");
        }
      } else {
        ShowStatusAction::show("Failed");
      }
      _ir.end();
      _showMenu();
      return;
    }

    _onRecvItemAction(index);
    return;
  }

  if (_state == STATE_SEND_BROWSE) {
    if (index < _browser.count()) {
      if (_browser.entry(index).isDir) {
        _loadBrowseDir(_browser.entry(index).path);
      } else {
        _loadAndShowSignals(_browser.entry(index).path);
      }
    }
    return;
  }

  if (_state == STATE_SEND_LIST) {
    if (_sendDirty && index == _sendCount) {
      _saveSendFile();
      return;
    }
    if (index < _sendCount) {
      ShowStatusAction::show("Sending...", 0);
      _ir.sendSignal(_sendSignals[index]);
      delay(100);
      {
        int n = Achievement.inc("ir_send_first");
        if (n == 1) Achievement.unlock("ir_send_first");
      }
      ShowStatusAction::show("Sent", 800);
      render();
    }
    return;
  }
}

// ── Receive helpers ─────────────────────────────────────────────────────────

void IrScreen::_showReceiveList() {
  for (uint8_t i = 0; i < _capturedCount; i++) {
    _recvLabels[i] = _captured[i].name;
    _recvSublabels[i] = _signalSublabel(_captured[i]);
    _recvItems[i] = {_recvLabels[i].c_str(), _recvSublabels[i].c_str()};
  }
  _recvItems[_capturedCount] = {">> Save Remote", nullptr};
  setCount(_capturedCount + 1);  // update count, clamp selection — no render
  render();                      // one render at the current selection
}

bool IrScreen::_isDuplicate(const IrUtil::Signal& sig) {
  String fp = _signalFingerprint(sig);
  for (uint8_t i = 0; i < _capturedCount; i++) {
    if (_signalFingerprint(_captured[i]) == fp) return true;
  }
  return false;
}

String IrScreen::_signalFingerprint(const IrUtil::Signal& sig) {
  if (!sig.isRaw && sig.protocol.length() > 0) {
    return sig.protocol + ":" + String(sig.address, HEX) + ":" + String(sig.command, HEX);
  }
  return sig.rawData;
}

String IrScreen::_signalSublabel(const IrUtil::Signal& sig) {
  if (!sig.isRaw && sig.protocol.length() > 0) {
    char buf[24];
    snprintf(buf, sizeof(buf), "%s %04lX:%04lX", sig.protocol.c_str(),
             (unsigned long)sig.address, (unsigned long)sig.command);
    return String(buf);
  }
  // For raw, show frequency and data length
  int count = 1;
  for (int i = 0; i < (int)sig.rawData.length(); i++) {
    if (sig.rawData[i] == ' ') count++;
  }
  char buf[24];
  snprintf(buf, sizeof(buf), "RAW %uHz %dpts", sig.frequency, count);
  return String(buf);
}

void IrScreen::_onRecvItemAction(uint8_t index) {
  if (index >= _capturedCount) return;

  static constexpr InputSelectAction::Option actionOpts[] = {
    {"Replay", "replay"},
    {"Rename", "rename"},
    {"Delete", "delete"},
  };
  const char* sel = InputSelectAction::popup(_captured[index].name.c_str(), actionOpts, 3);

  if (!sel) {
    render();
    return;
  }

  if (strcmp(sel, "replay") == 0) {
    if (_txPin < 0) {
      ShowStatusAction::show("TX pin not set");
    } else {
      #if defined(DEVICE_M5STICK_S3)
      if (_txPin == IR_TX_PIN) Uni.Power.setExtOutput(true);
      #endif
      _ir.beginTx(_txPin);
      ShowStatusAction::show("Sending...", 0);
      _ir.sendSignal(_captured[index]);
      delay(100);
      {
        int n = Achievement.inc("ir_send_first");
        if (n == 1) Achievement.unlock("ir_send_first");
      }
      ShowStatusAction::show("Sent", 800);
    }
  } else if (strcmp(sel, "rename") == 0) {
    String newName = InputTextAction::popup("New Name", _captured[index].name);
    if (newName.length() > 0) {
      _captured[index].name = newName;
    }
  } else if (strcmp(sel, "delete") == 0) {
    if (!ConfirmAction::popup("Delete IR signal?", "This action cannot be undone")) { _showReceiveList(); return; }
    for (uint8_t i = index; i < _capturedCount - 1; i++) {
      _captured[i] = _captured[i + 1];
    }
    _capturedCount--;
  }

  _showReceiveList();
}

// ── Send — file browser ────────────────────────────────────────────────────

void IrScreen::_loadBrowseDir(const String& path) {
  _state = STATE_SEND_BROWSE;
  _browsePath = path;

  int lastSlash = path.lastIndexOf('/');
  String folderName = (lastSlash >= 0) ? path.substring(lastSlash + 1) : path;
  if (path == kRootPath) folderName = "IR Files";
  snprintf(_titleBuf, sizeof(_titleBuf), "%s", folderName.c_str());

  // Root at "/" so a ".." row is shown even at kRootPath, letting the picker
  // climb to the SD card and reach .ir files outside /unigeek/ir.
  _browser.root = "/";
  uint8_t n = _browser.load(this, path, ".ir");

  if (n == 0 && path == kRootPath) {
    ShowStatusAction::show("No IR files");
    _showMenu();
    return;
  }

  setItems(_browser.items(), n);
}

void IrScreen::_loadAndShowSignals(const String& filePath) {
  String content = Uni.Storage->readFile(filePath.c_str());
  if (content.length() == 0) {
    ShowStatusAction::show("Failed to read file");
    render();
    return;
  }

  _sendCount = IrUtil::loadFile(content, _sendSignals, IrUtil::MAX_SIGNALS);
  if (_sendCount == 0) {
    ShowStatusAction::show("No signals in file");
    render();
    return;
  }

  _sendFilePath = filePath;
  _sendDirty = false;

  // Update title to filename
  int lastSlash = filePath.lastIndexOf('/');
  String fileName = (lastSlash >= 0) ? filePath.substring(lastSlash + 1) : filePath;
  snprintf(_titleBuf, sizeof(_titleBuf), "%s", fileName.c_str());

  _state = STATE_SEND_LIST;
  _refreshSendList();
}

void IrScreen::_refreshSendList() {
  for (uint8_t i = 0; i < _sendCount; i++) {
    _sendLabels[i] = _sendSignals[i].name;
    _sendSublabels[i] = _signalSublabel(_sendSignals[i]);
    _sendItems[i] = {_sendLabels[i].c_str(), _sendSublabels[i].c_str()};
  }
  uint8_t total = _sendCount;
  if (_sendDirty) {
    _sendItems[_sendCount] = {">> Save Update", nullptr};
    total++;
  }
  setItems(_sendItems, total);
}

void IrScreen::_onSendItemAction(uint8_t index) {
  if (index >= _sendCount) return;

  static constexpr InputSelectAction::Option opts[] = {
    {"Replay", "replay"},
    {"Rename", "rename"},
    {"Delete", "delete"},
  };
  const char* sel = InputSelectAction::popup(_sendSignals[index].name.c_str(), opts, 3);
  if (!sel) { render(); return; }

  if (strcmp(sel, "replay") == 0) {
    ShowStatusAction::show("Sending...", 0);
    _ir.sendSignal(_sendSignals[index]);
    delay(100);
    {
      int n = Achievement.inc("ir_send_first");
      if (n == 1) Achievement.unlock("ir_send_first");
    }
    ShowStatusAction::show("Sent", 800);
  } else if (strcmp(sel, "rename") == 0) {
    String newName = InputTextAction::popup("New Name", _sendSignals[index].name);
    if (newName.length() > 0) {
      _sendSignals[index].name = newName;
      _sendDirty = true;
    }
  } else if (strcmp(sel, "delete") == 0) {
    if (!ConfirmAction::popup("Delete IR signal?", "This action cannot be undone")) { _refreshSendList(); return; }
    for (uint8_t i = index; i < _sendCount - 1; i++) {
      _sendSignals[i] = _sendSignals[i + 1];
    }
    _sendCount--;
    _sendDirty = true;
  }

  _refreshSendList();
}

void IrScreen::_saveSendFile() {
  String content = IrUtil::saveToString(_sendSignals, _sendCount);
  if (Uni.Storage->writeFile(_sendFilePath.c_str(), content.c_str())) {
    ShowStatusAction::show("Saved");
    _sendDirty = false;
  } else {
    ShowStatusAction::show("Failed");
  }
  _refreshSendList();
}

// ── TV-B-Gone callbacks ─────────────────────────────────────────────────────

void IrScreen::_tvbProgressCb(uint8_t current, uint8_t total) {
  if (!_activeInstance) return;
  int pct = (int)((uint32_t)current * 100 / total);
  char msg[32];
  snprintf(msg, sizeof(msg), "Sending %u / %u", current, total);
  ProgressView::progress(msg, pct);
}

bool IrScreen::_tvbCancelCb() {
  if (!_activeInstance) return true;
  Uni.update();
  if (Uni.Nav->wasPressed()) {
    auto dir = Uni.Nav->readDirection();
    if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) {
      _activeInstance->_tvbCancelled = true;
      return true;
    }
  }
  return false;
}
