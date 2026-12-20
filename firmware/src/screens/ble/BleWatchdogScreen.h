#pragma once
#include "screens/ble/BleWatchScreenBase.h"

class BleWatchdogScreen : public BleWatchScreenBase {
public:
  BleWatchdogScreen() : BleWatchScreenBase(Mode::Watchdog) {}
};
