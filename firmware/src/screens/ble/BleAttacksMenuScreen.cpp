#include "screens/ble/BleAttacksMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/ble/BleSpamScreen.h"
#include "screens/ble/WhisperPairScreen.h"

void BleAttacksMenuScreen::onInit()
{
  setItems(_items);
}

void BleAttacksMenuScreen::onItemSelected(uint8_t index)
{
  switch (index) {
    case 0: Screen.push(new BleSpamScreen()); break;
    case 1: Screen.push(new WhisperPairScreen()); break;
  }
}

void BleAttacksMenuScreen::onBack()
{
  Screen.goBack();
}
