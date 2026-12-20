#include "utils/IdentityFile.h"
#include "core/Device.h"

namespace {
String spacedHex(const uint8_t* data, size_t len) {
  String out;
  out.reserve(len ? len * 3u - 1u : 0u);
  char b[3];
  for (size_t i = 0; i < len; ++i) {
    if (i) out += ' ';
    snprintf(b, sizeof(b), "%02X", data[i]);
    out += b;
  }
  return out;
}
}

namespace IdentityFile {

namespace {
bool readTextFile(const String& path, String& out) {
  if (!Uni.Storage || !Uni.Storage->isAvailable()) return false;
  fs::File f = Uni.Storage->open(path.c_str(), "r");
  if (!f) return false;
  out = "";
  while (f.available()) out += (char)f.read();
  f.close();
  return out.length() > 0;
}
String valueFor(const String& text, const char* key) {
  String prefix = String(key) + ":";
  int start = 0;
  while (start < (int)text.length()) {
    int end = text.indexOf('\n', start); if (end < 0) end = text.length();
    String line = text.substring(start, end); line.trim();
    if (line.startsWith(prefix)) { String v=line.substring(prefix.length()); v.trim(); return v; }
    start = end + 1;
  }
  return "";
}
bool hexBytes(const String& text, uint8_t* out, size_t cap, size_t& len) {
  String h;
  for (size_t i=0;i<text.length();++i) if (isxdigit((unsigned char)text[i])) h += text[i];
  if (!h.length() || (h.length() & 1)) return false;
  len = h.length()/2; if (len > cap) return false;
  for (size_t i=0;i<len;++i) { char b[3]={h[i*2],h[i*2+1],0}; char* e=nullptr; out[i]=(uint8_t)strtoul(b,&e,16); if(!e||*e)return false; }
  return true;
}
}

bool loadNfcUid(const String& path, uint8_t* uid, size_t capacity, size_t& uidLen) {
  uidLen=0; if(!uid||!capacity)return false; String t; if(!readTextFile(path,t))return false;
  if(valueFor(t,"Filetype")!="UniGeek NFC UID" || valueFor(t,"Version")!="1" || valueFor(t,"Protocol")!="ISO14443A") return false;
  if(!hexBytes(valueFor(t,"UID"),uid,capacity,uidLen))return false;
  return uidLen==4 || uidLen==7 || uidLen==10;
}

bool loadLfId(const String& path, LfCodec::DecodedData& out) {
  String t; if(!readTextFile(path,t))return false;
  if(valueFor(t,"Filetype")!="UniGeek RFID ID" || valueFor(t,"Version")!="1")return false;
  String proto=valueFor(t,"Protocol"); LfCodec::Protocol p=LfCodec::Protocol::Unknown;
  for(size_t i=0;i<LfCodec::formatCount();++i){auto f=LfCodec::formatAt(i);if(f&&proto==f->name){p=f->protocol;break;}}
  auto info=LfCodec::format(p); if(!info)return false;
  uint8_t raw[LfCodec::kMaxDataSize]={}; size_t n=0; if(!hexBytes(valueFor(t,"Data"),raw,sizeof(raw),n)||n!=info->dataSize)return false;
  return LfCodec::decode(p,raw,n,out);
}

bool writeTextFile(const String& path, const String& content) {
  fs::File f = Uni.Storage->open(path.c_str(), "w");
  if (!f) return false;
  const size_t expected = content.length();
  const size_t written = f.write(
      reinterpret_cast<const uint8_t*>(content.c_str()), expected);
  f.close();
  return written == expected;
}

bool saveNfcUid(const String& path, const uint8_t* uid, size_t uidLen) {
  if (!uid || !uidLen || !Uni.Storage || !Uni.Storage->isAvailable()) return false;
  String content;
  content.reserve(96 + uidLen * 3u);
  content += "Filetype: UniGeek NFC UID\n";
  content += "Version: 1\n";
  content += "Protocol: ISO14443A\n";
  content += "UID: ";
  content += spacedHex(uid, uidLen);
  content += '\n';
  return writeTextFile(path, content);
}

bool saveLfId(const String& path, LfCodec::Protocol protocol,
              const uint8_t* data, size_t dataLen) {
  if (!data || !dataLen || !Uni.Storage || !Uni.Storage->isAvailable()) return false;
  LfCodec::DecodedData decoded;
  if (!LfCodec::decode(protocol, data, dataLen, decoded)) return false;
  const LfCodec::FormatInfo* info = LfCodec::format(protocol);
  if (!info) return false;

  String content;
  content.reserve(160 + dataLen * 3u);
  content += "Filetype: UniGeek RFID ID\n";
  content += "Version: 1\n";
  content += "Protocol: ";
  content += info->name;
  content += '\n';

  LfCodec::Field fields[4];
  const size_t count = LfCodec::fields(decoded, fields, 4);
  for (size_t i = 0; i < count; ++i) {
    if (strcmp(fields[i].label, "Data") == 0) continue;
    content += fields[i].label;
    content += ": ";
    content += fields[i].value;
    content += '\n';
  }
  content += "Data: ";
  content += spacedHex(data, dataLen);
  content += '\n';
  return writeTextFile(path, content);
}

}
