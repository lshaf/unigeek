#pragma once
#include "screens/ble/BLEWatchScreenBase.h"

class BLEWatchdogScreen : public BLEWatchScreenBase {
public:
  BLEWatchdogScreen() : BLEWatchScreenBase(Mode::Watchdog) {}
};
