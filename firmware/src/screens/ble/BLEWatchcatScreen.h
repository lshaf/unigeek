#pragma once
#include "screens/ble/BLEWatchScreenBase.h"

class BLEWatchcatScreen : public BLEWatchScreenBase {
public:
  BLEWatchcatScreen() : BLEWatchScreenBase(Mode::Watchcat) {}
};
