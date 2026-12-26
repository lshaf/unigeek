//
// LilyGO T-Embed CC1101 (ESP32-S3, 16MB flash, 8MB OPI PSRAM)
//

#pragma once
#include <stdint.h>

// ─── SPI Bus ──────────────────────────────────────────────
#define SPI_MOSI_PIN  9
#define SPI_MISO_PIN  10
#define SPI_SCK_PIN   11

// ─── SD Card ──────────────────────────────────────────────
#define SD_CS  13

static const uint8_t SS   = SD_CS;
static const uint8_t MOSI = SPI_MOSI_PIN;
static const uint8_t MISO = SPI_MISO_PIN;
static const uint8_t SCK  = SPI_SCK_PIN;

// ─── I2C (power, fuel gauge) ──────────────────────────────
#define GROVE_SDA  8
#define GROVE_SCL  18

static const uint8_t SDA = GROVE_SDA;
static const uint8_t SCL = GROVE_SCL;

// ─── PN532 NFC ────────────────────────────────────────────
#define PN532_RESET_PIN  45   // RSTPDN — must be driven HIGH to bring PN532 out of reset/power-down

// ─── LCD ──────────────────────────────────────────────────
#define LCD_CS  41
#define LCD_DC  16
#define LCD_BL  21
#define LCD_BL_CH  7

// ─── IR ───────────────────────────────────────────────────
#define IR_TX_PIN  2
#define IR_RX_PIN  1

// ─── CC1101 Sub-GHz ───────────────────────────────────────
#define CC1101_CS_PIN    12
#define CC1101_GDO0_PIN   3
#define CC1101_SW1_PIN   47
#define CC1101_SW0_PIN   48

// ─── NRF24L01+ (QWIIC port) ──────────────────────────────
#define NRF24_CE_PIN     43
#define NRF24_CSN_PIN    44

// ─── Rotary Encoder ───────────────────────────────────────
#define ENCODER_A    4
#define ENCODER_B    5
#define ENCODER_BTN  0   // encoder push (active LOW)
#define ENCODER_BK   6   // dedicated back button (active LOW)

// ─── RGB LED ring (WS2812B) ───────────────────────────────
#define RGB_LED     14   // addressable data pin
#define LED_COUNT    8   // pixels in the ring

// ─── Power ────────────────────────────────────────────────
#define PIN_POWER_ON  15  // keep HIGH to stay powered

// ─── TFT_eSPI config ──────────────────────────────────────
#define DISABLE_ALL_LIBRARY_WARNINGS 1
#define USER_SETUP_LOADED 1

#define ST7789_DRIVER
#define TFT_WIDTH   170
#define TFT_HEIGHT  320
#define TFT_MOSI    SPI_MOSI_PIN
#define TFT_SCLK    SPI_SCK_PIN
#define TFT_MISO    SPI_MISO_PIN
#define TFT_CS      LCD_CS
#define TFT_DC      LCD_DC
#define TFT_RST     -1     // shared with SPK_WCLK (40) — use software reset
#define TFT_BL      LCD_BL
#define TFT_INVERSION_ON
#define TFT_DEFAULT_ORIENTATION 3
#define USE_HSPI_PORT
#define TOUCH_CS    -1
#define SMOOTH_FONT
#define SPI_FREQUENCY       80000000
#define SPI_READ_FREQUENCY  20000000

// ─── Speaker (NS4168 I2S amp) ─────────────────────────────
#define SPK_BCLK      46
#define SPK_WCLK      40
#define SPK_DOUT      7
#define SPK_I2S_PORT  I2S_NUM_0

// ─── NFC (ST25R3916, optional external module) ────────────
// I2C uses the shared Grove bus (SDA/SCL). SPI CS/IRQ are free GPIOs —
// adjust if you wire a different pinout. Probe fails gracefully if no chip.
#define ST25R3916_CS_PIN   42
#define ST25R3916_IRQ_PIN  17
#define ST25R3916_SPI_HZ   5000000U

// ─── Firmware Feature Flags ───────────────────────────────
#define DEVICE_HAS_SOUND                 // NS4168 I2S speaker
#define DEVICE_HAS_VOLUME_CONTROL        // I2S amp supports setVolume()
#define DEVICE_HAS_USB_HID               // ESP32-S3 native USB OTG
#define DEVICE_HAS_USB_HOST              // USB host mode; BQ25896 boost supplies 5V on USB-C
#define DEVICE_SUPPORTS_BOOT_ISO          // Validated USB MSC + HID ISO boot
#define DEVICE_HAS_HID_VIRTUAL_KEYBOARD
#define DEVICE_HAS_WEBAUTHN              // FIDO2 / WebAuthn USB security key (CTAP2 + U2F)
#define DEVICE_HAS_LED_RING              // WS2812B ring → LED Effect setting
#define DEVICE_HAS_LIGHT_SLEEP           // Light sleep with wake via dedicated back button
#define DEVICE_HAS_DEEP_SLEEP            // Deep sleep with wake via dedicated back button
#define DEVICE_HAS_POWER_OFF             // BQ25896 can power off the device
#define DEVICE_HAS_CC1101_ANTENNA_SWITCH // SW0/SW1 select the RF band filter path
#define DEVICE_HAS_PN532_POWER_CONTROL   // On-board PN532 RSTPDN can be used for hard power-down
#define DEVICE_PN532_REINIT_IN_I2C       // On-board PN532 probe requires restarting InI2C on this board
#define DEVICE_HAS_ST25R3916             // expose ST25R3916 I2C/SPI modules (probe at runtime)
#define APP_MENU_POWER_OFF               // BQ25896 can power off the device
