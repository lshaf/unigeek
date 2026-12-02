//
// DebouncedButton edge ISR (see DebouncedButton.h).
//

#include "core/DebouncedButton.h"
#include "hal/gpio_ll.h"

void IRAM_ATTR DebouncedButton::_isr(void* arg) {
  auto* self = static_cast<DebouncedButton*>(arg);
  uint32_t t   = (uint32_t)micros();
  bool     low = gpio_ll_get_level(&GPIO, (gpio_num_t)self->_pin) == 0;

  portENTER_CRITICAL_ISR(&self->_mux);
  if (low && !self->_isLow) {
    self->_isLow  = true;
    self->_fallUs = t;
  } else if (!low && self->_isLow) {
    self->_isLow = false;
    // Only a LOW pulse long enough to be a finger counts as a tap; bounce
    // and grazing-touch glitches are far shorter.
    if (t - self->_fallUs >= (uint32_t)NAV_BTN_PRESS_MS * 1000UL) self->_tapLatched = true;
  }
#ifdef NAV_TIMING_LOG
  uint8_t n = self->_edgeCount;
  if (n < kMaxEdges) {
    self->_edgeUs[n]  = t;
    self->_edgeLvl[n] = low ? 0 : 1;
    self->_edgeCount  = n + 1;
  } else {
    self->_overflow = true;
  }
#endif
  portEXIT_CRITICAL_ISR(&self->_mux);
}
