#include "utils/terminal/UsbHostTransport.h"

#ifdef DEVICE_HAS_USB_HOST

bool UsbHostTransport::_open() {
  auto& host = UsbHostUtil::instance();
  UsbHostUtil::DeviceInfo info;
  if (!host.device(info)) return false;
  _chip = info.chip;
  return host.openSerial(_config);
}

void UsbHostTransport::status(char* out, size_t len) const {
  snprintf(out, len, "%s  %lu %u%c%u", usb::chipName(_chip), (unsigned long)_config.baud,
           _config.dataBits, _config.parity, _config.stopBits);
}

#endif  // DEVICE_HAS_USB_HOST
