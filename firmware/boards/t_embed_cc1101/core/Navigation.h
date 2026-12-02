//
// LilyGO T-Embed CC1101 navigation — rotary encoder (GPIO 4/5) + push (GPIO 0) + back (GPIO 6)
//

#pragma once

#include "core/INavigation.h"
#include "core/DebouncedButton.h"
#include "pins_arduino.h"
#include <RotaryEncoder.h>

class NavigationImpl : public INavigation
{
public:
  void begin() override;
  void update() override;

private:
  // TWO03 latch reports 2 ext counts per physical detent (latches at states 0
  // and 3), so one click = DETENT_COUNTS. Carrying the remainder instead of
  // resetting means a half-detent dropped to contact bounce is recovered on the
  // next edge rather than costing the whole click ("rotate twice" symptom).
  static constexpr int           DETENT_COUNTS   = 1;

  RotaryEncoder* _encoder     = nullptr;
  int            _lastPos     = 0;
  int            _posDiff     = 0;

  // Asymmetric debounce: a short tap registers, bounce never doubles it.
  DebouncedButton _sel;   // encoder push (GPIO 0)
  DebouncedButton _bk;    // back button  (GPIO 6)
};
