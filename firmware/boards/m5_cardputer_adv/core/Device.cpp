#include "core/Device.h"
#include "core/Navigation.h"
#include "core/Display.h"
#include "core/Power.h"
#include "core/Keyboard.h"
#include "core/Speaker.h"

static DisplayImpl    display;
static KeyboardImpl   keyboard;
static NavigationImpl navigation(&keyboard);
static PowerImpl      power;
static ExtSpiClass    sdSpi;
static SpeakerADV     speaker;

void Device::boardHook() {}

Device* Device::createInstance() {
  pinMode(LCD_BL, OUTPUT);
  digitalWrite(LCD_BL, HIGH);
  pinMode(LORA_CS, OUTPUT);
  digitalWrite(LORA_CS, HIGH);    // deselect LoRa so it doesn't interfere with SD
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
#ifdef DEVICE_HAS_ST25R3916
  pinMode(ST25R3916_CS_PIN, OUTPUT);
  digitalWrite(ST25R3916_CS_PIN, HIGH);
#endif
  sdSpi.begin(SPI_SCK_PIN, SPI_MISO_PIN, SPI_MOSI_PIN, -1);

  Wire.begin(GROVE_SDA, GROVE_SCL);  // Grove I2C (ExI2C) — Wire1 is reserved for keyboard+codec

  auto* dev = new Device(display, power, &navigation, &keyboard, &sdSpi, &speaker);
  dev->ExI2C = &Wire;   // Grove I2C
  dev->InI2C = &Wire1;  // TCA8418 keyboard + ES8311 codec
  return dev;
}