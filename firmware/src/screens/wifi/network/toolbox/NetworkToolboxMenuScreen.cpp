#include "screens/wifi/network/toolbox/NetworkToolboxMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/toolbox/PingScreen.h"
#include "screens/wifi/network/toolbox/TracerouteScreen.h"
#include "screens/wifi/network/toolbox/DnsLookupScreen.h"
#include "screens/wifi/network/toolbox/HttpRequestScreen.h"
#include "screens/wifi/network/toolbox/WolMenuScreen.h"

void NetworkToolboxMenuScreen::onInit() {
  setItems(_items);
}

void NetworkToolboxMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new PingScreen()); break;
    case 1: Screen.push(new TracerouteScreen()); break;
    case 2: Screen.push(new DnsLookupScreen()); break;
    case 3: Screen.push(new HttpRequestScreen()); break;
    case 4: Screen.push(new WolMenuScreen()); break;
  }
}
