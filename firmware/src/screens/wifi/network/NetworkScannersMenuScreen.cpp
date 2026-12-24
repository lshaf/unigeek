#include "screens/wifi/network/NetworkScannersMenuScreen.h"
#include "core/ScreenManager.h"
#include "screens/wifi/network/IpScannerScreen.h"
#include "screens/wifi/network/PortScannerScreen.h"
#include "screens/wifi/network/SsdpScannerScreen.h"
#include "screens/wifi/network/MdnsScannerScreen.h"
#include "screens/wifi/network/PrinterScannerScreen.h"
#include "screens/wifi/network/CctvSnifferScreen.h"
#include "screens/wifi/network/WebServerScannerScreen.h"
#include "screens/wifi/network/RemoteShellScannerScreen.h"
#include "screens/wifi/network/FileServiceScannerScreen.h"
#include "screens/wifi/network/IoTDeviceScannerScreen.h"

void NetworkScannersMenuScreen::onInit() {
  setItems(_items);
}

void NetworkScannersMenuScreen::onItemSelected(uint8_t index) {
  switch (index) {
    case 0: Screen.push(new IpScannerScreen()); break;
    case 1: Screen.push(new PortScannerScreen()); break;
    case 2: Screen.push(new WebServerScannerScreen()); break;
    case 3: Screen.push(new FileServiceScannerScreen()); break;
    case 4: Screen.push(new RemoteShellScannerScreen()); break;
    case 5: Screen.push(new PrinterScannerScreen()); break;
    case 6: Screen.push(new CctvSnifferScreen()); break;
    case 7: Screen.push(new IoTDeviceScannerScreen()); break;
    case 8: Screen.push(new MdnsScannerScreen()); break;
    case 9: Screen.push(new SsdpScannerScreen()); break;
  }
}

void NetworkScannersMenuScreen::onBack() {
  Screen.goBack();
}
