#pragma once

#include <Arduino.h>  // pulls pins_arduino.h so DEVICE_HAS_USB_HOST is defined

#ifdef DEVICE_HAS_USB_HOST

#include "utils/terminal/TerminalTransport.h"
#include "utils/usb/UsbHostUtil.h"

// Terminal transport over a USB serial adapter plugged into the board (USB host
// mode). UsbHostUtil must be running with the adapter attached before begin().
class UsbHostTransport : public TerminalTransport {
public:
  explicit UsbHostTransport(const UsbHostUtil::SerialConfig& config) : _config(config) {}
  ~UsbHostTransport() override { end(); }

  void status(char* out, size_t len) const override;
  bool isRemoteClosed() const override { return isOpen() && !UsbHostUtil::instance().isSerialOpen(); }

protected:
  bool   _open() override;
  void   _close() override { UsbHostUtil::instance().closeSerial(); }
  size_t _readHardware(uint8_t* buf, size_t capacity) override { return UsbHostUtil::instance().readSerial(buf, capacity); }
  size_t _writeHardware(const uint8_t* data, size_t len) override { return UsbHostUtil::instance().writeSerial(data, len); }

private:
  UsbHostUtil::SerialConfig _config;
  usb::SerialChip           _chip = usb::CHIP_NONE;
};

#endif  // DEVICE_HAS_USB_HOST
