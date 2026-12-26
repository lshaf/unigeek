#pragma once

#include <Arduino.h>  // pulls pins_arduino.h so DEVICE_HAS_USB_HOST is defined

#ifdef DEVICE_HAS_USB_HOST

#include "ui/templates/TerminalScreen.h"
#include "utils/usb/UsbHostUtil.h"

// Serial Host terminal: talks to the USB serial adapter found by UsbSerialHostScreen,
// which stays underneath and keeps the port powered. Setup, terminal view, log
// modes and keys come from TerminalScreen.
class UsbSerialHostTerminalScreen : public TerminalScreen {
public:
  UsbSerialHostTerminalScreen() : TerminalScreen(LINE_END_CR) {}

  bool inhibitPowerOff() override { return true; }  // the port is powering a device

protected:
  const char* _setupTitle() const override         { return "Serial Host"; }
  const char* _terminalTitle() const override      { return "Serial Host"; }
  const char* _logDir() const override             { return "/unigeek/usb/host"; }
  const char* _logBaseName() const override        { return "usb_host_log"; }
  const char* _defaultApName() const override      { return "UsbHostStream"; }
  const char* _startFailedMessage() const override;

  // Console output keeps its columns aligned, as in Serial Device.
  bool _characterWrap() const override { return true; }

  bool _crEndsLine() const override { return _receivedCrEndsLine; }

  uint8_t _transportItems(ListItem* out, uint8_t max) override;
  void _onTransportItem(uint8_t index) override;
  TerminalTransport* _createTransport() override;

private:
  UsbHostUtil::SerialConfig _config;
  bool _receivedCrEndsLine = false;
  char _baudLabel[12]  = {};
  char _formatLabel[4] = {};

  void _configBaud();
  void _configFormat();
};

#endif  // DEVICE_HAS_USB_HOST
