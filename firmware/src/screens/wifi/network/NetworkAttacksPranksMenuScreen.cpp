#include "screens/wifi/network/NetworkAttacksPranksMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/NetworkMitmScreen.h"
#include "screens/wifi/network/DhcpAttackScreen.h"
#include "screens/wifi/network/CastBombScreen.h"
#include "screens/wifi/network/BonjourSpamScreen.h"
#include "screens/wifi/network/PrinterPrankScreen.h"
#ifdef HAS_NET_TOOLS
#include "screens/wifi/network/ResponderScreen.h"
#include "screens/wifi/network/NtlmCrackScreen.h"
#endif

void NetworkAttacksPranksMenuScreen::onInit() {
  setItems(_items);
}

void NetworkAttacksPranksMenuScreen::onItemSelected(uint8_t index) {
  auto openCut = []() { auto* s = new NetworkMitmScreen(); s->setCutMode(); Screen.push(s); };
#ifdef HAS_NET_TOOLS
  switch (index) {
    case 0: Screen.push(new NetworkMitmScreen());  break;
    case 1: openCut();                             break;
    case 2: Screen.push(new DhcpAttackScreen());   break;
    case 3: Screen.push(new ResponderScreen());    break;
    case 4: Screen.push(new NtlmCrackScreen());    break;
    case 5: Screen.push(new CastBombScreen());     break;
    case 6: Screen.push(new BonjourSpamScreen());  break;
    case 7: Screen.push(new PrinterPrankScreen()); break;
  }
#else
  switch (index) {
    case 0: Screen.push(new NetworkMitmScreen());  break;
    case 1: openCut();                             break;
    case 2: Screen.push(new DhcpAttackScreen());   break;
    case 3: Screen.push(new CastBombScreen());     break;
    case 4: Screen.push(new BonjourSpamScreen());  break;
    case 5: Screen.push(new PrinterPrankScreen()); break;
  }
#endif
}

void NetworkAttacksPranksMenuScreen::onBack() {
  Screen.goBack();
}
