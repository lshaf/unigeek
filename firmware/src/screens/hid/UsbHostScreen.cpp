#include "screens/hid/UsbHostScreen.h"

#ifdef DEVICE_HAS_USB_HOST

#include "core/Device.h"
#include "core/ScreenManager.h"
#include "screens/hid/UsbHostTerminalScreen.h"

UsbHostScreen::~UsbHostScreen() {
  if (_power == POWER_BOARD) Uni.Power.setUsbOutput(false);
}

void UsbHostScreen::onInit() {
  // Host stack first: the device then attaches to a port that is ready for it.
  auto& host = UsbHostUtil::instance();
  if (!host.begin()) {
    _state = host.failReason() == UsbHostUtil::FAIL_USB_BUSY ? ST_USB_BUSY : ST_FAILED;
    return;
  }

  if (Uni.Power.isUsbPowered())          _power = POWER_EXTERNAL;
  else if (Uni.Power.setUsbOutput(true)) _power = POWER_BOARD;

  _lastRevision = host.revision();
  _lastPollMs   = millis();
}

void UsbHostScreen::onUpdate() {
  if (Uni.Nav->wasPressed()) {
    const auto dir = Uni.Nav->readDirection();
    if (dir == INavigation::DIR_BACK || (_state != ST_RUNNING && dir == INavigation::DIR_PRESS)) {
      Screen.goBack();
      return;
    }
    UsbHostUtil::DeviceInfo info;
    if (_state == ST_RUNNING && dir == INavigation::DIR_PRESS &&
        UsbHostUtil::instance().device(info) && usb::chipSupported(info.chip)) {
      Screen.push(new UsbHostTerminalScreen());
      return;
    }
  }
  if (_state != ST_RUNNING) return;

  bool dirty = false;
  if (millis() - _lastPollMs >= POWER_POLL_MS) {
    _lastPollMs = millis();
    const auto     previousPower = _power;
    const uint16_t previousMv    = _busMv;
    _pollPower();
    dirty = _power != previousPower || _busMv != previousMv;
  }

  const uint32_t revision = UsbHostUtil::instance().revision();
  if (revision != _lastRevision) {
    _lastRevision = revision;
    dirty = true;
  }
  if (dirty) render();
}

void UsbHostScreen::_pollPower() {
  _busMv = Uni.Power.getUsbMillivolts();
  if (_power == POWER_BOARD) {
    // The charger turns its output off by itself on overload or low battery.
    if (!Uni.Power.isUsbOutputActive()) {
      Uni.Power.setUsbOutput(false);
      _power = POWER_NONE;
    }
  } else {
    _power = Uni.Power.isUsbPowered() ? POWER_EXTERNAL : POWER_NONE;
  }
}

void UsbHostScreen::_renderMessage(const char* message, const char* detail) {
  auto& lcd = Uni.Lcd;
  const int cx = bodyX() + bodyW() / 2;
  const int cy = bodyY() + bodyH() / 2;
  lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
  lcd.setTextDatum(MC_DATUM);
  lcd.setTextSize(2);
  lcd.setTextColor(TFT_RED, TFT_BLACK);
  lcd.drawString(message, cx, cy - 16);
  lcd.setTextSize(1);
  lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  lcd.drawString(detail, cx, cy + 4);
}

void UsbHostScreen::onRender() {
  if (_state == ST_USB_BUSY) { _renderMessage("USB busy", "Reboot required"); return; }
  if (_state == ST_FAILED)   { _renderMessage("USB host failed", "Reboot and try again"); return; }

  static constexpr int PAD   = 4;
  static constexpr int ROW_H = 14;

  Sprite sp(&Uni.Lcd);
  sp.createSprite(bodyW(), bodyH());
  sp.fillSprite(TFT_BLACK);
  sp.setTextSize(1);

  int y = PAD;
  auto row = [&](const char* label, const char* value, uint16_t color = TFT_WHITE) {
    sp.setTextDatum(TL_DATUM);
    sp.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    sp.drawString(label, PAD, y);
    sp.setTextDatum(TR_DATUM);
    sp.setTextColor(color, TFT_BLACK);
    sp.drawString(value, bodyW() - PAD, y);
    y += ROW_H;
  };

  char text[32];
  const char* source = _power == POWER_BOARD ? "On" : _power == POWER_EXTERNAL ? "External" : "Off";
  if (_power != POWER_NONE && _busMv > 0) {
    snprintf(text, sizeof(text), "%s, %u.%u V", source, _busMv / 1000, (_busMv % 1000) / 100);
  } else {
    snprintf(text, sizeof(text), "%s", source);
  }
  row("USB power", text, _power == POWER_NONE ? TFT_RED : TFT_GREEN);

  UsbHostUtil::DeviceInfo info;
  if (!UsbHostUtil::instance().device(info)) {
    row("Device", "Waiting", TFT_YELLOW);
  } else {
    row("Device", info.product[0] ? info.product : "Unnamed");
    snprintf(text, sizeof(text), "%04X:%04X", info.vid, info.pid);
    row("VID:PID", text);
    if (info.isHub) {
      row("Serial", "Hub not supported", TFT_RED);
    } else {
      const bool supported = usb::chipSupported(info.chip);
      snprintf(text, sizeof(text), "%s%s", usb::chipName(info.chip),
               supported || info.chip == usb::CHIP_NONE ? "" : ", not supported");
      row("Serial", text, supported ? TFT_GREEN : TFT_RED);
    }
    snprintf(text, sizeof(text), "%u, class %02X", info.interfaces, info.devClass);
    row("Interfaces", text);
    row("Speed", info.lowSpeed ? "Low" : "Full");
    snprintf(text, sizeof(text), "%u mA", info.maxPowerMa);
    row("Max current", text);
    if (usb::chipSupported(info.chip)) {
      sp.setTextDatum(BC_DATUM);
      sp.setTextColor(TFT_DARKGREY, TFT_BLACK);
      sp.drawString("[Press] Open terminal", bodyW() / 2, bodyH() - 1);
    }
  }

  sp.pushSprite(bodyX(), bodyY());
  sp.deleteSprite();
}

#endif  // DEVICE_HAS_USB_HOST
