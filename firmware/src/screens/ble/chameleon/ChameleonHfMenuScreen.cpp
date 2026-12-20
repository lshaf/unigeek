#include "screens/ble/chameleon/ChameleonHfMenuScreen.h"
#include "screens/ble/chameleon/ChameleonHfScreen.h"
#include "screens/ble/chameleon/ChameleonMenuScreen.h"
#include "screens/ble/chameleon/ChameleonMfcMenuScreen.h"
#include "screens/ble/chameleon/ChameleonMfuMenuScreen.h"
#include "core/ScreenManager.h"

void ChameleonHfMenuScreen::onInit() {
  _mainItems[0] = {"Scan Tag"};
  _mainItems[1] = {"Read Tag"};
  _mainItems[2] = {"Families & Protocols"};
  _items[0] = {"MIFARE Classic"};
  _items[1] = {"Ultralight / NTAG"};
  setItems(_mainItems, 3, _mainSelection);
}

void ChameleonHfMenuScreen::onItemSelected(uint8_t index) {
  if (!_families) {
    _mainSelection = index;
    if (index == 0) Screen.push(new ChameleonHfScreen());
    else if (index == 1) Screen.push(new ChameleonHfScreen(true));
    else {
      _families = true;
      setItems(_items, 2, _familySelection);
    }
    return;
  }
  _familySelection = index;
  if (index == 0) Screen.push(new ChameleonMfcMenuScreen());
  else if (index == 1) Screen.push(new ChameleonMfuMenuScreen());
}

void ChameleonHfMenuScreen::onBack() {
  if (_families) {
    _families = false;
    setItems(_mainItems, 3, _mainSelection);
  } else Screen.goBack();
}
