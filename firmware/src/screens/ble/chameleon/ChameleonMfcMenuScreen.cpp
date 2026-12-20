#include "screens/ble/chameleon/ChameleonMfcMenuScreen.h"
#include "screens/ble/chameleon/ChameleonMfcAttacksMenuScreen.h"
#include "screens/ble/chameleon/ChameleonMfcKeysScreen.h"
#include "screens/ble/chameleon/ChameleonMfcNdefScreen.h"
#include "screens/ble/chameleon/ChameleonScanReaderScreen.h"
#include "screens/ble/chameleon/ChameleonMfcScreen.h"
#include "screens/ble/chameleon/ChameleonMfcToolsScreen.h"
#include "core/ScreenManager.h"

void ChameleonMfcMenuScreen::onInit() {
  _items[0] = {"Tag Operations"};
  _items[1] = {"NDEF Operations"};
  _items[2] = {"Detect Reader"};
  _items[3] = {"Attacks"};
  _items[4] = {"Keys"};
  setItems(_items);
}

void ChameleonMfcMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new ChameleonMfcToolsScreen());    break;
    case 1: Screen.push(new ChameleonMfcNdefScreen());     break;
    case 2: Screen.push(new ChameleonScanReaderScreen());  break;
    case 3: Screen.push(new ChameleonMfcAttacksMenuScreen());  break;
    case 4: Screen.push(new ChameleonMfcKeysScreen());     break;
  }
}

void ChameleonMfcMenuScreen::onBack() {
  Screen.goBack();
}
