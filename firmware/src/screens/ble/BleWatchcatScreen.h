#pragma once
#include "screens/ble/BleWatchScreenBase.h"

class BleWatchcatScreen : public BleWatchScreenBase {
public:
  BleWatchcatScreen() : BleWatchScreenBase(Mode::Watchcat) {}
};
