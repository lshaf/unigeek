#include "screens/ble/BleMonitoringDetectionMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/ble/BleAnalyzerScreen.h"
#include "screens/ble/BleDetectorScreen.h"
#include "screens/ble/BleWatchdogScreen.h"
#include "screens/ble/BleWatchcatScreen.h"

void BleMonitoringDetectionMenuScreen::onInit()
{
  setItems(_items);
}

void BleMonitoringDetectionMenuScreen::onItemSelected(uint8_t index)
{
  switch (index) {
    case 0: Screen.push(new BleAnalyzerScreen()); break;
    case 1: Screen.push(new BleDetectorScreen()); break;
    case 2: Screen.push(new BleWatchdogScreen()); break;
    case 3: Screen.push(new BleWatchcatScreen()); break;
  }
}

void BleMonitoringDetectionMenuScreen::onBack()
{
  Screen.goBack();
}
