#include "screens/wifi/WifiMonitoringDetectionMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/WifiAnalyzerScreen.h"
#include "screens/wifi/WifiTrafficAnalyzerScreen.h"
#include "screens/wifi/WifiPacketMonitorScreen.h"
#include "screens/wifi/WifiPacketSnifferScreen.h"
#include "screens/wifi/WifiWatchdogScreen.h"
#include "screens/wifi/WifiWatchcatScreen.h"

void WifiMonitoringDetectionMenuScreen::onInit() {
  setItems(_items);
}

void WifiMonitoringDetectionMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new WifiAnalyzerScreen());      break;
    case 1: Screen.push(new WifiTrafficAnalyzerScreen()); break;
    case 2: Screen.push(new WifiPacketMonitorScreen());  break;
    case 3: Screen.push(new WifiPacketSnifferScreen());  break;
    case 4: Screen.push(new WifiWatchdogScreen());       break;
    case 5: Screen.push(new WifiWatchcatScreen());       break;
  }
}

void WifiMonitoringDetectionMenuScreen::onBack() {
  Screen.goBack();
}
