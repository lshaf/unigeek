//
// Created by L Shaf on 2026-02-23.
//

#include "screens/wifi/WifiMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/NetworkMenuScreen.h"
#include "screens/wifi/WifiAPScreen.h"
#include "screens/wifi/WifiMonitoringDetectionMenuScreen.h"
#include "screens/wifi/WifiAttacksMenuScreen.h"
#include "screens/wifi/WifiUnigotchiScreen.h"

void WifiMenuScreen::onInit() {
  setItems(_items);
}

void WifiMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new WifiAPScreen());                        break;
    case 1: Screen.push(new NetworkMenuScreen());                   break;
    case 2: Screen.push(new WifiMonitoringDetectionMenuScreen());     break;
    case 3: Screen.push(new WifiAttacksMenuScreen());               break;
    case 4: Screen.push(new WifiUnigotchiScreen());                 break;
  }
}

void WifiMenuScreen::onBack() {
  Screen.goBack();
}
