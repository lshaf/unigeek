#include "screens/ble/BleMenuScreen.h"
#include "ui/actions/ConfirmAction.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "screens/MainMenuScreen.h"
#include "screens/ble/BleMonitoringDetectionMenuScreen.h"
#include "screens/ble/BleAttacksMenuScreen.h"
#include "screens/ble/BleExtensionsMenuScreen.h"
#include "screens/hid/KeyboardScreen.h"
#include "core/ScreenMirror.h"
#include "utils/uart/BleFileManager.h"
#include "utils/uart/UartFileManager.h"

void BleMenuScreen::onInit()
{
  _items[BLE_REMOTE_IDX].sublabel = BleFM.isActive() ? "On" : "Off";
  setItems(_items);
}

void BleMenuScreen::onItemSelected(uint8_t index)
{
  switch (index) {
    case BLE_REMOTE_IDX: _toggleRemoteDevice();                break;
    case 1: Screen.push(new KeyboardScreen(KeyboardScreen::MODE_BLE)); break;
    case 2: Screen.push(new BleMonitoringDetectionMenuScreen()); break;
    case 3: Screen.push(new BleAttacksMenuScreen());           break;
    case 4: Screen.push(new BleExtensionsMenuScreen());        break;
  }
}

// Background BLE "Remote Device" service — one NUS link the website File Manager
// and Remote (screen-mirror) pages both connect to. Toggled here so it stays
// discoverable and remoteable while you keep using the device; the main loop()
// pumps BleFM. Screen mirroring needs the mirror master-gate on, so flip it with
// the service and leave it on if the USB Remote still uses it.
void BleMenuScreen::_toggleRemoteDevice()
{
  if (BleFM.isActive()) {
    if (!ConfirmAction::popup("Disconnect device?")) {
      render();
      return;
    }
    BleFM.end();
    Mirror.setEnabled(UartFM.isActive());
  } else {
    Mirror.setEnabled(true);
    BleFM.begin();
  }
  _items[BLE_REMOTE_IDX].sublabel = BleFM.isActive() ? "On" : "Off";
  render();
}

void BleMenuScreen::onBack()
{
  Screen.goBack();
}
