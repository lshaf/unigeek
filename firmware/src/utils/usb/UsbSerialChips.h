#pragma once

#include <stddef.h>
#include <stdint.h>

// USB serial adapters: which chip a device has, which endpoints carry its data
// and how a baud rate is encoded. Plain functions with no USB stack dependency.
namespace usb {

enum SerialChip : uint8_t { CHIP_NONE, CHIP_CDC_ACM, CHIP_CH34X, CHIP_CP210X, CHIP_FTDI, CHIP_PL2303 };

// The serial port found in a configuration descriptor.
struct SerialPort {
  uint8_t  controlInterface = 0;  // CDC-ACM: communication interface; others: same as data
  uint8_t  dataInterface    = 0;
  uint8_t  endpointIn       = 0;
  uint8_t  endpointOut      = 0;
  uint16_t packetIn         = 0;
  uint16_t packetOut        = 0;
};

const char* chipName(SerialChip chip);
bool        chipSupported(SerialChip chip);  // a terminal can be opened on it

// config: the full configuration descriptor, length bytes long.
SerialChip identifyChip(uint16_t vid, uint16_t pid, const uint8_t* config, size_t length);

// First serial port of the device. False when it has no usable endpoints.
bool findSerialPort(SerialChip chip, const uint8_t* config, size_t length, SerialPort& out);

// CH34x: value for registers 0x13/0x12. 0 = rate not possible.
uint16_t ch34xDivisor(uint32_t baud);

// FTDI: low 16 bits go in wValue, the rest in wIndex.
uint32_t ftdiDivisor(uint32_t baud);

}  // namespace usb
