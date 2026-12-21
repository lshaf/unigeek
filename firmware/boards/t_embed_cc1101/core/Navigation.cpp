//
// LilyGO T-Embed CC1101 navigation implementation
//

#include "core/Navigation.h"
#include "core/LedRing.h"

// Quadrature transition table: index = (old_AB << 2) | new_AB.
// 0 = invalid (bounce), +1 = CW quarter-step, -1 = CCW quarter-step.
static const int8_t kEncTable[16] = {
  /*          new: 00  01  10  11 */
  /* old 00 */  0, -1, +1,  0,
  /* old 01 */ +1,  0,  0, -1,
  /* old 10 */ -1,  0,  0, +1,
  /* old 11 */  0, +1, -1,  0,
};

static NavigationImpl* _nav = nullptr;

void IRAM_ATTR checkPosition() {
  if (!_nav) return;
  uint8_t a = digitalRead(ENCODER_A) ? 1 : 0;
  uint8_t b = digitalRead(ENCODER_B) ? 1 : 0;
  uint8_t newAb = (a << 1) | b;

  portENTER_CRITICAL_ISR(&_nav->_mux);
  uint8_t oldAb = _nav->_abState;
  if (newAb == oldAb) { portEXIT_CRITICAL_ISR(&_nav->_mux); return; }
  int8_t delta = kEncTable[(oldAb << 2) | newAb];
  _nav->_abState = newAb;
  if (delta != 0) {
    _nav->_accum = (int8_t)(_nav->_accum + delta);
    _nav->_lastStepMs = millis();
  }
  portEXIT_CRITICAL_ISR(&_nav->_mux);
}

void NavigationImpl::begin() {
  _sel.begin(ENCODER_BTN, "SELECT");
  _bk.begin(ENCODER_BK,   "BACK");

  pinMode(ENCODER_A, INPUT_PULLUP);
  pinMode(ENCODER_B, INPUT_PULLUP);
  uint8_t a = digitalRead(ENCODER_A) ? 1 : 0;
  uint8_t b = digitalRead(ENCODER_B) ? 1 : 0;
  _abState = (a << 1) | b;
  _accum = 0;
  _lastStepMs = 0;
  _nav = this;

  attachInterrupt(digitalPinToInterrupt(ENCODER_A), checkPosition, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_B), checkPosition, CHANGE);
}

void NavigationImpl::update() {
  unsigned long now = millis();

  // Decay leftover quarter-steps so a half-finished detent cannot be
  // completed by a later wobble.
  portENTER_CRITICAL(&_mux);
  if (_accum != 0 && (now - _lastStepMs) >= ACCUM_DECAY_MS) _accum = 0;
  int8_t acc = _accum;
  if (acc >= STEPS_PER_DETENT)       _accum = 0;
  else if (acc <= -STEPS_PER_DETENT) _accum = 0;
  portEXIT_CRITICAL(&_mux);

  bool bkDown  = _bk.update(now);
  bool selDown = _sel.update(now);

  if (bkDown) {
    updateState(DIR_BACK);
  } else if (selDown) {
    updateState(DIR_PRESS);
  } else if (acc >= STEPS_PER_DETENT) {
    updateState(DIR_UP);
    LedRing::addEncoderDelta(+1);
  } else if (acc <= -STEPS_PER_DETENT) {
    updateState(DIR_DOWN);
    LedRing::addEncoderDelta(-1);
  } else {
    updateState(DIR_NONE);
  }
}