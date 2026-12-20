#include "screens/ble/BleSpamScreen.h"
#include "core/ScreenManager.h"
#include "screens/ble/BleSpamConfigScreen.h"

void BleSpamScreen::onInit()
{
  for (int i = 0; i < BleSpamUtil::ATTACK_COUNT; i++) {
    _items[i] = {BleSpamUtil::attackLabel(i)};
  }
  setItems(_items, BleSpamUtil::ATTACK_COUNT);
}

void BleSpamScreen::onItemSelected(uint8_t index)
{
  if (index >= BleSpamUtil::ATTACK_COUNT) return;
  Screen.push(new BleSpamConfigScreen(index));  // settings shown before spamming
}

void BleSpamScreen::onBack()
{
  Screen.goBack();
}
