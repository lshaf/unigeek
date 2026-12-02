#include "screens/ble/chameleon/ChameleonMfuScreen.h"
#include <new>
#include "ui/ble/chameleon/ChameleonMfuAuthUtils.h"
#include "screens/ble/chameleon/ChameleonMfuPagesScreen.h"
#include "screens/utility/nfc/NfcMemoryViewScreen.h"
#include "screens/ble/chameleon/ChameleonMfuWriteScreen.h"
#include "core/Device.h"
#include "core/ScreenManager.h"
#include "ui/actions/InputSelectAction.h"
#include "ui/actions/InputTextAction.h"
#include "ui/actions/ShowStatusAction.h"
#include "ui/components/TagPrompt.h"
#include "ui/views/ProgressView.h"
#include "utils/IdentityFile.h"
#include "utils/nfc/NdefParser.h"

namespace {
void _mfuProgress(uint16_t pagesDone, uint16_t totalPages) {
  char msg[32];
  snprintf(msg, sizeof(msg), "Reading pages (%u/%u)...",
           (unsigned)pagesDone, (unsigned)totalPages);
  const int pct = totalPages
                    ? (int)((uint32_t)pagesDone * 100u / totalPages)
                    : 0;
  ProgressView::progress(msg, pct);
}

static bool waitForMfuTag(ChameleonClient& c, ChameleonClient::MfuTagInfo& info,
                          bool& tagPresent, uint32_t timeoutMs = 5000) {
  tagPresent = false;
  const uint32_t start = millis();
  while (millis() - start < timeoutMs) {
    Uni.update();
    if (Uni.Nav->wasPressed() && Uni.Nav->readDirection() == INavigation::DIR_BACK)
      return false;
    uint8_t uid[7]={}, uidLen=0, atqa[2]={}, sak=0;
    if (c.scan14A(uid,&uidLen,atqa,&sak)) {
      tagPresent = true;
      if (sak != 0x00) return false;
      return c.mfuDetect(&info);
    }
    delay(50);
  }
  return false;
}
} // namespace

void ChameleonMfuScreen::_freeDump() {
  if (_dump) {
    free(_dump);
    _dump = nullptr;
  }
  _dumpLen = 0;
}

void ChameleonMfuScreen::_drawIdle() {
  _needsDraw = false;
  render();
  auto& lcd = Uni.Lcd;
  int bx = bodyX(), by = bodyY(), bw = bodyW(), bh = bodyH();

  Sprite sp(&lcd);
  sp.createSprite(bw, bh);
  sp.fillSprite(TFT_BLACK);
  sp.setTextDatum(MC_DATUM);
  sp.setTextColor(TFT_YELLOW, TFT_BLACK);
  TagPrompt::show("Waiting for tag...", bodyX(), bodyY(), bodyW(), bodyH(), title());
  sp.pushSprite(bx, by);
  sp.deleteSprite();
}

void ChameleonMfuScreen::_buildResult() {
  _rowCount = 0;

  auto addRow = [&](const String& label, const String& value) {
    if (_rowCount >= kMaxRows) return false;
    _rowLabels[_rowCount] = label;
    _rowValues[_rowCount] = value;
    _rows[_rowCount] = {_rowLabels[_rowCount].c_str(),
                        _rowValues[_rowCount].c_str()};
    ++_rowCount;
    return true;
  };

  auto addWrappedRow = [&](const String& label, const String& value) {
    if (value.length() == 0) {
      addRow(label, "");
      return;
    }

    String normalized = value;
    normalized.replace("\r\n", "\n");
    normalized.replace("\r", "\n");

    int pos = 0;
    bool first = true;
    while (pos <= (int)normalized.length()) {
      int nl = normalized.indexOf('\n', pos);
      if (nl < 0) nl = normalized.length();

      String line = normalized.substring(pos, nl);
      if (line.length() == 0) {
        addRow(first ? label : "", "");
        first = false;
      } else {
        // Keep individual rows short enough for ScrollListView while
        // preserving explicit line boundaries.
        static constexpr int kChunk = 28;
        int off = 0;
        while (off < (int)line.length()) {
          int end = min(off + kChunk, (int)line.length());
          addRow(first ? label : "", line.substring(off, end));
          first = false;
          off = end;
        }
      }

      if (nl >= (int)normalized.length()) break;
      pos = nl + 1;
    }
  };

  char uid[24] = {};
  for (uint8_t i = 0; i < _info.uidLen; ++i) {
    char b[4];
    snprintf(b, sizeof(b), "%02X%s", _info.uid[i],
             (i + 1 < _info.uidLen) ? ":" : "");
    strcat(uid, b);
  }

  addRow("Type", ChameleonClient::mfuTagTypeName(_info.type));
  addRow("UID", uid);
  addRow("Pages", String(_info.pages));
  addRow("Dump", String(_dumpLen) + " bytes");

  const uint16_t cfg = ChameleonMfuAuthUtils::config0(_info.type);
  if (cfg != 0xFFFF && (size_t)(cfg + 1) * 4u + 3u < _dumpLen) {
    const uint8_t auth0 = _dump[(size_t)cfg * 4u + 3u];
    const uint8_t access = _dump[(size_t)(cfg + 1) * 4u];
    if (auth0 == 0xFF || auth0 >= _info.pages) {
      addRow("Protection", "None");
    } else {
      addRow("Protection", (access & 0x80) ? "Read & Write" : "Write Only");
      addRow("From Page", String(auth0));
    }
  }

  bool locked = false;
  if (_dumpLen >= 12) locked = (_dump[10] != 0 || _dump[11] != 0);
  const uint16_t dyn = ChameleonMfuAuthUtils::dynamicLockPage(_info.type);
  if (dyn != 0xFFFF && (size_t)dyn * 4u + 2u < _dumpLen) {
    locked = locked || _dump[(size_t)dyn * 4u] ||
             _dump[(size_t)dyn * 4u + 1u] || _dump[(size_t)dyn * 4u + 2u];
  }
  addRow("Lock Status", locked ? "Locked pages" : "Unlocked");

  const uint8_t* ndef = nullptr;
  size_t ndefLen = 0;
  NdefParser::Result parsed;

  if (NdefParser::extractType2Ndef(_dump, _dumpLen, &ndef, &ndefLen) &&
      NdefParser::parse(ndef, ndefLen, parsed)) {
    switch (parsed.kind) {
      case NdefParser::RECORD_TEXT:
        addRow("NDEF", "Text");
        if (parsed.language.length()) addRow("Language", parsed.language);
        if (parsed.text.length()) addWrappedRow("Text", parsed.text);
        break;

      case NdefParser::RECORD_URL:
        addRow("NDEF", "URL");
        addRow("URL", parsed.uri);
        break;

      case NdefParser::RECORD_PHONE:
        addRow("NDEF", "Phone");
        addRow("Phone", parsed.phone);
        break;

      case NdefParser::RECORD_EMAIL:
        addRow("NDEF", "Email");
        addRow("Email", parsed.email);
        break;

      case NdefParser::RECORD_VCARD:
        addRow("NDEF", "vCard");
        if (parsed.contact.length()) addRow("Contact", parsed.contact);
        if (parsed.company.length()) addRow("Company", parsed.company);
        if (parsed.address.length()) addRow("Address", parsed.address);
        if (parsed.phone.length()) addRow("Phone", parsed.phone);
        if (parsed.email.length()) addRow("Email", parsed.email);
        if (parsed.website.length()) addRow("Website", parsed.website);
        break;

      default:
        addRow("NDEF", "Unsupported");
        break;
    }
  } else {
    addRow("NDEF", "Not found");
  }

  addRow("[Press]", "Actions");

  _scrollView.setRows(_rows, _rowCount);
}

void ChameleonMfuScreen::_read() {
  _busy = true;
  _freeDump();

  auto& lcd = Uni.Lcd;
  int bx = bodyX(), by = bodyY(), bw = bodyW(), bh = bodyH();
  lcd.fillRect(bx, by, bw, bh, TFT_BLACK);
  lcd.setTextDatum(MC_DATUM);
  lcd.setTextColor(TFT_YELLOW, TFT_BLACK);
  TagPrompt::show("Waiting for tag...", bx, by, bw, bh, title());

  auto& c = ChameleonClient::get();
  c.setMode(1);

  bool tagPresent = false;
  if (!waitForMfuTag(c, _info, tagPresent)) {
    c.setMode(0);
    _busy = false;
    _state = STATE_IDLE;
    _needsDraw = true;
    render();
    ShowStatusAction::show(tagPresent ? "Tag not supported" : "Tag not detected", 1200);
    Screen.goBack();
    return;
  }

  if (_expectedUidLen && (_info.uidLen != _expectedUidLen ||
      memcmp(_info.uid, _expectedUid, _expectedUidLen) != 0 || _info.sak != 0x00)) {
    c.setMode(0);
    _busy = false;
    ShowStatusAction::show("Different tag detected", 1500);
    Screen.goBack();
    return;
  }

  const uint32_t total = (uint32_t)_info.pages * 4u;
  _dump = (uint8_t*)malloc(total);
  if (!_dump) {
    c.setMode(0);
    _busy = false;
    _state = STATE_IDLE;
    _needsDraw = true;
    render();
    ShowStatusAction::show("Out of memory", 1200);
    render();
    return;
  }

  uint8_t pwd[4] = {}; bool usePwd = false;
  if (!ChameleonMfuAuthUtils::prepare(c, _info, true, pwd, usePwd)) {
    free(_dump); _dump = nullptr; _dumpLen = 0;
    c.setMode(0);
    _busy = false; _state = STATE_IDLE; _needsDraw = true;
    render();
    return;
  }

  render();
  ProgressView::init();
  char progressMsg[32];
  snprintf(progressMsg, sizeof(progressMsg), "Reading pages (0/%u)...",
           (unsigned)_info.pages);
  ProgressView::progress(progressMsg, 0);

  uint16_t got = 0;
  bool ok = c.mfuReadDump(_info, _dump, (uint16_t)total, &got, _mfuProgress,
                          usePwd ? pwd : nullptr);
  ProgressView::finish();
  c.setMode(0);

  _busy = false;
  if (!ok) {
    _freeDump();
    _state = STATE_IDLE;
    _needsDraw = true;
    render();
    ShowStatusAction::show("Failed", 1200);
    render();
    return;
  }

  _dumpLen = got;
  _state = STATE_RESULT;
  _buildResult();
  _needsDraw = true;
  render();
}

void ChameleonMfuScreen::_save() {
  if (!_dump || !_dumpLen || !Uni.Storage) return;

  // Keep the save-name convention consistent with the other NFC dump
  // workflows: suggest the UID as the editable basename. The .bin extension
  // is deliberately not shown in the editor; it is appended only on save.
  String safeType = String(ChameleonClient::mfuTagTypeName(_info.type));
  safeType.replace(" / ", "-");
  safeType.replace(" ", "-");
  String suggested = safeType + "_";
  char h[3];
  for (uint8_t i = 0; i < _info.uidLen; ++i) {
    snprintf(h, sizeof(h), "%02X", _info.uid[i]);
    suggested += h;
  }

  String name = InputTextAction::popup("Save Dump", suggested);
  if (InputTextAction::wasCancelled() || name.length() == 0) { render(); return; }

  // Treat the edited value as a basename. Do not expose the extension in the
  // editor; add it only when constructing the actual filename.
  if (name.endsWith(".bin")) name.remove(name.length() - 4);
  String filename = name + ".bin";

  Uni.Storage->makeDir("/unigeek");
  Uni.Storage->makeDir("/unigeek/nfc");
  Uni.Storage->makeDir("/unigeek/nfc/dumps");

  String path = String("/unigeek/nfc/dumps/") + filename;
  fs::File f = Uni.Storage->open(path.c_str(), "w");
  bool ok = false;
  if (f) {
    ok = f.write(_dump, _dumpLen) == _dumpLen;
    f.close();
  }

  render();
  if (ok) {
    String msg = String("Saved: ") + filename;
    ShowStatusAction::show(msg.c_str(), 1600);
    render();
    return;
  } else {
    ShowStatusAction::show("Failed", 1200);
  }
  render();
}

void ChameleonMfuScreen::_saveUid() {
  if (!_info.uidLen || !Uni.Storage || !Uni.Storage->isAvailable()) {
    ShowStatusAction::show("Storage unavailable", 1200); render(); return;
  }
  String safeType = String(ChameleonClient::mfuTagTypeName(_info.type));
  safeType.replace(" / ", "-");
  safeType.replace(" ", "-");
  String suggested = safeType + "_";
  char h[3];
  for (uint8_t i = 0; i < _info.uidLen; ++i) { snprintf(h, sizeof(h), "%02X", _info.uid[i]); suggested += h; }
  String name = InputTextAction::popup("Save UID", suggested);
  if (InputTextAction::wasCancelled() || name.length() == 0) { render(); return; }
  if (name.endsWith(".uid")) name.remove(name.length() - 4);
  const String filename = name + ".uid";
  Uni.Storage->makeDir("/unigeek"); Uni.Storage->makeDir("/unigeek/nfc");
  Uni.Storage->makeDir("/unigeek/nfc/uids");
  const bool ok = IdentityFile::saveNfcUid(String("/unigeek/nfc/uids/") + filename,
                                            _info.uid, _info.uidLen);
  render();
  ShowStatusAction::show(ok ? (String("Saved: ") + filename).c_str() : "Failed", 1600);
  render();
}

void ChameleonMfuScreen::_resultActions() {
  static const InputSelectAction::Option opts[] = {
    {"Read Memory",          "view"},
    {"Save UID",           "uid"},
    {"Save Dump",          "save"},
    {"Write to Tag",       "write"},
  };

  const char* r = InputSelectAction::popup("Dump Actions", opts, 4, nullptr);
  if (!r) { render(); return; }

  if (strcmp(r, "view") == 0) {
    const uint16_t pages = _dumpLen / 4u;
    uint8_t* valid = new(std::nothrow) uint8_t[pages];
    if (!valid) { ShowStatusAction::show("Out of memory", 1200); render(); return; }
    memset(valid, 1, pages);
    if (_info.type == ChameleonClient::MFU_ULTRALIGHT_C)
      for (uint16_t page = 44; page < pages; ++page) valid[page] = 0;
    Screen.push(new NfcMemoryViewScreen(NfcMemoryViewScreen::TYPE2,
                                        ChameleonClient::mfuTagTypeName(_info.type),
                                        _info.uid, _info.uidLen, _dump, _dumpLen, valid));
    delete[] valid;
    return;
  }

  if (strcmp(r, "uid") == 0) {
    _saveUid();
    return;
  }

  if (strcmp(r, "save") == 0) {
    _save();
    return;
  }

  if (_info.type != ChameleonClient::MFU_NTAG215 || _info.pages != 135 ||
      !_dump || _dumpLen != 540) {
    render();
    ShowStatusAction::show("Write supports NTAG215", 1600);
    render();
    return;
  }

  Screen.push(new ChameleonMfuWriteScreen(_dump, _dumpLen, _info));
}

void ChameleonMfuScreen::onInit() {
  _state = STATE_IDLE;
  _needsDraw = true;
  _read();
}

void ChameleonMfuScreen::onUpdate() {
  if (_busy) return;

  if (Uni.Nav->wasPressed()) {
    auto dir = Uni.Nav->readDirection();
    if (dir == INavigation::DIR_BACK) {
      _freeDump();
      Screen.goBack();
      return;
    }
    if (dir == INavigation::DIR_PRESS) {
      if (_state == STATE_RESULT) _resultActions();
      else _read();
      return;
    }
    if (_state == STATE_RESULT) _scrollView.onNav(dir);
  }
}

void ChameleonMfuScreen::onRender() {
  if (_state == STATE_RESULT) {
    _scrollView.render(bodyX(), bodyY(), bodyW(), bodyH());
    return;
  }
  if (_needsDraw) _drawIdle();
}
