#pragma once

#include <Arduino.h>  // pulls pins_arduino.h so DEVICE_HAS_USB_HOST is defined

#ifdef DEVICE_HAS_USB_HOST

#include "utils/usb/UsbSerialChips.h"

// USB host mode: the board plays the PC's part and accessories plug into it.
// Reports the device attached to the USB port and, when it is a supported
// serial adapter, opens it as a byte stream.
//
// USB ownership: begin() claims the HOST USB profile (see UsbProfile.h) and
// moves the internal PHY from the Serial/JTAG controller to the OTG one. Like
// the device-side profiles it is kept until reboot, so the USB serial console
// is gone for the rest of the boot.
//
// The precompiled host library handles one device on the root port; external
// hubs are not supported. Adapters with several ports use the first one.
//
// Threading: every USB call is made from one client task. The other methods
// only pass data and requests to it, so they can be called from the UI thread
// (and readSerial() from a terminal's RX task).
class UsbHostUtil {
public:
  enum FailReason : uint8_t { FAIL_NONE, FAIL_USB_BUSY, FAIL_INSTALL };

  // Why the last openSerial() failed.
  enum OpenError : uint8_t {
    OPEN_OK,
    OPEN_NO_DEVICE,
    OPEN_NO_MEMORY,
    OPEN_REFUSED,  // no usable port, or the interface couldn't be claimed
    OPEN_SETUP,    // the chip rejected a setting (baud rate, format, ...)
  };

  struct DeviceInfo {
    uint16_t        vid        = 0;
    uint16_t        pid        = 0;
    uint8_t         devClass   = 0;
    uint8_t         interfaces = 0;
    uint16_t        maxPowerMa = 0;
    bool            lowSpeed   = false;
    bool            isHub      = false;
    usb::SerialChip chip       = usb::CHIP_NONE;
    char            product[40] = {};   // ASCII, empty when the device has no name
  };

  struct SerialConfig {
    uint32_t baud     = 115200;
    uint8_t  dataBits = 8;      // 7 or 8
    char     parity   = 'N';    // N, E or O
    uint8_t  stopBits = 1;      // 1 or 2
    bool     dtrRts   = true;   // control lines while the port is open
  };

  static UsbHostUtil& instance();

  bool       begin();  // idempotent
  FailReason failReason() const { return _failReason; }

  // Copy the attached device. False when nothing is attached.
  bool device(DeviceInfo& out);

  // Changes on every attach and detach, so a screen knows when to redraw.
  uint32_t revision() const { return _revision; }

  // Open the attached serial adapter. Blocks until it is configured.
  bool   openSerial(const SerialConfig& config);
  OpenError openError() const;
  void   closeSerial();
  bool   isSerialOpen() const { return _serialOpen; }  // false after an unplug
  size_t readSerial(uint8_t* buf, size_t max);         // non-blocking
  size_t writeSerial(const uint8_t* data, size_t len);

private:
  UsbHostUtil() = default;

  volatile uint32_t _revision   = 0;
  volatile bool     _serialOpen = false;
  FailReason        _failReason = FAIL_NONE;
  bool              _started    = false;
  bool              _present    = false;
  DeviceInfo        _info;
  portMUX_TYPE      _mux = portMUX_INITIALIZER_UNLOCKED;

  void _publish(const DeviceInfo* info);  // nullptr = detached
  bool _request(uint8_t command);

  static void _libTask(void* arg);
  static void _clientTask(void* arg);
};

#endif  // DEVICE_HAS_USB_HOST
