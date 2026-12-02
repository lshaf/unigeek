//
// M5StickC Plus 2 — ESP32 with 8MB flash, PSRAM.
// No AXP192; uses GPIO 4 power hold, ADC battery, PWM backlight.
//

#include "core/Device.h"
#include "core/ConfigManager.h"
#include "core/Navigation.h"
#include "core/EncoderNavigation.h"
#include "core/Display.h"
#include "core/Power.h"
#include "core/Speaker.h"
#include <Wire.h>

static DisplayImpl          display;
static NavigationImpl       navigation;
static EncoderNavigation    encoderNavigation;
static PowerImpl            power;
static SpeakerBuzzer        speaker;
static ExtSpiClass      extSpi(VSPI);  // Grove port SPI (display uses HSPI)

Device* Device::createInstance() {
  pinMode(BTN_UP, INPUT);
  pinMode(BTN_A,  INPUT);
  pinMode(BTN_B,  INPUT);

  // Power hold — keep device alive when USB disconnected
  pinMode(PWR_HOLD_PIN, OUTPUT);
  digitalWrite(PWR_HOLD_PIN, HIGH);

  // Internal I2C for BM8563 RTC
  Wire1.begin(INTERNAL_SDA, INTERNAL_SCL);
  Wire.begin(GROVE_SDA, GROVE_SCL);          // Grove I2C (ExI2C)
  // Encoder HAT runs on a software-bit-banged bus (utils/M5HatMiniEncoderC_Soft.h)
  // on GPIO 0/26 — independent of Wire/Wire1.

  // PWM backlight
  display.initBacklight();

  // Grove port SPI — pins stored but NOT begun here.
  // GPIO 32/33 are shared with GPS UART2 (TX=32, RX=33).
  // CC1101Util::begin() calls extSpi.begin() when the bus is actually needed,
  // and GPS Serial2.begin() can freely claim the pins when CC1101 is idle.
  extSpi.setPins(V_SPI_SCK, V_SPI_MISO, V_SPI_MOSI, -1);

  auto* dev = new Device(display, power, &navigation, nullptr, &extSpi, &speaker);
  dev->ExI2C = &Wire;   // Grove I2C — Wire1 is reserved for RTC
  dev->InI2C = &Wire1;  // BM8563 RTC
  return dev;
}

void Device::applyNavMode() {
  String mode = Config.get(APP_CONFIG_NAV_MODE, APP_CONFIG_NAV_MODE_DEFAULT);
  if (mode == "encoder") {
    switchNavigation(&encoderNavigation);
  } else {
    switchNavigation(&navigation);
  }
}

void Device::boardHook() {
  // 3s hold on BTN_A resets nav mode to default
  static unsigned long _btnAHeld = 0;
  if (digitalRead(BTN_A) == LOW) {
    if (_btnAHeld == 0) _btnAHeld = millis();
    else if (millis() - _btnAHeld >= 3000) {
      Config.set(APP_CONFIG_NAV_MODE, APP_CONFIG_NAV_MODE_DEFAULT);
      Config.save(Storage);
      applyNavMode();
      _btnAHeld = 0;
    }
  } else {
    _btnAHeld = 0;
  }
}
