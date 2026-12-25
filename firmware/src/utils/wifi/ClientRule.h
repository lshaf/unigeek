#pragma once
// Single rule for "this station is an associated client of this AP".
// Shared by every client-listing tool so their counts are comparable.
//
// A frame proves association only when it is:
//   - uplink DATA (station -> AP): toDS=1, fromDS=0, addr1 = BSSID, addr2 = station; or
//   - a successful (re)association response (AP -> station): subtype 1/3,
//     status code 0 at payload[26..27], addr2 = BSSID, addr1 = station.
// Probe, auth and association *requests* and downlink DATA (AP -> station) only
// show that a device exists or that the AP is sending to it. They do not prove
// association, so they are not counted here.

#include <cstdint>
#include <cstring>

namespace ClientRule {

inline bool isGroupAddr(const uint8_t* m) { return (m[0] & 0x01) != 0; }

// f: 802.11 MAC frame (payload start). len: captured length including FCS.
// On success, *station points at the station MAC inside f.
inline bool associatedStation(const uint8_t* f, uint16_t len,
                              const uint8_t bssid[6], const uint8_t** station)
{
  if (len < 24) return false;
  const uint8_t ftype = (f[0] >> 2) & 0x03;
  const uint8_t sub   = (f[0] >> 4) & 0x0F;
  const bool toDs   = (f[1] & 0x01) != 0;
  const bool fromDs = (f[1] & 0x02) != 0;

  if (ftype == 2) {                                   // DATA
    if (!toDs || fromDs) return false;                // uplink only
    if (memcmp(f + 4, bssid, 6) != 0) return false;   // addr1 = BSSID
    const uint8_t* sta = f + 10;                      // addr2 = station
    if (isGroupAddr(sta) || memcmp(sta, bssid, 6) == 0) return false;
    *station = sta;
    return true;
  }

  if (ftype == 0 && (sub == 1 || sub == 3) && len >= 28) {  // (re)assoc response
    if (memcmp(f + 10, bssid, 6) != 0) return false;        // addr2 = AP
    const uint16_t status = (uint16_t)f[26] | ((uint16_t)f[27] << 8);
    if (status != 0) return false;
    const uint8_t* sta = f + 4;                             // addr1 = station
    if (isGroupAddr(sta)) return false;
    *station = sta;
    return true;
  }

  return false;
}

}  // namespace ClientRule
