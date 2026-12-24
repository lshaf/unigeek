#include "screens/ble/BleExtensionsMenuScreen.h"
#include "core/ScreenManager.h"
#ifndef MINI_BUILD
#include "screens/ble/chameleon/ChameleonMenuScreen.h"
#endif
#include "screens/ble/ClaudeBuddyScreen.h"

void BleExtensionsMenuScreen::onInit()
{
  setItems(_items);
}

void BleExtensionsMenuScreen::onItemSelected(uint8_t index)
{
  switch (index) {
#ifdef MINI_BUILD
    case 0: Screen.push(new ClaudeBuddyScreen()); break;
#else
    case 0: Screen.push(new ChameleonMenuScreen()); break;
    case 1: Screen.push(new ClaudeBuddyScreen()); break;
#endif
  }
}

void BleExtensionsMenuScreen::onBack()
{
  Screen.goBack();
}
