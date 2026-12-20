#include "screens/wifi/network/NetworkInternetMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/WorldClockScreen.h"
#include "screens/wifi/network/WikipediaScreen.h"
#include "screens/wifi/network/WiGLEScreen.h"
#include "screens/wifi/network/DownloadScreen.h"

void NetworkInternetMenuScreen::onInit() {
  setItems(_items);
}

void NetworkInternetMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new WorldClockScreen()); break;
    case 1: Screen.push(new WikipediaScreen());  break;
    case 2: Screen.push(new WiGLEScreen());      break;
    case 3: Screen.push(new DownloadScreen());   break;
  }
}

void NetworkInternetMenuScreen::onBack() {
  Screen.goBack();
}
