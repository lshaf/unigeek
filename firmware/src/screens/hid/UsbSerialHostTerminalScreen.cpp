#include "screens/hid/UsbSerialHostTerminalScreen.h"

#ifdef DEVICE_HAS_USB_HOST

#include "ui/actions/InputNumberAction.h"
#include "ui/actions/InputSelectAction.h"
#include "utils/terminal/UsbHostTransport.h"

const char* UsbSerialHostTerminalScreen::_startFailedMessage() const {
  switch (UsbHostUtil::instance().openError()) {
    case UsbHostUtil::OPEN_NO_DEVICE: return "Device unplugged";
    case UsbHostUtil::OPEN_NO_MEMORY: return "Not enough memory";
    case UsbHostUtil::OPEN_SETUP:     return "Device rejected setup";
    default:                          return "Can't open device";
  }
}

uint8_t UsbSerialHostTerminalScreen::_transportItems(ListItem* out, uint8_t max) {
  if (max < 4) return 0;
  snprintf(_baudLabel, sizeof(_baudLabel), "%lu", (unsigned long)_config.baud);
  snprintf(_formatLabel, sizeof(_formatLabel), "%c%c%c", '0' + _config.dataBits, _config.parity, '0' + _config.stopBits);
  out[0] = {"Baud Rate", _baudLabel};
  out[1] = {"Format",    _formatLabel};
  out[2] = {"DTR/RTS",   _config.dtrRts ? "On" : "Off"};
  out[3] = {"Received CR", _receivedCrEndsLine ? "New line" : "Rewrite line"};
  return 4;
}

void UsbSerialHostTerminalScreen::_onTransportItem(uint8_t index) {
  switch (index) {
    case 0: _configBaud();                     break;
    case 1: _configFormat();                   break;
    case 2: _config.dtrRts = !_config.dtrRts;  break;
    case 3: _receivedCrEndsLine = !_receivedCrEndsLine; break;
    default:                                   break;
  }
  _refreshItems();
}

void UsbSerialHostTerminalScreen::_configBaud() {
  char current[12];
  snprintf(current, sizeof(current), "%lu", (unsigned long)_config.baud);

  InputSelectAction::Option bauds[] = {
    {"Custom", "custom"},
    {"9600",   "9600"},   {"19200",  "19200"},  {"38400",  "38400"},  {"57600",  "57600"},
    {"115200", "115200"}, {"230400", "230400"}, {"460800", "460800"}, {"921600", "921600"},
  };
  constexpr uint8_t count = sizeof(bauds) / sizeof(bauds[0]);

  // A rate that isn't listed is the custom one: show it there, selected.
  bool listed = false;
  for (uint8_t i = 1; i < count; ++i) listed |= strcmp(bauds[i].value, current) == 0;
  if (!listed) bauds[0].sublabel = current;

  const char* value = InputSelectAction::popup("Baud Rate", bauds, count, listed ? current : "custom");
  if (!value) return;
  if (strcmp(value, "custom") != 0) {
    _config.baud = strtoul(value, nullptr, 10);
    return;
  }
  const int custom = InputNumberAction::popup("Custom Baud Rate", 300, 2000000, _config.baud);
  if (!InputNumberAction::wasCancelled()) _config.baud = custom;
}

void UsbSerialHostTerminalScreen::_configFormat() {
  static constexpr InputSelectAction::Option formats[] = {
    {"8N1", "8N1"}, {"8E1", "8E1"}, {"8O1", "8O1"},
    {"8N2", "8N2"}, {"7E1", "7E1"}, {"7O1", "7O1"},
  };
  const char* value = InputSelectAction::popup("Format", formats, 6, _formatLabel);
  if (!value) return;
  _config.dataBits = value[0] - '0';
  _config.parity   = value[1];
  _config.stopBits = value[2] - '0';
}

TerminalTransport* UsbSerialHostTerminalScreen::_createTransport() {
  return new UsbHostTransport(_config);
}

#endif  // DEVICE_HAS_USB_HOST
