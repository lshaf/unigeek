#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>
#include "utils/rfid/LfCodec.h"

namespace IdentityFile {

bool loadNfcUid(const String& path, uint8_t* uid, size_t capacity, size_t& uidLen);
bool loadLfId(const String& path, LfCodec::DecodedData& out);

bool saveNfcUid(const String& path, const uint8_t* uid, size_t uidLen);
bool saveLfId(const String& path, LfCodec::Protocol protocol,
              const uint8_t* data, size_t dataLen);

}
