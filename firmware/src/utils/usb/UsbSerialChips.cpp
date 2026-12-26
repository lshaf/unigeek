#include "utils/usb/UsbSerialChips.h"

namespace usb {

namespace {

constexpr uint8_t DESC_INTERFACE   = 0x04;
constexpr uint8_t DESC_ENDPOINT    = 0x05;
constexpr uint8_t CLASS_CDC        = 0x02;
constexpr uint8_t SUBCLASS_CDC_ACM = 0x02;
constexpr uint8_t CLASS_CDC_DATA   = 0x0A;
constexpr uint8_t TRANSFER_BULK    = 0x02;

// Next descriptor at or after pos, nullptr at the end or on malformed data.
const uint8_t* nextDescriptor(const uint8_t* config, size_t length, size_t& pos) {
  if (pos + 2 > length) return nullptr;
  const uint8_t* desc = config + pos;
  if (desc[0] < 2 || pos + desc[0] > length) return nullptr;
  pos += desc[0];
  return desc;
}

bool isInterface(const uint8_t* desc) { return desc[1] == DESC_INTERFACE && desc[0] >= 9; }

bool isAcm(const uint8_t* desc) {
  return isInterface(desc) && desc[5] == CLASS_CDC && desc[6] == SUBCLASS_CDC_ACM;
}

}  // namespace

const char* chipName(SerialChip chip) {
  switch (chip) {
    case CHIP_CDC_ACM: return "CDC-ACM";
    case CHIP_CH34X:   return "CH34x";
    case CHIP_CP210X:  return "CP210x";
    case CHIP_FTDI:    return "FTDI";
    case CHIP_PL2303:  return "PL2303";
    default:           return "None";
  }
}

bool chipSupported(SerialChip chip) {
  return chip == CHIP_CDC_ACM || chip == CHIP_CH34X || chip == CHIP_CP210X || chip == CHIP_FTDI;
}

SerialChip identifyChip(uint16_t vid, uint16_t pid, const uint8_t* config, size_t length) {
  // The standard class wins over the vendor: newer WCH and Prolific parts also
  // speak CDC-ACM and then need no vendor driver.
  size_t pos = 0;
  while (const uint8_t* desc = nextDescriptor(config, length, pos)) {
    if (isAcm(desc)) return CHIP_CDC_ACM;
  }

  switch (vid) {
    case 0x1A86: return (pid == 0x7523 || pid == 0x7522 || pid == 0x5523) ? CHIP_CH34X : CHIP_NONE;
    case 0x10C4: return (pid == 0xEA60 || pid == 0xEA70 || pid == 0xEA71) ? CHIP_CP210X : CHIP_NONE;
    case 0x0403: return CHIP_FTDI;
    case 0x067B: return CHIP_PL2303;
    default:     return CHIP_NONE;
  }
}

bool findSerialPort(SerialChip chip, const uint8_t* config, size_t length, SerialPort& out) {
  out = SerialPort();
  bool controlFound = chip != CHIP_CDC_ACM;  // vendor chips have a single interface per port
  bool inside       = false;                 // endpoints now belong to the candidate interface
  size_t pos = 0;

  while (const uint8_t* desc = nextDescriptor(config, length, pos)) {
    if (isInterface(desc)) {
      inside = false;
      if (desc[3] != 0) continue;  // alternate settings are not used
      if (!controlFound) {
        if (isAcm(desc)) {
          out.controlInterface = desc[2];
          controlFound = true;
        }
        continue;
      }
      if (chip == CHIP_CDC_ACM && desc[5] != CLASS_CDC_DATA) continue;
      inside = true;
      out.dataInterface = desc[2];
      if (chip != CHIP_CDC_ACM) out.controlInterface = desc[2];
      out.endpointIn = out.endpointOut = 0;
    } else if (inside && desc[1] == DESC_ENDPOINT && desc[0] >= 7 && (desc[3] & 0x03) == TRANSFER_BULK) {
      const uint16_t packet = (desc[4] | (desc[5] << 8)) & 0x07FF;
      if (packet == 0) continue;
      if (desc[2] & 0x80) { out.endpointIn  = desc[2]; out.packetIn  = packet; }
      else                { out.endpointOut = desc[2]; out.packetOut = packet; }
      if (out.endpointIn && out.endpointOut) return true;
    }
  }
  return false;
}

// Rate = 48 MHz / (2^(12 - 3 * prescaler - fast) * divisor). Try every setting
// and keep the closest one; "fast" only works with a divisor of 9 or more.
uint16_t ch34xDivisor(uint32_t baud) {
  if (baud == 0) return 0;
  constexpr uint32_t CLOCK = 48000000;
  uint32_t bestError = UINT32_MAX;
  uint16_t best = 0;

  for (uint8_t fast = 0; fast <= 1; ++fast) {
    for (uint8_t prescaler = 0; prescaler <= 3; ++prescaler) {
      const uint32_t base = CLOCK >> (12 - 3 * prescaler - fast);
      const uint32_t down = base / baud;
      for (uint32_t divisor = down; divisor <= down + 1; ++divisor) {
        if (divisor < (fast ? 9u : 2u) || divisor > 255) continue;
        const uint32_t rate  = base / divisor;
        const uint32_t error = rate > baud ? rate - baud : baud - rate;
        if (error < bestError) {
          bestError = error;
          best = ((0x100 - divisor) << 8) | (fast << 2) | prescaler;
        }
      }
    }
  }
  // A UART tolerates about 3% in total; beyond that nothing readable arrives.
  return bestError <= baud / 33 ? best : 0;
}

// Rate = 3 MHz / divisor, with the divisor in steps of 1/8. The fraction has
// its own encoding; 3 and 2 Mbaud are special values.
uint32_t ftdiDivisor(uint32_t baud) {
  static const uint8_t FRACTION[8] = {0, 3, 2, 4, 1, 5, 6, 7};
  if (baud >= 3000000) return 0;
  if (baud == 2000000) return 1;
  if (baud < 184) baud = 184;  // largest divisor: 14 bits plus fraction
  const uint32_t eighths = (24000000 + baud / 2) / baud;
  return (eighths >> 3) | ((uint32_t)FRACTION[eighths & 7] << 14);
}

}  // namespace usb
