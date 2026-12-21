//
// LilyGO T-Embed CC1101 navigation — rotary encoder (GPIO 4/5) + push (GPIO 0) + back (GPIO 6)
//

#pragma once

#include "core/INavigation.h"
#include "core/DebouncedButton.h"
#include "pins_arduino.h"

class NavigationImpl : public INavigation
{
public:
  void begin() override;
  void update() override;

private:
  // Quadrature decoder. The T-Embed encoder produces 2 state changes per
  // detent. Invalid transitions (bounce) return 0 and are ignored. A detent
  // is emitted only after STEPS_PER_DETENT consistent steps, so a single
  // contact wobble cannot reverse the direction.
  static constexpr int STEPS_PER_DETENT = 2;
  static constexpr unsigned long ACCUM_DECAY_MS = 200;

  // Shared with the edge ISR. Volatile; touched only inside a critical section.
  volatile uint8_t  _abState = 0;
  volatile int8_t   _accum   = 0;
  volatile uint32_t _lastStepMs = 0;
  portMUX_TYPE      _mux = portMUX_INITIALIZER_UNLOCKED;

  // Asymmetric debounce: a short tap registers, bounce never doubles it.
  DebouncedButton _sel;   // encoder push (GPIO 0)
  DebouncedButton _bk;    // back button  (GPIO 6)

  friend void IRAM_ATTR checkPosition();
};