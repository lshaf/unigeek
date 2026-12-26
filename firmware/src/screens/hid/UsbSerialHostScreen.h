#pragma once

#include <Arduino.h>  // pulls pins_arduino.h so DEVICE_HAS_USB_HOST is defined

#ifdef DEVICE_HAS_USB_HOST

#include "ui/templates/BaseScreen.h"
#include "utils/usb/UsbHostUtil.h"

// Serial Host: powers the USB port, detects the attached device and shows what
// it is. A supported serial adapter opens in UsbSerialHostTerminalScreen.
//
// Boards that supply 5V ask for a confirmation first: a computer or charger
// plugged in meanwhile would put two sources on the same line. 5V stays on only
// while this screen is open or underneath the terminal. If something already
// feeds the port (Y-cable), the board leaves its own 5V off.
class UsbSerialHostScreen : public BaseScreen {
public:
  const char* title()    override { return "Serial Host"; }
  bool inhibitPowerOff() override { return true; }  // the port is powering a device

  ~UsbSerialHostScreen() override;

  void onInit()   override;
  void onUpdate() override;
  void onRender() override;

private:
  enum State : uint8_t { ST_WARNING, ST_RUNNING, ST_USB_BUSY, ST_FAILED };
  enum PowerSource : uint8_t { POWER_NONE, POWER_BOARD, POWER_EXTERNAL };

  static constexpr uint32_t POWER_POLL_MS = 1000;

  State       _state        = ST_RUNNING;
  PowerSource _power        = POWER_NONE;
  uint16_t    _busMv        = 0;
  uint32_t    _lastPollMs   = 0;
  uint32_t    _lastRevision = 0;

  void _start();
  void _pollPower();
  void _renderWarning();
  void _renderMessage(const char* message, const char* detail);
};

#endif  // DEVICE_HAS_USB_HOST
