#include "screens/utility/webauthn/WebAuthnPasskeyListScreen.h"

#ifdef DEVICE_HAS_WEBAUTHN

#include "core/Device.h"
#include "core/ConfigManager.h"
#include "ui/actions/InputTextAction.h"
#include "ui/actions/ShowStatusAction.h"

#include <string.h>

void WebAuthnPasskeyListScreen::_enumCb(
    const webauthn::CredentialStore::ResidentCredRecord& rec, void* ctx)
{
  auto* self = static_cast<WebAuthnPasskeyListScreen*>(ctx);
  if (self->_count >= kMaxEntries) return;
  uint8_t i = self->_count;
  self->_entries[i] = rec;
  self->_items[i].label    = self->_entries[i].rpId;
  self->_items[i].sublabel = self->_entries[i].userName[0]
                             ? self->_entries[i].userName : nullptr;
  self->_count++;
}

void WebAuthnPasskeyListScreen::_reload(uint8_t selectedIdx)
{
  _count = 0;
  webauthn::CredentialStore::init();
  webauthn::CredentialStore::enumAllResidentCreds(&_enumCb, this);
  uint8_t sel = selectedIdx;
  if (_count > 0 && sel >= _count) sel = _count - 1;
  setItems(_items, _count, sel);
}

void WebAuthnPasskeyListScreen::onInit()
{
  _reload();
}

void WebAuthnPasskeyListScreen::onRender()
{
  if (_count == 0) {
    auto& lcd = Uni.Lcd;
    lcd.fillRect(bodyX(), bodyY(), bodyW(), bodyH(), TFT_BLACK);
    lcd.setTextDatum(MC_DATUM);
    lcd.setTextSize(1);
    lcd.setTextColor(TFT_DARKGREY, TFT_BLACK);
    lcd.drawString("No passkeys",
                   bodyX() + bodyW() / 2, bodyY() + bodyH() / 2);
    return;
  }
  ListScreen::onRender();
}

void WebAuthnPasskeyListScreen::onItemSelected(uint8_t index)
{
  if (index >= _count) return;
  _confirmDelete(index);
}

void WebAuthnPasskeyListScreen::_confirmDelete(uint8_t index)
{
  String typed = InputTextAction::popup("Type \"yes\" to delete");
  if (InputTextAction::wasCancelled() || !typed.equalsIgnoreCase("yes")) {
    render();
    return;
  }

  // Capture credId before reload (which overwrites _entries).
  uint8_t credId[webauthn::CredentialStore::kCredIdSize];
  memcpy(credId, _entries[index].credId, sizeof(credId));

  if (!webauthn::CredentialStore::deleteResidentCredById(credId)) {
    render();
    ShowStatusAction::show("Failed", 1200);
    return;
  }
  _reload(index);
  ShowStatusAction::show("Deleted", 800);
}

#endif  // DEVICE_HAS_WEBAUTHN
