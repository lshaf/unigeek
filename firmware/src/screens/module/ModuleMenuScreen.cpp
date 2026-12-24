#include "screens/module/ModuleMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/MainMenuScreen.h"
#include "screens/module/GpsScreen.h"
#include "screens/module/IrScreen.h"
#include "screens/module/SubGhzScreen.h"
#include "screens/module/M5RF433Screen.h"
#include "screens/module/NRF24Screen.h"
#include "screens/module/PinSettingsScreen.h"
#include "screens/module/ShowHideModulesScreen.h"
#ifndef BOARD_4MB
#include "screens/module/MFRC522Screen.h"
#include "screens/module/PN532UartScreen.h"
#include "screens/module/PN532I2cScreen.h"
#include "screens/module/ST25R3916Screen.h"
#endif

void ModuleMenuScreen::onInit() {
  _visibleCount = 0;
  for (uint8_t i = 0; i < ModuleRegistry::MOD_COUNT; i++) {
    const uint8_t id = ModuleRegistry::DISPLAY_ORDER[i];
    if (!ModuleRegistry::isAvailable(id)) continue;
    if (id != ModuleRegistry::MOD_PIN_SETTING && ModuleRegistry::isHidden(id)) continue;
    _items[_visibleCount].label    = ModuleRegistry::LABELS[id];
    _items[_visibleCount].sublabel = nullptr;
    _ids[_visibleCount]            = id;
    _visibleCount++;
  }
  _items[_visibleCount].label    = "Show/Hide Modules";
  _items[_visibleCount].sublabel = nullptr;
  _ids[_visibleCount]            = kShowHide;
  _visibleCount++;
  setItems(_items, _visibleCount);
}

void ModuleMenuScreen::onBack() {
  Screen.goBack();
}

void ModuleMenuScreen::onItemSelected(uint8_t index) {
  if (index >= _visibleCount) return;
  switch (_ids[index]) {
#ifndef BOARD_4MB
    case ModuleRegistry::MOD_MFRC522_I2C: Screen.push(new MFRC522Screen());    break;
    case ModuleRegistry::MOD_PN532_UART:  Screen.push(new PN532UartScreen());  break;
    case ModuleRegistry::MOD_PN532_I2C:   Screen.push(new PN532I2cScreen());   break;
#endif
    case ModuleRegistry::MOD_GPS:         Screen.push(new GpsScreen());        break;
    case ModuleRegistry::MOD_IR:          Screen.push(new IrScreen());         break;
    case ModuleRegistry::MOD_SUBGHZ:      Screen.push(new SubGhzScreen());     break;
    case ModuleRegistry::MOD_M5_RF433:    Screen.push(new M5RF433Screen());    break;
    case ModuleRegistry::MOD_NRF24:       Screen.push(new NRF24Screen());      break;
    case ModuleRegistry::MOD_PIN_SETTING: Screen.push(new PinSettingsScreen()); break;
    case kShowHide:                       Screen.push(new ShowHideModulesScreen()); break;
#ifndef BOARD_4MB
    case ModuleRegistry::MOD_ST25R3916:     Screen.push(new ST25R3916Screen(ST25R3916Screen::Interface::I2C)); break;
    case ModuleRegistry::MOD_ST25R3916_SPI: Screen.push(new ST25R3916Screen(ST25R3916Screen::Interface::SPI)); break;
#endif
  }
}