#include "utils/wifi/network/IpScanUtil.h"
#include <WiFi.h>
#include <lwip/raw.h>
#include <lwip/icmp.h>
#include <lwip/inet_chksum.h>
#include <lwip/ip_addr.h>
#include <lwip/etharp.h>
#include <lwip/netif.h>
#include <lwip/priv/tcpip_priv.h>
#include "utils/wifi/network/DnsUtil.h"
#include "utils/wifi/network/MdnsScanUtil.h"

// ── Discovery internals ──────────────────────────────────────────────────────
//
// Hosts are probed in batches: an ICMP echo goes to every address of the
// batch at once, then replies are collected for up to the profile's wait (350 ms
// Fast, 800 ms Aggressive). That
// gives each host far more time to answer than one-at-a-time probing (Wi-Fi
// devices in power save wake up only every 100-300 ms, and the first packet
// waits for ARP) while the whole scan takes no longer.
//
// A host counts as present if it answers the echo OR answers ARP: hosts that
// drop ping (Windows' public-network firewall, many IoT devices) still
// answer ARP, which the echo triggers. Hosts that answered nothing get one
// more attempt. Replies are matched by source address, so a late reply is
// never credited to another host.
//
// lwIP raw / etharp calls run in the tcpip thread through tcpip_api_call().

static constexpr uint16_t PING_ID = 0x1A2B;
static constexpr uint8_t  BATCH   = 8;  // lwIP's ARP table holds 10

struct ProfileParams { uint8_t attempts; uint32_t waitMs; };
static ProfileParams paramsFor(IpScanUtil::Profile profile) {
  return profile == IpScanUtil::Profile::Aggressive ? ProfileParams{3, 800} : ProfileParams{2, 350};
}

static struct raw_pcb*   s_pcb = nullptr;
static uint8_t           s_subnet[3] = {};        // first three octets of the /24
static volatile uint8_t  s_replied[32] = {};      // bit per last octet
static uint8_t           s_mac[256][6] = {};      // host MAC by last octet, captured during the scan
static uint8_t           s_macSet[32]  = {};      // bit per last octet: s_mac is valid

static inline void markReplied(uint8_t octet) { s_replied[octet >> 3] |= (uint8_t)(1u << (octet & 7)); }
static inline bool hasReplied(uint8_t octet)  { return s_replied[octet >> 3] & (1u << (octet & 7)); }

// Consumes only replies to the scanner's echoes; anything else (echo requests
// to this device, other tools' replies) goes on to lwIP.
static uint8_t onPingRecv(void* /*arg*/, struct raw_pcb* /*pcb*/,
                          struct pbuf* p, const ip_addr_t* addr) {
  bool ours = false;
  // pbuf payload starts at the IP header
  if (addr && IP_IS_V4(addr) && p->len >= 20) {
    uint8_t ihl = (((uint8_t*)p->payload)[0] & 0x0F) * 4;
    if (p->len >= ihl + (uint16_t)sizeof(struct icmp_echo_hdr)) {
      auto* iecho = (struct icmp_echo_hdr*)((uint8_t*)p->payload + ihl);
      const ip4_addr_t* src = ip_2_ip4(addr);
      if (ICMPH_TYPE(iecho) == ICMP_ER && ntohs(iecho->id) == PING_ID) {
        ours = true;
        if (ip4_addr1(src) == s_subnet[0] && ip4_addr2(src) == s_subnet[1] &&
            ip4_addr3(src) == s_subnet[2])
          markReplied(ip4_addr4(src));
      }
    }
  }
  if (!ours) return 0;
  pbuf_free(p);
  return 1;
}

struct PcbCall {
  struct tcpip_api_call_data base;
  bool open;
};

static err_t doPcb(struct tcpip_api_call_data* c) {
  auto* call = (PcbCall*)c;
  if (call->open) {
    s_pcb = raw_new(IP_PROTO_ICMP);
    if (!s_pcb) return ERR_MEM;
    raw_recv(s_pcb, onPingRecv, nullptr);
  } else if (s_pcb) {
    raw_remove(s_pcb);
    s_pcb = nullptr;
  }
  return ERR_OK;
}

struct BatchCall {
  struct tcpip_api_call_data base;
  ip_addr_t dests[BATCH];
  uint8_t   n;
  uint16_t  seq;
  bool      present[BATCH];  // ARP answer seen (for doArp)
  uint8_t   mac[BATCH][6];   // host MAC from the ARP cache (for doArp)
  bool      hasMac[BATCH];
};

static err_t doSend(struct tcpip_api_call_data* c) {
  auto* call = (BatchCall*)c;
  if (!s_pcb) return ERR_CONN;
  for (uint8_t i = 0; i < call->n; ++i) {
    struct pbuf* p = pbuf_alloc(PBUF_IP, sizeof(struct icmp_echo_hdr), PBUF_RAM);
    if (!p) return ERR_MEM;
    auto* iecho = (struct icmp_echo_hdr*)p->payload;
    memset(iecho, 0, sizeof(*iecho));
    ICMPH_TYPE_SET(iecho, ICMP_ECHO);
    ICMPH_CODE_SET(iecho, 0);
    iecho->id     = htons(PING_ID);
    iecho->seqno  = htons((uint16_t)(call->seq + i));
    iecho->chksum = inet_chksum(iecho, sizeof(struct icmp_echo_hdr));
    raw_sendto(s_pcb, p, &call->dests[i]);  // also starts ARP for the address
    pbuf_free(p);
  }
  return ERR_OK;
}

static err_t doArp(struct tcpip_api_call_data* c) {
  auto* call = (BatchCall*)c;
  struct netif* nif = netif_default;
  for (uint8_t i = 0; i < call->n; ++i) {
    call->present[i] = false;
    call->hasMac[i]  = false;
    if (!nif) continue;
    struct eth_addr*  eth = nullptr;
    const ip4_addr_t* ip  = nullptr;
    call->present[i] = etharp_find_addr(nif, ip_2_ip4(&call->dests[i]), &eth, &ip) >= 0;
    // Grab the MAC now, while the entry is fresh: the ARP table is tiny, so by
    // the end of a full scan most entries are evicted (only the gateway stays).
    if (call->present[i] && eth) {
      memcpy(call->mac[i], eth->addr, 6);
      call->hasMac[i] = true;
    }
  }
  return ERR_OK;
}

// Look up a host's L2 address in the ARP cache (populated during the scan, since
// a reachable host must have answered ARP). Runs in the tcpip thread.
struct MacCall {
  struct tcpip_api_call_data base;
  ip4_addr_t ip;
  uint8_t    mac[6];
  bool       found;
};
static err_t doMac(struct tcpip_api_call_data* c) {
  auto* call = (MacCall*)c;
  call->found = false;
  struct netif* nif = netif_default;
  if (!nif) return ERR_OK;
  struct eth_addr*  eth = nullptr;
  const ip4_addr_t* ipr = nullptr;
  if (etharp_find_addr(nif, &call->ip, &eth, &ipr) >= 0 && eth) {
    memcpy(call->mac, eth->addr, 6);
    call->found = true;
  }
  return ERR_OK;
}
static bool lookupMac(const char* ipStr, uint8_t out[6]) {
  IPAddress ip;
  if (!ipStr || !ip.fromString(ipStr)) return false;
  MacCall call{};
  IP4_ADDR(&call.ip, ip[0], ip[1], ip[2], ip[3]);
  tcpip_api_call(doMac, &call.base);
  if (call.found) memcpy(out, call.mac, 6);
  return call.found;
}

static bool openProbe(const IPAddress& local) {
  s_subnet[0] = local[0];
  s_subnet[1] = local[1];
  s_subnet[2] = local[2];
  memset((void*)s_replied, 0, sizeof(s_replied));
  memset(s_macSet, 0, sizeof(s_macSet));
  PcbCall call{};
  call.open = true;
  return tcpip_api_call(doPcb, &call.base) == ERR_OK && s_pcb;
}

static void closeProbe() {
  PcbCall call{};
  call.open = false;
  tcpip_api_call(doPcb, &call.base);
}

// Probes `octets` (n <= BATCH) on the subnet; sets found[i] for each host that
// answered the echo or ARP. Returns early once every host of the batch replied.
static void probeBatch(const uint8_t* octets, uint8_t n, bool* found, uint16_t seq,
                       uint32_t waitMs) {
  BatchCall call{};
  call.n = n;
  call.seq = seq;
  for (uint8_t i = 0; i < n; ++i)
    IP_ADDR4(&call.dests[i], s_subnet[0], s_subnet[1], s_subnet[2], octets[i]);
  tcpip_api_call(doSend, &call.base);

  const uint32_t start = millis();
  while (millis() - start < waitMs) {
    bool all = true;
    for (uint8_t i = 0; i < n; ++i) if (!hasReplied(octets[i])) { all = false; break; }
    if (all) break;
    delay(10);
  }

  tcpip_api_call(doArp, &call.base);
  for (uint8_t i = 0; i < n; ++i) {
    found[i] = hasReplied(octets[i]) || call.present[i];
    if (call.hasMac[i]) {
      memcpy(s_mac[octets[i]], call.mac[i], 6);
      s_macSet[octets[i] >> 3] |= (uint8_t)(1u << (octets[i] & 7));
    }
  }
}

// ── IpScanUtil public methods ────────────────────────────────────────────────

bool IpScanUtil::resolveName(const char* ip, char* out, size_t outLen) {
  if (!ip || !out || outLen == 0) return false;
  out[0] = '\0';

  DnsUtil::resolveHostname(ip, out, outLen);
  return out[0] != '\0';
}

bool IpScanUtil::scanTarget(const char* targetIp, Host& out, bool resolveHostnames,
                            Profile profile) {
  memset(&out, 0, sizeof(out));
  IPAddress target;
  if (!targetIp || !target.fromString(targetIp)) return false;
  if (!openProbe(target)) return false;

  const ProfileParams params = paramsFor(profile);
  const uint8_t octet = target[3];
  bool found = false;
  for (uint8_t attempt = 0; attempt < params.attempts && !found; ++attempt)
    probeBatch(&octet, 1, &found, (uint16_t)(attempt + 1), params.waitMs);
  closeProbe();
  if (!found) return false;

  strncpy(out.ip, targetIp, sizeof(out.ip) - 1);
  out.ip[sizeof(out.ip) - 1] = '\0';
  out.hasMac = lookupMac(out.ip, out.mac);
  if (resolveHostnames) resolveName(targetIp, out.hostname, sizeof(out.hostname));
  return true;
}

uint8_t IpScanUtil::scan(uint8_t startOctet, uint8_t endOctet,
                         Host* out, uint8_t maxHosts,
                         bool resolveHostnames,
                         void (*progressCb)(uint8_t),
                         bool (*cancelCb)(),
                         Profile profile) {
  if (!out || maxHosts == 0 || startOctet > endOctet) return 0;

  IPAddress localIP = WiFi.localIP();
  if (localIP == IPAddress(0, 0, 0, 0)) return 0;
  if (!openProbe(localIP)) return 0;

  // Present hosts, by last octet.
  static uint8_t present[32];
  memset(present, 0, sizeof(present));
  auto isPresent = [](uint8_t o) { return present[o >> 3] & (1u << (o & 7)); };

  // Every attempt walks the range in batches; later attempts only retry the
  // addresses that answered nothing. Progress covers all attempts (and, when
  // Aggressive, leaves the last 10 % to the mDNS queries).
  const ProfileParams params = paramsFor(profile);
  const bool aggressive = profile == Profile::Aggressive;
  const int total = endOctet - startOctet + 1;
  int done = 0;
  const int work = total * params.attempts * (aggressive ? 10 : 9) / 9;
  bool cancelled = false;
  uint16_t seq = 1;

  for (uint8_t attempt = 0; attempt < params.attempts && !cancelled; ++attempt) {
    uint8_t batch[BATCH];
    uint8_t n = 0;
    for (int i = startOctet; i <= endOctet + 1; ++i) {
      const bool flush = (i > endOctet) || n == BATCH;
      if (flush && n > 0) {
        if (cancelCb && cancelCb()) { cancelled = true; break; }
        bool found[BATCH] = {};
        probeBatch(batch, n, found, seq, params.waitMs);
        seq += n;
        for (uint8_t k = 0; k < n; ++k)
          if (found[k]) present[batch[k] >> 3] |= (uint8_t)(1u << (batch[k] & 7));
        n = 0;
      }
      if (i > endOctet) break;
      ++done;
      if (progressCb && (done & 7) == 0) progressCb((uint8_t)(done * 100 / work));
      if (i == (int)localIP[3]) continue;                 // skip self
      if (attempt > 0 && isPresent((uint8_t)i)) continue; // already found
      batch[n++] = (uint8_t)i;
    }
  }
  closeProbe();

  // Aggressive: ask over mDNS for device types that sleep deeply. A sleeping
  // iPhone or Mac is answered for by its Bonjour sleep proxy, whose reply
  // carries the device's own address; Cast devices answer for themselves.
  if (aggressive && !cancelled) {
    static const char* kTypes[] = {"_companion-link._tcp.local", "_googlecast._tcp.local",
                                   "_device-info._tcp.local"};
    static MdnsScanUtil::Service services[MdnsScanUtil::MAX_RESULTS];
    for (uint8_t t = 0; t < sizeof(kTypes) / sizeof(kTypes[0]); ++t) {
      if (cancelCb && cancelCb()) break;
      if (progressCb) progressCb((uint8_t)(90 + t * 3));
      const uint8_t n = MdnsScanUtil::discover(kTypes[t], services, MdnsScanUtil::MAX_RESULTS);
      for (uint8_t k = 0; k < n; ++k) {
        IPAddress ip;
        if (!ip.fromString(services[k].ip)) continue;
        if (ip[0] != localIP[0] || ip[1] != localIP[1] || ip[2] != localIP[2]) continue;
        const uint8_t o = ip[3];
        if (o < startOctet || o > endOctet || o == localIP[3]) continue;
        present[o >> 3] |= (uint8_t)(1u << (o & 7));
      }
    }
  }

  char baseIp[16];
  snprintf(baseIp, sizeof(baseIp), "%d.%d.%d.", localIP[0], localIP[1], localIP[2]);
  uint8_t foundCount = 0;
  for (int i = startOctet; i <= endOctet && foundCount < maxHosts; ++i) {
    if (!isPresent((uint8_t)i)) continue;
    snprintf(out[foundCount].ip, sizeof(out[foundCount].ip), "%s%d", baseIp, i);
    out[foundCount].hostname[0] = '\0';
    // MAC captured during the scan (fresh per batch), not re-read here where the
    // ARP entry may already be gone.
    const uint8_t o = (uint8_t)i;
    if (s_macSet[o >> 3] & (1u << (o & 7))) {
      memcpy(out[foundCount].mac, s_mac[o], 6);
      out[foundCount].hasMac = true;
    } else {
      memset(out[foundCount].mac, 0, 6);
      out[foundCount].hasMac = false;
    }
    if (resolveHostnames) resolveName(out[foundCount].ip, out[foundCount].hostname,
                                      sizeof(out[foundCount].hostname));
    ++foundCount;
  }

  if (progressCb) progressCb(100);
  return foundCount;
}
