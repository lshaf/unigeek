#include "utils/usb/UsbHostUtil.h"

#ifdef DEVICE_HAS_USB_HOST

#include <freertos/semphr.h>
#include <freertos/stream_buffer.h>
#include "usb/usb_host.h"
#include "utils/usb/UsbProfile.h"

namespace {

constexpr uint32_t    TASK_STACK      = 4096;
constexpr UBaseType_t LIB_PRIORITY    = 3;
constexpr UBaseType_t CLIENT_PRIORITY = 2;

constexpr uint8_t  CLASS_HUB          = 0x09;
constexpr size_t   IN_SIZE            = 512;
constexpr size_t   OUT_SIZE           = 256;
constexpr size_t   CONTROL_DATA_SIZE  = 64;
constexpr size_t   SETUP_SIZE         = 8;
constexpr size_t   RX_BUFFER          = 4096;
constexpr size_t   TX_BUFFER          = 512;
constexpr uint32_t CONTROL_TIMEOUT_MS = 1000;
constexpr uint32_t STOP_TIMEOUT_MS    = 500;
constexpr uint32_t REQUEST_TIMEOUT_MS = 5000;
constexpr uint32_t WRITE_TIMEOUT_MS   = 200;
constexpr uint32_t RETRY_DELAY_MS     = 20;
constexpr uint8_t  MAX_ERRORS         = 5;

enum Command : uint8_t { CMD_NONE, CMD_OPEN, CMD_CLOSE };

usb_host_client_handle_t g_client = nullptr;

// ── Client task state ─────────────────────────────────────────────────────────
// Only the client task touches these. The callbacks run on it as well, inside
// usb_host_client_handle_events(), so no locking is needed.

usb_device_handle_t g_device     = nullptr;
uint8_t             g_newAddress = 0;
bool                g_gone       = false;

usb_transfer_t* g_control = nullptr;  // transfers are allocated once and kept:
usb_transfer_t* g_in      = nullptr;  // one can still be in flight after a
usb_transfer_t* g_out     = nullptr;  // timeout and must not be freed then
bool            g_controlBusy = false;
bool            g_inBusy      = false;
bool            g_outBusy     = false;

usb::SerialChip g_chip    = usb::CHIP_NONE;
usb::SerialPort g_port;
bool            g_claimed = false;
bool            g_running = false;  // the data endpoints are in use
bool            g_inFailed  = false;
bool            g_outFailed = false;
uint8_t         g_errors    = 0;    // consecutive failed transfers

// ── Shared with the callers ───────────────────────────────────────────────────

StreamBufferHandle_t      g_rx   = nullptr;  // client task → reader
StreamBufferHandle_t      g_tx   = nullptr;  // writer → client task
SemaphoreHandle_t         g_done = nullptr;
volatile uint8_t          g_command  = CMD_NONE;
volatile bool             g_result   = false;
volatile bool             g_rxPaused = false;  // reader too slow: no IN transfer pending
UsbHostUtil::SerialConfig g_config;

// ── Events ────────────────────────────────────────────────────────────────────

void onClientEvent(const usb_host_client_event_msg_t* message, void*) {
  if (message->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    g_newAddress = message->new_dev.address;
  } else if (message->event == USB_HOST_CLIENT_EVENT_DEV_GONE &&
             message->dev_gone.dev_hdl == g_device) {
    g_gone = true;
  }
}

void onControlDone(usb_transfer_t*) { g_controlBusy = false; }

void onOutDone(usb_transfer_t* transfer) {
  g_outBusy = false;
  if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) g_outFailed = true;
  else                                                   g_errors = 0;
}

void submitIn() {
  if (!g_running || g_inBusy || g_inFailed) return;
  if (xStreamBufferSpacesAvailable(g_rx) < IN_SIZE) {
    g_rxPaused = true;  // the device holds its data until the reader catches up
    return;
  }
  g_rxPaused     = false;
  g_in->num_bytes = (IN_SIZE / g_port.packetIn) * g_port.packetIn;
  g_inBusy = usb_host_transfer_submit(g_in) == ESP_OK;
  if (!g_inBusy) g_inFailed = true;
}

void onInDone(usb_transfer_t* transfer) {
  g_inBusy = false;
  if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) {
    g_inFailed = true;
    return;
  }
  g_errors = 0;

  const uint8_t* data = transfer->data_buffer;
  const size_t   len  = transfer->actual_num_bytes;
  if (g_chip == usb::CHIP_FTDI) {
    // Every packet starts with two modem status bytes.
    for (size_t pos = 0; pos < len; pos += g_port.packetIn) {
      const size_t packet = min((size_t)g_port.packetIn, len - pos);
      if (packet > 2) xStreamBufferSend(g_rx, data + pos + 2, packet - 2, 0);
    }
  } else if (len > 0) {
    xStreamBufferSend(g_rx, data, len, 0);
  }
  submitIn();
}

// ── Control requests ──────────────────────────────────────────────────────────

// Runs the event loop until the condition clears. False on timeout.
bool pumpWhile(const bool& busy, uint32_t timeoutMs) {
  const uint32_t start = millis();
  while (busy && millis() - start < timeoutMs) {
    usb_host_client_handle_events(g_client, pdMS_TO_TICKS(10));
  }
  return !busy;
}

bool control(uint8_t type, uint8_t request, uint16_t value, uint16_t index,
             uint8_t* data = nullptr, uint16_t len = 0) {
  if (!g_device || g_gone || g_controlBusy || len > CONTROL_DATA_SIZE) return false;

  const bool in    = type & 0x80;
  uint8_t*   setup = g_control->data_buffer;
  setup[0] = type;
  setup[1] = request;
  setup[2] = value & 0xFF;
  setup[3] = value >> 8;
  setup[4] = index & 0xFF;
  setup[5] = index >> 8;
  setup[6] = len & 0xFF;
  setup[7] = len >> 8;
  if (!in && len) memcpy(setup + SETUP_SIZE, data, len);

  // The host library wants IN lengths rounded up to whole packets; 64 is a
  // multiple of every control packet size.
  g_control->num_bytes        = SETUP_SIZE + (in && len ? CONTROL_DATA_SIZE : len);
  g_control->device_handle    = g_device;
  g_control->bEndpointAddress = 0;
  g_control->callback         = onControlDone;
  g_control->context          = nullptr;

  g_controlBusy = true;
  if (usb_host_transfer_submit_control(g_client, g_control) != ESP_OK) {
    g_controlBusy = false;
    return false;
  }
  if (!pumpWhile(g_controlBusy, CONTROL_TIMEOUT_MS)) return false;
  if (g_control->status != USB_TRANSFER_STATUS_COMPLETED) return false;
  if (in && len) {
    if (g_control->actual_num_bytes < (int)(SETUP_SIZE + len)) return false;
    memcpy(data, setup + SETUP_SIZE, len);
  }
  return true;
}

void putUint32(uint8_t* out, uint32_t value) {
  for (uint8_t i = 0; i < 4; ++i) out[i] = value >> (8 * i);
}

// 0 = none, 1 = odd, 2 = even: the same numbering in CDC, CP210x and FTDI.
uint8_t parityCode(char parity) { return parity == 'O' ? 1 : parity == 'E' ? 2 : 0; }

bool configureCdc(const UsbHostUtil::SerialConfig& config) {
  uint8_t coding[7];
  putUint32(coding, config.baud);
  coding[4] = config.stopBits == 2 ? 2 : 0;
  coding[5] = parityCode(config.parity);
  coding[6] = config.dataBits;
  // Both requests are optional in the standard. Boards with native USB have no
  // UART behind them and some refuse one or the other.
  control(0x21, 0x20, 0, g_port.controlInterface, coding, sizeof(coding));
  control(0x21, 0x22, config.dtrRts ? 0x03 : 0x00, g_port.controlInterface);
  return !g_gone && !g_controlBusy;
}

bool configureCh34x(const UsbHostUtil::SerialConfig& config) {
  uint8_t version[2] = {};
  uint16_t divisor = usb::ch34xDivisor(config.baud);
  if (!divisor || !control(0xC0, 0x5F, 0, 0, version, sizeof(version))) return false;

  const bool plain = config.dataBits == 8 && config.parity == 'N' && config.stopBits == 1;
  if (version[0] < 0x30 && !plain) return false;  // old chips only do 8N1
  if (version[0] > 0x27) divisor |= 0x80;         // send received bytes without waiting for a full packet

  uint8_t line = 0xC0 | (config.dataBits == 7 ? 0x02 : 0x03);  // receiver and transmitter on
  if (config.parity != 'N') line |= 0x08;
  if (config.parity == 'E') line |= 0x10;
  if (config.stopBits == 2) line |= 0x04;

  if (!control(0x40, 0xA1, 0, 0)) return false;
  if (!control(0x40, 0x9A, 0x1312, divisor)) return false;
  if (version[0] >= 0x30 && !control(0x40, 0x9A, 0x2518, line)) return false;
  return control(0x40, 0xA4, config.dtrRts ? 0xFF9F : 0xFFFF, 0);  // DTR and RTS are active low
}

bool configureCp210x(const UsbHostUtil::SerialConfig& config) {
  uint8_t baud[4];
  putUint32(baud, config.baud);
  const uint16_t line = (config.dataBits << 8) | (parityCode(config.parity) << 4) | (config.stopBits == 2 ? 2 : 0);
  return control(0x41, 0x00, 1, g_port.dataInterface) &&  // enable the UART
         control(0x41, 0x1E, 0, g_port.dataInterface, baud, sizeof(baud)) &&
         control(0x41, 0x03, line, g_port.dataInterface) &&
         control(0x41, 0x07, config.dtrRts ? 0x0303 : 0x0300, g_port.dataInterface);
}

bool configureFtdi(const UsbHostUtil::SerialConfig& config, uint8_t interfaces) {
  const uint8_t  channel = interfaces > 1 ? g_port.dataInterface + 1 : 0;
  const uint32_t divisor = usb::ftdiDivisor(config.baud);
  uint16_t index = divisor >> 16;
  if (channel) index = (index << 8) | channel;
  const uint16_t line = config.dataBits | (parityCode(config.parity) << 8) | ((config.stopBits == 2 ? 2 : 0) << 11);
  return control(0x40, 0x00, 0, channel) &&  // reset
         control(0x40, 0x03, divisor & 0xFFFF, index) &&
         control(0x40, 0x04, line, channel) &&
         control(0x40, 0x02, 0, channel) &&  // no flow control
         control(0x40, 0x01, config.dtrRts ? 0x0303 : 0x0300, channel);
}

// ── Serial port ───────────────────────────────────────────────────────────────

bool allocateBuffers() {
  if (!g_control && usb_host_transfer_alloc(SETUP_SIZE + CONTROL_DATA_SIZE, 0, &g_control) != ESP_OK) g_control = nullptr;
  if (!g_in  && usb_host_transfer_alloc(IN_SIZE,  0, &g_in)  != ESP_OK) g_in  = nullptr;
  if (!g_out && usb_host_transfer_alloc(OUT_SIZE, 0, &g_out) != ESP_OK) g_out = nullptr;
  if (!g_rx) g_rx = xStreamBufferCreate(RX_BUFFER, 1);
  if (!g_tx) g_tx = xStreamBufferCreate(TX_BUFFER, 1);
  return g_control && g_in && g_out && g_rx && g_tx;
}

void stopPort() {
  g_running  = false;
  g_rxPaused = false;
  if (!g_claimed) return;

  // Pending transfers come back through their callbacks once flushed.
  if (g_inBusy)  { usb_host_endpoint_halt(g_device, g_port.endpointIn);  usb_host_endpoint_flush(g_device, g_port.endpointIn); }
  if (g_outBusy) { usb_host_endpoint_halt(g_device, g_port.endpointOut); usb_host_endpoint_flush(g_device, g_port.endpointOut); }
  pumpWhile(g_inBusy, STOP_TIMEOUT_MS);
  pumpWhile(g_outBusy, STOP_TIMEOUT_MS);
  if (!g_gone) {
    usb_host_endpoint_clear(g_device, g_port.endpointIn);
    usb_host_endpoint_clear(g_device, g_port.endpointOut);
  }
  usb_host_interface_release(g_client, g_device, g_port.dataInterface);
  g_claimed = false;
}

bool startPort(const UsbHostUtil::SerialConfig& config) {
  if (!g_device || g_gone || g_claimed || !allocateBuffers()) return false;
  if (g_controlBusy || g_inBusy || g_outBusy) return false;  // left over from a stuck device

  const usb_device_desc_t* desc = nullptr;
  const usb_config_desc_t* conf = nullptr;
  if (usb_host_get_device_descriptor(g_device, &desc) != ESP_OK ||
      usb_host_get_active_config_descriptor(g_device, &conf) != ESP_OK || !desc || !conf) return false;

  const uint8_t* raw = reinterpret_cast<const uint8_t*>(conf);
  g_chip = usb::identifyChip(desc->idVendor, desc->idProduct, raw, conf->wTotalLength);
  if (!usb::chipSupported(g_chip) || !usb::findSerialPort(g_chip, raw, conf->wTotalLength, g_port)) return false;
  if (g_port.packetIn > IN_SIZE) return false;
  if (usb_host_interface_claim(g_client, g_device, g_port.dataInterface, 0) != ESP_OK) return false;
  g_claimed = true;

  bool ok = false;
  switch (g_chip) {
    case usb::CHIP_CDC_ACM: ok = configureCdc(config);    break;
    case usb::CHIP_CH34X:   ok = configureCh34x(config);  break;
    case usb::CHIP_CP210X:  ok = configureCp210x(config); break;
    case usb::CHIP_FTDI:    ok = configureFtdi(config, conf->bNumInterfaces); break;
    default: break;
  }
  if (!ok) {
    stopPort();
    return false;
  }

  g_in->device_handle     = g_device;
  g_in->bEndpointAddress  = g_port.endpointIn;
  g_in->callback          = onInDone;
  g_in->context           = nullptr;
  g_out->device_handle    = g_device;
  g_out->bEndpointAddress = g_port.endpointOut;
  g_out->callback         = onOutDone;
  g_out->context          = nullptr;

  xStreamBufferReset(g_rx);
  xStreamBufferReset(g_tx);
  g_inFailed = g_outFailed = false;
  g_errors   = 0;
  g_running  = true;
  submitIn();
  return true;
}

void submitOut() {
  if (!g_running || g_outBusy || g_outFailed) return;
  const size_t len = xStreamBufferReceive(g_tx, g_out->data_buffer, OUT_SIZE, 0);
  if (len == 0) return;
  g_out->num_bytes = len;
  g_outBusy = usb_host_transfer_submit(g_out) == ESP_OK;
  if (!g_outBusy) g_outFailed = true;
}

// Clear a halted endpoint on both sides. False when the port should be given up.
bool recover(uint8_t endpoint, bool& failed) {
  if (++g_errors > MAX_ERRORS) return false;
  if (usb_host_endpoint_clear(g_device, endpoint) != ESP_OK) return true;  // retried later
  control(0x02, 0x01, 0, endpoint);  // CLEAR_FEATURE(ENDPOINT_HALT)
  failed = false;
  return true;
}

// ── Detection ─────────────────────────────────────────────────────────────────

// USB strings are UTF-16LE; keep printable ASCII, the display font has no more.
void copyString(const usb_str_desc_t* desc, char* out, size_t len) {
  out[0] = '\0';
  if (!desc || desc->bLength < 2) return;
  const uint8_t* raw   = reinterpret_cast<const uint8_t*>(desc);
  const size_t   units = (desc->bLength - 2) / 2;
  size_t n = 0;
  for (size_t i = 0; i < units && n + 1 < len; ++i) {
    const uint16_t c = raw[2 + i * 2] | (raw[3 + i * 2] << 8);
    out[n++] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
  }
  out[n] = '\0';
}

bool readDevice(uint8_t address, UsbHostUtil::DeviceInfo& out) {
  if (usb_host_device_open(g_client, address, &g_device) != ESP_OK) {
    g_device = nullptr;
    return false;
  }

  const usb_device_desc_t* desc   = nullptr;
  const usb_config_desc_t* config = nullptr;
  usb_device_info_t        info   = {};
  if (usb_host_get_device_descriptor(g_device, &desc) != ESP_OK ||
      usb_host_get_active_config_descriptor(g_device, &config) != ESP_OK ||
      usb_host_device_info(g_device, &info) != ESP_OK || !desc || !config) {
    usb_host_device_close(g_client, g_device);
    g_device = nullptr;
    return false;
  }

  out.vid        = desc->idVendor;
  out.pid        = desc->idProduct;
  out.devClass   = desc->bDeviceClass;
  out.isHub      = desc->bDeviceClass == CLASS_HUB;
  out.interfaces = config->bNumInterfaces;
  out.maxPowerMa = config->bMaxPower * 2;
  out.lowSpeed   = info.speed == USB_SPEED_LOW;
  out.chip       = usb::identifyChip(out.vid, out.pid, reinterpret_cast<const uint8_t*>(config), config->wTotalLength);
  copyString(info.str_desc_product, out.product, sizeof(out.product));
  return true;
}

}  // namespace

// ── Public interface ──────────────────────────────────────────────────────────

UsbHostUtil& UsbHostUtil::instance() {
  static UsbHostUtil s_instance;
  return s_instance;
}

bool UsbHostUtil::begin() {
  if (_started) return true;

  if (!usb::claimUsbProfile(usb::UsbProfile::HOST)) {
    _failReason = FAIL_USB_BUSY;
    return false;
  }

  _failReason = FAIL_INSTALL;
  if (!g_done) g_done = xSemaphoreCreateBinary();
  if (!g_done) return false;

  usb_host_config_t hostConfig = {};
  hostConfig.skip_phy_setup = false;
  hostConfig.intr_flags     = ESP_INTR_FLAG_LEVEL1;
  if (usb_host_install(&hostConfig) != ESP_OK) return false;

  usb_host_client_config_t clientConfig = {};
  clientConfig.is_synchronous              = false;
  clientConfig.max_num_event_msg           = 5;
  clientConfig.async.client_event_callback = onClientEvent;
  clientConfig.async.callback_arg          = nullptr;
  if (usb_host_client_register(&clientConfig, &g_client) != ESP_OK) {
    usb_host_uninstall();
    return false;
  }

  // The client task only waits for events until the library task runs, so it
  // can be created first and removed safely if the second one fails.
  TaskHandle_t clientTask = nullptr;
  if (xTaskCreate(_clientTask, "usb_host_cli", TASK_STACK, this, CLIENT_PRIORITY, &clientTask) != pdPASS ||
      xTaskCreate(_libTask, "usb_host_lib", TASK_STACK, nullptr, LIB_PRIORITY, nullptr) != pdPASS) {
    if (clientTask) vTaskDelete(clientTask);
    usb_host_client_deregister(g_client);
    usb_host_uninstall();
    g_client = nullptr;
    return false;
  }

  _failReason = FAIL_NONE;
  _started    = true;
  return true;
}

bool UsbHostUtil::device(DeviceInfo& out) {
  portENTER_CRITICAL(&_mux);
  const bool present = _present;
  if (present) out = _info;
  portEXIT_CRITICAL(&_mux);
  return present;
}

void UsbHostUtil::_publish(const DeviceInfo* info) {
  portENTER_CRITICAL(&_mux);
  _present = info != nullptr;
  if (info) _info = *info;
  _revision = _revision + 1;
  portEXIT_CRITICAL(&_mux);
}

bool UsbHostUtil::_request(uint8_t command) {
  if (!_started) return false;
  xSemaphoreTake(g_done, 0);  // a previous request may have finished after its timeout
  g_result  = false;
  g_command = command;
  usb_host_client_unblock(g_client);
  return xSemaphoreTake(g_done, pdMS_TO_TICKS(REQUEST_TIMEOUT_MS)) == pdTRUE && g_result;
}

bool UsbHostUtil::openSerial(const SerialConfig& config) {
  if (_serialOpen) closeSerial();
  g_config = config;
  return _request(CMD_OPEN);
}

void UsbHostUtil::closeSerial() {
  _request(CMD_CLOSE);
}

size_t UsbHostUtil::readSerial(uint8_t* buf, size_t max) {
  if (!g_rx || !buf || max == 0) return 0;
  const size_t n = xStreamBufferReceive(g_rx, buf, max, 0);
  if (g_rxPaused && xStreamBufferSpacesAvailable(g_rx) >= IN_SIZE) usb_host_client_unblock(g_client);
  return n;
}

size_t UsbHostUtil::writeSerial(const uint8_t* data, size_t len) {
  size_t sent = 0;
  const uint32_t start = millis();
  while (sent < len && _serialOpen) {
    sent += xStreamBufferSend(g_tx, data + sent, len - sent, pdMS_TO_TICKS(10));
    usb_host_client_unblock(g_client);
    if (millis() - start >= WRITE_TIMEOUT_MS) break;
  }
  return sent;
}

// ── Tasks ─────────────────────────────────────────────────────────────────────

void UsbHostUtil::_libTask(void*) {
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
  }
}

void UsbHostUtil::_clientTask(void* arg) {
  auto* self = static_cast<UsbHostUtil*>(arg);
  for (;;) {
    // Work can be left over from an event that arrived inside pumpWhile().
    const bool retry   = g_running && (g_inFailed || g_outFailed);
    const bool pending = g_gone || g_newAddress != 0 || g_command != CMD_NONE;
    const TickType_t wait = pending ? 0 : retry ? pdMS_TO_TICKS(RETRY_DELAY_MS) : portMAX_DELAY;
    usb_host_client_handle_events(g_client, wait);

    // Detach first: a quick re-plug can deliver both events at once.
    if (g_gone) {
      self->_serialOpen = false;
      stopPort();
      usb_host_device_close(g_client, g_device);  // lets the library free it
      g_device = nullptr;
      g_gone   = false;
      self->_publish(nullptr);
    }
    if (g_newAddress != 0) {
      const uint8_t address = g_newAddress;
      g_newAddress = 0;
      DeviceInfo info;
      if (!g_device && readDevice(address, info)) self->_publish(&info);
    }

    if (g_command != CMD_NONE) {
      const uint8_t command = g_command;
      g_command = CMD_NONE;
      if (command == CMD_OPEN) {
        g_result = startPort(g_config);
        self->_serialOpen = g_result;
      } else {
        self->_serialOpen = false;
        stopPort();
        g_result = true;
      }
      xSemaphoreGive(g_done);
    }

    if (g_running && !g_gone) {
      bool usable = true;
      if (g_inFailed)            usable = recover(g_port.endpointIn, g_inFailed);
      if (usable && g_outFailed) usable = recover(g_port.endpointOut, g_outFailed);
      if (!usable) {
        self->_serialOpen = false;
        stopPort();
      } else {
        submitIn();
        submitOut();
      }
    }
  }
}

#endif  // DEVICE_HAS_USB_HOST
