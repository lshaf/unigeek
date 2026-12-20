#include "core/Device.h"
#include "core/Navigation.h"
#include "core/Display.h"
#include "core/Power.h"
#include "core/Keyboard.h"
#include "core/SpeakerI2s.h"

static DisplayImpl    display;
static KeyboardImpl   keyboard;
static NavigationImpl navigation(&keyboard);
static PowerImpl      power;
static ExtSpiClass    sdSpi(FSPI);
static SpeakerI2s     speaker;

void Device::boardHook() {}

Device* Device::createInstance() {
  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, HIGH);

  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);

  pinMode(CC1101_CS_PIN, OUTPUT);
  digitalWrite(CC1101_CS_PIN, HIGH);

  sdSpi.begin(SPI_SCK_PIN, SPI_MISO_PIN, SPI_MOSI_PIN, -1);

  Wire.begin(GROVE_SDA, GROVE_SCL);  // Grove I2C (ExI2C)

  auto* dev = new Device(display, power, &navigation, &keyboard, &sdSpi, &speaker);
  dev->ExI2C = &Wire;
  return dev;
}