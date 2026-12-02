#include "screens/wifi/WifiAttacksMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/WifiRogueAPScreen.h"
#include "screens/wifi/WifiEvilTwinScreen.h"
#include "screens/wifi/karma/WifiKarmaMenuScreen.h"
#include "screens/wifi/WifiDeauthDisassocScreen.h"
#include "screens/wifi/WifiCsaSpoofScreen.h"
#include "screens/wifi/WifiQuietDosScreen.h"
#include "screens/wifi/WifiBeaconFloodScreen.h"
#include "screens/wifi/WifiCiwZeroclickScreen.h"
#include "screens/wifi/WifiEapolScreen.h"
#include "screens/wifi/WifiPmkidCaptureScreen.h"
#include "screens/wifi/WifiEapolBruteForceScreen.h"

void WifiAttacksMenuScreen::onInit() {
  setItems(_items);
}

void WifiAttacksMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new WifiDeauthDisassocScreen()); break;
    case 1: Screen.push(new WifiCsaSpoofScreen()); break;
    case 2: Screen.push(new WifiQuietDosScreen()); break;
    case 3: Screen.push(new WifiBeaconFloodScreen()); break;
    case 4: Screen.push(new WifiRogueAPScreen()); break;
    case 5: Screen.push(new WifiEvilTwinScreen()); break;
    case 6: Screen.push(new WifiKarmaMenuScreen()); break;
    case 7: Screen.push(new WifiEapolScreen()); break;
    case 8: Screen.push(new WifiPmkidCaptureScreen()); break;
    case 9: Screen.push(new WifiEapolBruteForceScreen()); break;
    case 10: Screen.push(new WifiCiwZeroclickScreen()); break;
  }
}

void WifiAttacksMenuScreen::onBack() {
  Screen.goBack();
}
