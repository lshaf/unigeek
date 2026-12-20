#include "screens/ble/chameleon/ChameleonSlotsScreen.h"
#include "screens/ble/chameleon/ChameleonMenuScreen.h"
#include "screens/ble/chameleon/ChameleonSlotEditScreen.h"
#include "core/AchievementManager.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "ui/actions/ShowStatusAction.h"
#include "utils/ble/ChameleonClient.h"
#include <string.h>

void ChameleonSlotsScreen::_load() {
  auto& c = ChameleonClient::get();

  c.getActiveSlot(&_activeSlot);

  ChameleonClient::SlotTypes types[8] = {};
  bool hfEn[8] = {}, lfEn[8] = {};
  c.getSlotTypes(types);
  c.getEnabledSlots(hfEn, lfEn);

  for (int i = 0; i < kSlots; i++) {
    bool active = (i == (int)_activeSlot);
    snprintf(_labels[i], sizeof(_labels[i]), "Slot %d%s", i + 1, active ? " [*]" : "");

    const char* hf = ChameleonClient::tagTypeName(types[i].hfType);
    const char* lf = ChameleonClient::tagTypeName(types[i].lfType);
    snprintf(_sublabels[i], sizeof(_sublabels[i]), "HF:%s  LF:%s", hf, lf);

    _items[i].label    = _labels[i];
    _items[i].sublabel = _sublabels[i];
  }
}

void ChameleonSlotsScreen::onInit() {
  render();
  ShowStatusAction::show("Loading...", 0);
  _load();
  setItems(_items);

  int n = Achievement.inc("chameleon_slots_viewed");
  if (n == 1) Achievement.unlock("chameleon_slots_viewed");
}

void ChameleonSlotsScreen::onRestore() {
  // The screen instance is restored from the navigation stack, so onInit()
  // is not called again. Refresh slot state in-place before ScreenManager
  // renders the restored screen, preserving the current selection/scroll.
  _load();
}

void ChameleonSlotsScreen::onItemSelected(uint8_t index) {
  Screen.push(new ChameleonSlotEditScreen(index));
}

void ChameleonSlotsScreen::onBack() {
  Screen.goBack();
}
