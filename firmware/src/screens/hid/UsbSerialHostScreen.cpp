#include "screens/hid/UsbSerialHostScreen.h"

#ifdef DEVICE_HAS_USB_HOST

#include "core/Device.h"
#include "core/ScreenManager.h"
#include "screens/hid/UsbSerialHostTerminalScreen.h"
#include "utils/usb/UsbProfile.h"

UsbSerialHostScreen::~UsbSerialHostScreen() {
  if (_power == POWER_BOARD) Uni.Power.setUsbOutput(false);
}

void UsbSerialHostScreen::onInit() {
  // Nothing to confirm when the board won't turn its 5V on: it has no output,
  // the port is already fed, or another feature owns USB until reboot.
  const auto profile = usb::activeUsbProfile();
  const bool usbFree = profile == usb::UsbProfile::NONE || profile == usb::UsbProfile::HOST;
  if (usbFree && Uni.Power.hasUsbOutput() && !Uni.Power.isUsbPowered()) {
    _state = ST_WARNING;
    return;
  }
  _start();
}

void UsbSerialHostScreen::_start() {
  _state = ST_RUNNING;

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

void UsbSerialHostScreen::onUpdate() {
  if (Uni.Nav->wasPressed()) {
    const auto dir = Uni.Nav->readDirection();
    if (_state == ST_WARNING && dir == INavigation::DIR_PRESS) {
      _start();
      render();
      return;
    }
    if (dir == INavigation::DIR_BACK || (_state != ST_RUNNING && dir == INavigation::DIR_PRESS)) {
      Screen.goBack();
      return;
    }
    UsbHostUtil::DeviceInfo info;
    if (_state == ST_RUNNING && dir == INavigation::DIR_PRESS &&
        UsbHostUtil::instance().device(info) && usb::chipSupported(info.chip)) {
      Screen.push(new UsbSerialHostTerminalScreen());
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

void UsbSerialHostScreen::_pollPower() {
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

void UsbSerialHostScreen::_renderMessage(const char* message, const char* detail) {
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

void UsbSerialHostScreen::_renderWarning() {
  static constexpr const char* LINES[] = {
    "Don't connect a computer or charger",
    "while this screen is open:",
    "it can damage both devices.",
  };
  static constexpr int LINE_H = 14;

  auto& lcd = Uni.Lcd;
  const int cx = bodyX() + bodyW() / 2;
  int y = bodyY() + bodyH() / 2 - 40;
  lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
  lcd.setTextDatum(MC_DATUM);
  lcd.setTextColor(TFT_RED, TFT_BLACK);
  lcd.setTextSize(2);
  if (lcd.textWidth("USB port will output 5V") > bodyW()) lcd.setTextSize(1);
  lcd.drawString("USB port will output 5V", cx, y);
  y += 28;
  lcd.setTextSize(1);
  for (const char* line : LINES) {
    lcd.drawString(line, cx, y);
    y += LINE_H;
  }
  lcd.setTextDatum(BC_DATUM);
  lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
  lcd.drawString("[Press] Continue", cx, bodyY() + bodyH() - 1);
}

void UsbSerialHostScreen::onRender() {
  if (_state == ST_WARNING)  { _renderWarning(); return; }
  if (_state == ST_USB_BUSY) { _renderMessage("USB busy", "Reboot required"); return; }
  if (_state == ST_FAILED)   { _renderMessage("USB host failed", "Reboot and try again"); return; }

  static constexpr int PAD    = 4;
  static constexpr int ROW_H  = 14;
  static constexpr int CHAR_W = 6;  // text size 1

  // One row-high sprite, pushed once per row: a sprite of the whole body would
  // take most of the largest free block on boards without PSRAM.
  Sprite sp(&Uni.Lcd);
  sp.createSprite(bodyW(), ROW_H);
  sp.setTextSize(1);

  int y = 0;
  auto push = [&]() {
    sp.pushSprite(bodyX(), bodyY() + y);
    y += ROW_H;
  };
  auto row = [&](const char* label, const char* value, uint16_t color = TFT_WHITE) {
    sp.fillSprite(TFT_BLACK);
    sp.setTextDatum(TL_DATUM);
    sp.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    sp.drawString(label, PAD, PAD);
    // Product names can be long: cut them before they reach the label.
    char fitted[40];
    const int room = (bodyW() - 2 * PAD) / CHAR_W - (int)strlen(label) - 2;
    snprintf(fitted, min((int)sizeof(fitted), room + 1), "%s", value);
    sp.setTextDatum(TR_DATUM);
    sp.setTextColor(color, TFT_BLACK);
    sp.drawString(fitted, bodyW() - PAD, PAD);
    push();
  };

  UsbHostUtil::DeviceInfo info;
  const bool attached = UsbHostUtil::instance().device(info);

  char text[32];
  if (!Uni.Power.hasUsbOutput()) {
    // No way to measure it here: a device that answers has power.
    row("USB power", attached ? "External" : "External 5V needed", attached ? TFT_GREEN : TFT_YELLOW);
  } else {
    const char* source = _power == POWER_BOARD ? "On" : _power == POWER_EXTERNAL ? "External" : "Off";
    if (_power != POWER_NONE && _busMv > 0) {
      snprintf(text, sizeof(text), "%s, %u.%u V", source, _busMv / 1000, (_busMv % 1000) / 100);
    } else {
      snprintf(text, sizeof(text), "%s", source);
    }
    row("USB power", text, _power == POWER_NONE ? TFT_RED : TFT_GREEN);
  }

  if (!attached) {
    row("Device", "Waiting", TFT_YELLOW);
  } else {
    row("Device", info.product[0] ? info.product : "Unnamed");
    snprintf(text, sizeof(text), "%04X:%04X", info.vid, info.pid);
    row("VID:PID", text);
    const bool supported = usb::chipSupported(info.chip);
    if (info.isHub) {
      row("Serial", "Hub not supported", TFT_RED);
    } else {
      snprintf(text, sizeof(text), "%s%s", usb::chipName(info.chip),
               supported || info.chip == usb::CHIP_NONE ? "" : ", not supported");
      row("Serial", text, supported ? TFT_GREEN : TFT_RED);
    }
    snprintf(text, sizeof(text), "%u, class %02X", info.interfaces, info.devClass);
    row("Interfaces", text);
    row("Speed", info.lowSpeed ? "Low" : "Full");
    snprintf(text, sizeof(text), "%u mA", info.maxPowerMa);
    row("Max current", text);
  }
  const int rowsEnd = y;

  // The hint sits at the bottom; clear what an earlier device left in between.
  const int hintY = bodyH() - (ROW_H - 2);
  if (hintY > rowsEnd) Uni.Lcd.fillRect(bodyX(), bodyY() + rowsEnd, bodyW(), hintY - rowsEnd, TFT_BLACK);
  sp.fillSprite(TFT_BLACK);
  if (attached && usb::chipSupported(info.chip)) {
    sp.setTextDatum(TC_DATUM);
    sp.setTextColor(TFT_DARKGREY, TFT_BLACK);
    sp.drawString("[Press] Open terminal", bodyW() / 2, 2);
  }
  y = max(hintY, rowsEnd);
  push();
  sp.deleteSprite();
}

#endif  // DEVICE_HAS_USB_HOST
