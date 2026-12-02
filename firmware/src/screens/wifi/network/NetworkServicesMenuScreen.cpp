#include "screens/wifi/network/NetworkServicesMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/WebFileManagerScreen.h"
#ifdef HAS_NET_TOOLS
#include "screens/wifi/network/Socks4ProxyScreen.h"
#endif

void NetworkServicesMenuScreen::onInit() {
  setItems(_items);
}

void NetworkServicesMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new WebFileManagerScreen()); break;
#ifdef HAS_NET_TOOLS
    case 1: Screen.push(new Socks4ProxyScreen());    break;
#endif
  }
}

void NetworkServicesMenuScreen::onBack() {
  Screen.goBack();
}
