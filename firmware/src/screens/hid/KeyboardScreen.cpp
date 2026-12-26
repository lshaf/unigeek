#include "screens/hid/KeyboardScreen.h"
#include "ui/actions/ConfirmAction.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "core/AchievementManager.h"
#include "screens/hid/KeyboardMenuScreen.h"
#include "screens/hid/PasswordManagerScreen.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/actions/InputTextAction.h"
#include "ui/components/StatusBar.h"
#ifdef DEVICE_HAS_USB_HID
#include "utils/keyboard/UsbKeyboardUtil.h"  // must come before BleKeyboardUtil — TinyUSB hid.h enum must be processed before NimBLE HIDTypes.h macro
#endif
#include "utils/keyboard/BleKeyboardUtil.h"
#ifdef DEVICE_HAS_USB_HID
#include "utils/usb/UsbProfile.h"
#endif
#include "utils/keyboard/DuckScriptUtil.h"

// ── Cardputer hotkeys ───────────────────────────────────────────────────────
#if defined(DEVICE_HAS_KEYBOARD) && (defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV))
namespace {

// Fn layer, following the map adopted by the official M5Cardputer library
// (m5stack/M5Cardputer#15): Fn+` = Esc, Fn+1..0,-,= = F1..F12,
// Fn+Backspace = Delete, Fn+; , . / = arrows.
// Each entry matches the unshifted and shifted legend, so Shift+Fn combos
// (Shift+F5, Shift+Up...) resolve to the same key.
struct FnKey { char n; char s; uint8_t key; };
constexpr FnKey kFnLayer[] = {
  {'`', '~', KEY_ESC},
  {'1', '!', KEY_F1},  {'2', '@', KEY_F2},  {'3', '#', KEY_F3},
  {'4', '$', KEY_F4},  {'5', '%', KEY_F5},  {'6', '^', KEY_F6},
  {'7', '&', KEY_F7},  {'8', '*', KEY_F8},  {'9', '(', KEY_F9},
  {'0', ')', KEY_F10}, {'-', '_', KEY_F11}, {'=', '+', KEY_F12},
  {'\b', '\b', KEY_DELETE},
  {';', ':', KEY_UP_ARROW},   {'.', '>', KEY_DOWN_ARROW},
  {',', '<', KEY_LEFT_ARROW}, {'/', '?', KEY_RIGHT_ARROW},
};

uint8_t fnLayerKey(char c)
{
  for (const auto& e : kFnLayer)
    if (c == e.n || c == e.s) return e.key;
  return 0;
}

// Send one key with the Cardputer's modifiers applied:
//   Ctrl -> Left Ctrl, Alt -> Left Alt, Opt -> Left GUI (Super/Win/Cmd).
// Shift is already folded into printable characters by the driver ('C', '!'),
// and kAsciiMap re-adds it on the HID side, so Ctrl+Shift+C works as is.
// Keys whose legend doesn't change with Shift (Tab, Enter, Backspace, Space,
// and everything from the Fn layer) get Shift sent explicitly instead.
void sendCardputerKey(HidKeyboardUtil* kb, char c, uint8_t mods)
{
  uint8_t key     = (uint8_t)c;
  bool    special = false;
  if (mods & IKeyboard::MOD_FN) {
    const uint8_t k = fnLayerKey(c);
    if (k) { key = k; special = true; }
  }

  const bool shiftAsModifier = (mods & IKeyboard::MOD_SHIFT) &&
      (special || c == '\t' || c == '\n' || c == '\b' || c == ' ');

  uint8_t held[4];
  uint8_t n = 0;
  if (mods & IKeyboard::MOD_CTRL) held[n++] = KEY_LEFT_CTRL;
  if (mods & IKeyboard::MOD_ALT)  held[n++] = KEY_LEFT_ALT;
  if (mods & IKeyboard::MOD_OPT)  held[n++] = KEY_LEFT_GUI;
  if (shiftAsModifier)            held[n++] = KEY_LEFT_SHIFT;

  for (uint8_t i = 0; i < n; i++) kb->press(held[i]);
  kb->write(key);
  while (n) kb->release(held[--n]);
}

} // namespace
#endif

// ── Constructor / Destructor ────────────────────────────────────────────────

KeyboardScreen::KeyboardScreen(int mode) : _mode(mode)
{
#ifdef DEVICE_HAS_USB_HID
  if (mode == MODE_USB) {
    _keyboard = new UsbKeyboardUtil();
  } else {
    _keyboard = new BleKeyboardUtil();
  }
#else
  _keyboard = new BleKeyboardUtil();
#endif
}

KeyboardScreen::~KeyboardScreen()
{
  if (_keyboard) {
    _keyboard->releaseAll();
    _keyboard->end();
    delete _keyboard;
    _keyboard = nullptr;
  }
  StatusBar::bleConnected() = false;
  Uni.Nav->setSuppressKeys(false);
}

// ── Lifecycle ───────────────────────────────────────────────────────────────

void KeyboardScreen::onInit()
{
#ifdef DEVICE_HAS_USB_HID
  // USB HID needs the COMPOSITE profile. Any other USB feature opened earlier
  // this boot (WebAuthn, Mass Storage, Serial Device / Host, Boot from IMG/ISO)
  // owns USB until reboot, and the keyboard would silently never enumerate.
  if (_mode == MODE_USB) {
    const auto active = usb::activeUsbProfile();
    if (active != usb::UsbProfile::NONE && active != usb::UsbProfile::COMPOSITE) {
      _profileMismatch = true;
      return;
    }
  }
#endif
  _keyboard->begin();
  _goMenu();
}

void KeyboardScreen::onUpdate()
{
  if (_profileMismatch) {
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS)
        Screen.goBack();
    }
    return;
  }

  if (_mode == MODE_BLE)
    StatusBar::bleConnected() = _keyboard->isConnected();

  if (_state == STATE_KEYBOARD) {
    _handleKeyboardRelay();
  } else if (_state == STATE_RUNNING_SCRIPT) {
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS)
        _goMenu();
    }
  } else if (_state == STATE_MOUSE_JIGGLE) {
    _handleMouseJiggle();
  } else {
    ListScreen::onUpdate();
  }
}

void KeyboardScreen::onRender()
{
  if (_profileMismatch) {
    auto& lcd = Uni.Lcd;
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    lcd.setTextDatum(MC_DATUM);
    const int cx = bodyX() + bodyW() / 2;
    const int cy = bodyY() + bodyH() / 2;
    lcd.setTextSize(2);
    lcd.setTextColor(TFT_RED, TFT_BLACK);
    lcd.drawString("USB busy", cx, cy - 16);
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    lcd.drawString("Reboot required", cx, cy + 4);
    return;
  }

  if (_state == STATE_KEYBOARD) {
    _renderConnected();
  } else if (_state == STATE_RUNNING_SCRIPT) {
    _renderScript();
  } else if (_state == STATE_MOUSE_JIGGLE) {
    _renderMouseJiggle();
  } else {
    ListScreen::onRender();
  }
}

void KeyboardScreen::onItemSelected(uint8_t index)
{
  if (_state == STATE_MEDIA_MENU) {
    _sendMediaItem(index);
    return;
  }
  if (_state != STATE_MENU && _state != STATE_SELECT_FILE) return;

  if (_state == STATE_MENU) {
    _menuReturnIndex = index;
    // Resolve which item was actually selected
    // Items are: [Keyboard (physical or virtual)?], Ducky Script, Mouse Jiggle, Media / Camera, Password Manager, [Reset Pair (BLE)?]
    uint8_t idx = 0;
#if defined(DEVICE_HAS_KEYBOARD) || defined(DEVICE_HAS_HID_VIRTUAL_KEYBOARD)
    if (index == idx++) {
      _keyboard->releaseAll();
      delay(300);
      if (!_keyboard->isConnected() && _mode == MODE_BLE) {
        ShowStatusAction::show("Not connected", 1500);
        render();
        return;
      }

#ifdef DEVICE_HAS_KEYBOARD
      _goConnected();
#else
      InputTextAction::popup(
        _mode == MODE_USB ? "USB Keyboard" : "BLE Keyboard",
        "",
        InputTextAction::INPUT_TEXT,
        InputTextAction::PROFILE_HID,
        _keyboard
      );
      _keyboard->releaseAll();
      render();
#endif
      return;
    }
#endif
    if (index == idx++) {
      // Ducky Script
      _showFiles(kDuckyBase);
      return;
    }
    if (index == idx++) {
      // Mouse Jiggle
      _goMouseJiggle();
      return;
    }
    if (index == idx++) {
      // Media / Camera
      _goMediaMenu();
      return;
    }
    if (index == idx++) {
      // Password Manager
      Screen.push(new PasswordManagerScreen(_keyboard, _mode));
      return;
    }
    if (_mode == MODE_BLE && index == idx) {
      // Reset Pair
      if (!ConfirmAction::popup("Reset BLE pairing?")) { render(); return; }
      render();
      _keyboard->resetPair();
      ShowStatusAction::show("Pairing reset", 1500);
      render();
    }
  } else if (_state == STATE_SELECT_FILE) {
    if (index >= _browser.count()) return;
    if (_browser.entry(index).isDir) {
      _showFiles(_browser.entry(index).path);
    } else {
      if (!_keyboard->isConnected() && _mode == MODE_BLE) {
        ShowStatusAction::show("Not connected", 1500);
        render();
        return;
      }
      _runDuckyScript(_browser.entry(index).path);
    }
  }
}

void KeyboardScreen::onBack()
{
  if (_state == STATE_SELECT_FILE) {
    // Clamp at kDuckyBase — don't let the picker climb above /unigeek/hid/duckyscript
    // into the rest of the SD card.
    if (_curPath == kDuckyBase || _curPath.length() == 0) {
      _goMenu();
      return;
    }
    int slash = _curPath.lastIndexOf('/');
    String parent = (slash > 0) ? _curPath.substring(0, slash) : kDuckyBase;
    _showFiles(parent);
  } else if (_state == STATE_MEDIA_MENU) {
    _goMenu();
  } else if (_state == STATE_MENU) {
    // Leaving the HID menu ends the USB/BLE device session.
    // Stopping a running Ducky Script is handled separately, without a popup.
    if (ConfirmAction::popup("Disconnect device?")) {
      Screen.goBack();
    } else {
      render();
    }
  } else {
    Screen.goBack();
  }
}

// ── Private ─────────────────────────────────────────────────────────────────

void KeyboardScreen::_goMenu()
{
  _state      = STATE_MENU;
  _menuCount  = 0;
  _connectedChromeDrawn = false;
  _scriptChromeDrawn    = false;
  _jiggleChromeDrawn    = false;
  StatusBar::bleConnected() = false;
  Uni.Nav->setSuppressKeys(false);

#if defined(DEVICE_HAS_KEYBOARD) || defined(DEVICE_HAS_HID_VIRTUAL_KEYBOARD)
  _menuItems[_menuCount++] = {"Keyboard", nullptr};
#endif
  _menuItems[_menuCount++] = {"Ducky Script", nullptr};
  _menuItems[_menuCount++] = {"Mouse Jiggle", nullptr};
  _menuItems[_menuCount++] = {"Media / Camera", nullptr};
  _menuItems[_menuCount++] = {"Password Manager", nullptr};
  if (_mode == MODE_BLE)
    _menuItems[_menuCount++] = {"Reset Pair", nullptr};

  setItems(_menuItems, _menuCount, _menuReturnIndex);
}

void KeyboardScreen::_goConnected()
{
  if (_mode == MODE_BLE) {
    int n = Achievement.inc("kbd_ble_connected");
    if (n == 1) Achievement.unlock("kbd_ble_connected");
  } else {
    int n = Achievement.inc("kbd_usb_connected");
    if (n == 1) Achievement.unlock("kbd_usb_connected");
  }
  int nr = Achievement.inc("kbd_relay_first");
  if (nr == 1) Achievement.unlock("kbd_relay_first");

  _state = STATE_KEYBOARD;
  _connectedChromeDrawn = false;
  Uni.Nav->setSuppressKeys(true);
  render();
}

void KeyboardScreen::_showFiles(const String& path)
{
  if (!Uni.Storage->isAvailable()) {
    ShowStatusAction::show("No storage available", 1500);
    render();
    return;
  }

  _curPath = path;
  _state   = STATE_SELECT_FILE;
  // ".." only below the screen's root — _browser.root clamps the parent
  // entry so the picker can never escape /unigeek/hid/duckyscript.
  _browser.root = kDuckyBase;
  uint8_t n = _browser.load(this, path);

  if (n == 0) {
    ShowStatusAction::show("No files", 1500);
    _goMenu();
    return;
  }

  setItems(_browser.items(), n);
}

void KeyboardScreen::_runDuckyScript(const String& path)
{
  int nd = Achievement.inc("kbd_ducky_first");
  if (nd == 1)  Achievement.unlock("kbd_ducky_first");
  if (nd == 5)  Achievement.unlock("kbd_ducky_5");
  if (nd == 10) Achievement.unlock("kbd_ducky_10");

  _state            = STATE_RUNNING_SCRIPT;
  _scriptLineCount  = 0;
  _scriptChromeDrawn = false;
  _scriptLastRendered = 0;
  render();

  String content = Uni.Storage->readFile(path.c_str());
  if (content.isEmpty()) {
    ShowStatusAction::show("Failed to open file", 1500);
    _goMenu();
    return;
  }

  DuckScriptUtil ducky(_keyboard);
  ducky.runScript(content, [this](const String& line, bool ok) -> bool {
    if (line.length() > 0) {
      _addScriptLine(line, ok);
      render();
    }
    if (Uni.Nav->wasPressed()) {
      auto dir = Uni.Nav->readDirection();
      if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) return false;
    }
    return true;
  });
}

void KeyboardScreen::_addScriptLine(const String& text, bool ok)
{
  if (_scriptLineCount < kMaxOutput) {
    _scriptLines[_scriptLineCount++] = {text, ok};
  } else {
    for (uint8_t i = 0; i < kMaxOutput - 1; i++)
      _scriptLines[i] = _scriptLines[i + 1];
    _scriptLines[kMaxOutput - 1] = {text, ok};
  }
}

void KeyboardScreen::_renderConnected()
{
  auto& lcd = Uni.Lcd;
  bool connected = _keyboard->isConnected() || _mode == MODE_USB;

  if (!_connectedChromeDrawn) {
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    lcd.setTextDatum(BC_DATUM);
#if defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV) || defined(DEVICE_T_LORA_PAGER)
    static constexpr int FOOTER_H = 12;
    const int footerY = bodyY() + bodyH() - FOOTER_H;
    lcd.drawFastHLine(bodyX(), footerY - 5, bodyW(), TFT_DARKGREY);
#if defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV)
    lcd.drawString("[BtnG0] Disconnect", bodyX() + bodyW() / 2, footerY + 7);
#else
    lcd.drawString("[Press] Disconnect", bodyX() + bodyW() / 2, footerY + 7);
#endif
#endif
    _connectedChromeDrawn = true;
    _connectedLastStatus  = !connected;  // force first status paint
  }

  if (_connectedLastStatus == connected) return;
  _connectedLastStatus = connected;

  const int spH = 20;
  int pushY = bodyY() + bodyH() / 2 - spH / 2 - 8;
  Sprite sp(&lcd);
  sp.createSprite(bodyW(), spH);
  sp.fillSprite(TFT_BLACK);
  sp.setTextDatum(MC_DATUM);
  sp.setTextSize(2);
  sp.setTextColor(connected ? TFT_GREEN : TFT_RED, TFT_BLACK);
  sp.drawString(connected ? "Connected" : "Waiting...", bodyW() / 2, spH / 2);
  sp.pushSprite(bodyX(), pushY);
  sp.deleteSprite();
}

void KeyboardScreen::_renderScript()
{
  auto& lcd = Uni.Lcd;
  lcd.setTextSize(1);
  uint8_t lineH = lcd.fontHeight() + 2;
  const int footerH = lineH + 2;
  const int linesH  = bodyH() - footerH;
  if (linesH <= 0) return;

  if (!_scriptChromeDrawn) {
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    lcd.setTextDatum(BC_DATUM);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    _scriptChromeDrawn  = true;
    _scriptLastRendered = 0;
  }

  if (_scriptLineCount == _scriptLastRendered) return;
  _scriptLastRendered = _scriptLineCount;

  // Redraw all lines in a single sprite (count changes per tick, short text).
  Sprite sp(&lcd);
  sp.createSprite(bodyW(), linesH);
  sp.fillSprite(TFT_BLACK);
  sp.setTextDatum(TL_DATUM);
  sp.setTextSize(1);

  uint8_t maxVisible = (uint8_t)(linesH / lineH);
  uint8_t start = _scriptLineCount > maxVisible ? _scriptLineCount - maxVisible : 0;
  for (uint8_t i = start; i < _scriptLineCount; i++) {
    int y = (i - start) * lineH;
    if (y + (int)lineH > linesH) break;
    sp.setTextColor(_scriptLines[i].ok ? TFT_GREEN : TFT_RED, TFT_BLACK);
    sp.drawString(_scriptLines[i].text, 0, y);
  }
  sp.pushSprite(bodyX(), bodyY());
  sp.deleteSprite();
}

void KeyboardScreen::_handleKeyboardRelay()
{
#ifdef DEVICE_HAS_KEYBOARD
#if defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV)
  // Cardputer: BtnG0 (boot button) exits relay
  if (digitalRead(BTN_BOOT) == LOW) {
    _keyboard->releaseAll();
    _goMenu();
    return;
  }
#elif defined(DEVICE_T_LORA_PAGER)
  // T-Lora Pager: encoder button press exits relay
  if (Uni.Nav->wasPressed()) {
    if (Uni.Nav->readDirection() == INavigation::DIR_PRESS) {
      _keyboard->releaseAll();
      _goMenu();
      return;
    }
  }
#endif

  // Forward all remaining keyboard chars to HID
  while (Uni.Keyboard && Uni.Keyboard->available()) {
#if defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV)
    // Snapshot taken at key-down, so a quick Ctrl+C isn't sent as a plain 'c'.
    const uint8_t mods = Uni.Keyboard->keyModifiers();
#endif
    const char c = Uni.Keyboard->getKey();
    // HidKeyboardUtil::press() reads bytes >= 0x80 as modifier / raw HID codes,
    // so non-ASCII input (e.g. UTF-8 injected by the web remote) would reach the
    // host as stray Ctrl/GUI/F-key presses. Drop it.
    if ((uint8_t)c >= 0x80) continue;
#if defined(DEVICE_M5_CARDPUTER) || defined(DEVICE_M5_CARDPUTER_ADV)
    sendCardputerKey(_keyboard, c, mods);
#else
    _keyboard->write((uint8_t)c);
#endif
  }

  _refreshBatteryLevel();
#else
  // M5StickC — no physical keyboard; any nav event exits
  if (Uni.Nav->wasPressed()) {
    auto dir = Uni.Nav->readDirection();
    if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) {
      _keyboard->releaseAll();
      _goMenu();
      return;
    }
  }
#endif
}

void KeyboardScreen::_refreshBatteryLevel()
{
  if (_mode != MODE_BLE) return;
  uint32_t now = millis();
  if (now - _lastBatMs < 60000) return;
  _lastBatMs = now;
  int level = Uni.Power.getBatteryPercentage();
  if (level >= 0) _keyboard->setBatteryLevel((uint8_t)level);
}

// ── Mouse Jiggle ────────────────────────────────────────────────────────────

void KeyboardScreen::_goMouseJiggle()
{
  int n = Achievement.inc("hid_mouse_jiggle");
  if (n == 1) Achievement.unlock("hid_mouse_jiggle");

  _state             = STATE_MOUSE_JIGGLE;
  _jiggleChromeDrawn = false;
  _jiggleStartMs     = millis();
  _jiggleNextMs      = _jiggleStartMs + kJiggleIntervalMs;
  _jiggleCount       = 0;
  _jiggleDirRight    = true;
  _jiggleLastPaintMs = 0;
  render();
}

void KeyboardScreen::_handleMouseJiggle()
{
  if (Uni.Nav->wasPressed()) {
    auto dir = Uni.Nav->readDirection();
    if (dir == INavigation::DIR_BACK || dir == INavigation::DIR_PRESS) {
      _goMenu();
      return;
    }
  }

  uint32_t now = millis();
  if (now >= _jiggleNextMs) {
    if (_keyboard->isConnected() || _mode == MODE_USB) {
      int8_t dx = _jiggleDirRight ? 3 : -3;
      _keyboard->mouseMove(dx, 0);
      _jiggleDirRight = !_jiggleDirRight;
      _jiggleCount++;
    }
    _jiggleNextMs = now + kJiggleIntervalMs;
    render();
  } else if (now - _jiggleLastPaintMs >= 1000) {
    render();
  }

  _refreshBatteryLevel();
}

void KeyboardScreen::_renderMouseJiggle()
{
  auto& lcd = Uni.Lcd;
  bool connected = _keyboard->isConnected() || _mode == MODE_USB;

  if (!_jiggleChromeDrawn) {
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    lcd.setTextDatum(BC_DATUM);
    _jiggleChromeDrawn = true;
  }

  uint32_t now       = millis();
  _jiggleLastPaintMs = now;

  const int spH = 64;
  int pushY = bodyY() + (bodyH() - spH) / 2 - 6;
  Sprite sp(&lcd);
  sp.createSprite(bodyW(), spH);
  sp.fillSprite(TFT_BLACK);
  sp.setTextDatum(MC_DATUM);

  sp.setTextSize(2);
  sp.setTextColor(connected ? TFT_GREEN : TFT_RED, TFT_BLACK);
  sp.drawString(connected ? "Jiggling" : "Waiting...", bodyW() / 2, 10);

  uint32_t secsToNext = _jiggleNextMs > now ? (_jiggleNextMs - now) / 1000 : 0;
  uint32_t elapsedSec = (now - _jiggleStartMs) / 1000;

  char line[32];
  sp.setTextSize(1);
  sp.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  snprintf(line, sizeof(line), "Moves: %lu  Next: %lu s",
           (unsigned long)_jiggleCount, (unsigned long)secsToNext);
  sp.drawString(line, bodyW() / 2, 36);
  snprintf(line, sizeof(line), "Elapsed: %02lu:%02lu",
           (unsigned long)(elapsedSec / 60), (unsigned long)(elapsedSec % 60));
  sp.drawString(line, bodyW() / 2, 52);

  sp.pushSprite(bodyX(), pushY);
  sp.deleteSprite();
}

// ── Media / Consumer Control submenu ────────────────────────────────────────

namespace {
  struct MediaAction {
    const char* label;
    uint16_t    code;
  };
  // Order must match KeyboardScreen::kMediaCount.
  constexpr MediaAction kMediaActions[] = {
    {"Camera Shutter",  CC_CAMERA_SHUTTER},
    {"Play / Pause",    CC_PLAY_PAUSE},
    {"Next Track",      CC_NEXT_TRACK},
    {"Previous Track",  CC_PREV_TRACK},
    {"Stop",            CC_STOP},
    {"Fast Forward",    CC_FAST_FORWARD},
    {"Rewind",          CC_REWIND},
    {"Volume Up",       CC_VOLUME_UP},
    {"Volume Down",     CC_VOLUME_DOWN},
    {"Mute",            CC_MUTE},
    {"Brightness Up",   CC_BRIGHTNESS_UP},
    {"Brightness Down", CC_BRIGHTNESS_DOWN},
    {"Lock Screen",     CC_AL_LOCK},
    {"Eject",           CC_EJECT},
  };
  static_assert(sizeof(kMediaActions) / sizeof(kMediaActions[0]) == 14,
                "kMediaActions size must match KeyboardScreen::kMediaCount");
}

void KeyboardScreen::_goMediaMenu()
{
  _state = STATE_MEDIA_MENU;
  for (uint8_t i = 0; i < kMediaCount; i++) {
    _mediaItems[i] = {kMediaActions[i].label, nullptr};
  }
  setItems(_mediaItems, kMediaCount);
}

void KeyboardScreen::_sendMediaItem(uint8_t index)
{
  if (index >= kMediaCount) return;
  if (!_keyboard->isConnected() && _mode == MODE_BLE) {
    ShowStatusAction::show("Not connected", 1500);
    render();
    return;
  }
  _keyboard->consumerKey(kMediaActions[index].code);

  int n = Achievement.inc("hid_media_first");
  if (n == 1) Achievement.unlock("hid_media_first");

  String msg = String("Sent: ") + kMediaActions[index].label;
  ShowStatusAction::show(msg.c_str(), 800);
  render();
}
