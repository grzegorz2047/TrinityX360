// SPDX-License-Identifier: MIT
// Fix 310 (tools/source-1.0.2/fixes/310-lan-moved-ports.patch):
// System Link over a local network when the PS5 moved a privileged UDP port (< 1024) up by 10000
// (issue #127; upstream BrinooTk/PS5X360#145 by kaden762).
//
// Checked:
//  (a) IsLocalNetwork: RFC1918 (10/8, 172.16/12, 192.168/16), link-local (169.254/16), loopback
//      (127/8), limited broadcast (255.255.255.255); rejects boundary neighbours, CGNAT (100.64/10),
//      multicast (224/4), 0.0.0.0 and internet addresses;
//  (b) RecordMovedPort: accepts only deterministic +10000 moves; an ephemeral fallback (port 0)
//      never enters or overwrites an existing deterministic move;
//  (c) PS5 <-> PS5 System Link simulation (Blur scenario): unmoved discovery port (3074) untouched;
//      first join send probes 11000 + 1000, PS5 A receives on 11000 -> shown as 1000 -> learns
//      kMoved -> replies directly to 11000 -> PS5 B learns kMoved -> single-packet steady state;
//      control without translation delivers 0 packets;
//  (d) Mixed LAN (PS5 -> PC Xenia / real Xbox 360 listening on native 1000): initial probe reaches
//      PC on 1000 -> PC replies from 1000 -> PS5 learns kNative -> subsequent sends go directly to
//      1000 only; peer switching between native and moved updates cleanly;
//  (e) Broadcast (both 11000 and 1000, never pollutes peer table), loopback (11000 only), internet
//      peers (untouched both ways), empty map fast-path, LRU cap (>64 peers), concurrency, FormatIpv4;
//  (f) Assembled tree (.deps/xenia-canary/src/xenia/kernel/xsocket.cc): include before fix 266's
//      XELOGE define, UDP-only Bind recording, SendTo & PollWSASendTo in-place mutation + dual-send
//      + errno preservation, RecvFrom & PollWSARecvFrom length/type/proto guards + errno preservation.
// A tree without fix 310 (assemble.py --skip-fix 310) has no lan_port_map.hpp: nothing to check,
// unless SOURCES.json lists fix 310 as applied.
#undef NDEBUG
#if !__has_include("xbox360ps5/lan_port_map.hpp")
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main() {
  std::ifstream in("SOURCES.json", std::ios::binary);
  std::stringstream s;
  s << in.rdbuf();
  if (s.str().find("\"patch\": \"tools/source-1.0.2/fixes/310-lan-moved-ports.patch\"") !=
      std::string::npos) {
    std::printf(
        "FAIL: SOURCES.json lists fix 310 as applied, but the tree has no "
        "xbox360ps5/lan_port_map.hpp\n");
    return 1;
  }
  std::printf("check-lan-port-map: skipped (fix 310 not in tree)\n");
  return 0;
}
#else
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xbox360ps5/lan_port_map.hpp"

namespace {
namespace lpm = xbox360ps5::lan_port_map;

int failures = 0;

void Expect(bool good, const std::string& what) {
  if (!good) {
    std::printf("FAIL: %s\n", what.c_str());
    ++failures;
  }
}

constexpr uint32_t Ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
  return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(c) << 8) | uint32_t(d);
}

std::string Read(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  Expect(bool(in), "open " + path);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

bool Has(const std::string& text, const std::string& needle) {
  return text.find(needle) != std::string::npos;
}

bool InOrder(const std::string& text, std::initializer_list<const char*> needles) {
  size_t at = 0;
  for (const char* n : needles) {
    const size_t next = text.find(n, at);
    if (next == std::string::npos) return false;
    at = next + std::strlen(n);
  }
  return true;
}

std::string Between(const std::string& text, const std::string& start, const std::string& end) {
  const size_t a = text.find(start);
  if (a == std::string::npos) return {};
  const size_t b = text.find(end, a + start.size());
  return b == std::string::npos ? std::string{} : text.substr(a, b - a + end.size());
}

void CheckIsLocalNetwork() {
  // Positives: RFC1918, link-local, loopback, limited broadcast.
  Expect(lpm::IsLocalNetwork(Ipv4(10, 0, 0, 1)), "10.0.0.1 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(10, 255, 255, 254)), "10.255.255.254 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(172, 16, 0, 1)), "172.16.0.1 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(172, 31, 255, 254)), "172.31.255.254 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(192, 168, 0, 1)), "192.168.0.1 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(192, 168, 255, 254)), "192.168.255.254 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(169, 254, 1, 2)), "169.254.1.2 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(127, 0, 0, 1)), "127.0.0.1 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(127, 255, 255, 254)), "127.255.255.254 is local");
  Expect(lpm::IsLocalNetwork(Ipv4(255, 255, 255, 255)), "255.255.255.255 is local");

  // Negatives: boundary neighbours, CGNAT, multicast, public internet, unspecified.
  Expect(!lpm::IsLocalNetwork(Ipv4(0, 0, 0, 0)), "0.0.0.0 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(9, 255, 255, 255)), "9.255.255.255 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(11, 0, 0, 0)), "11.0.0.0 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(172, 15, 255, 255)), "172.15.255.255 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(172, 32, 0, 0)), "172.32.0.0 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(192, 167, 255, 255)), "192.167.255.255 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(192, 169, 0, 0)), "192.169.0.0 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(169, 253, 255, 255)), "169.253.255.255 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(169, 255, 0, 0)), "169.255.0.0 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(100, 64, 0, 1)), "100.64.0.1 (CGNAT) is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(100, 127, 255, 254)), "100.127.255.254 (CGNAT) is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(8, 8, 8, 8)), "8.8.8.8 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(203, 0, 113, 5)), "203.0.113.5 is not local");
  Expect(!lpm::IsLocalNetwork(Ipv4(224, 0, 0, 1)), "224.0.0.1 (multicast) is not local");
}

void CheckDeterministicMove() {
  lpm::Map map;
  // Empty fast-path leaves everything untouched.
  const uint32_t lan = Ipv4(192, 168, 0, 10);
  const auto empty_plan = map.PlanSend(lan, 1000);
  Expect(empty_plan.primary_port == 1000 && empty_plan.secondary_port == 0 && !empty_plan.translated,
         "empty map: send to 1000 untouched");
  const auto empty_recv = map.OnRecv(lan, 11000);
  Expect(empty_recv.guest_port == 11000 && !empty_recv.translated &&
             empty_recv.learned == lpm::PeerKind::kUnknown,
         "empty map: recv from 11000 untouched");

  // Reject non-deterministic moves (zero, unchanged, ephemeral fallback, wraparound).
  Expect(!map.RecordMovedPort(0, 10000), "reject guest port 0");
  Expect(!map.RecordMovedPort(1000, 1000), "reject unchanged port");
  Expect(!map.RecordMovedPort(1000, 51234), "reject random ephemeral fallback");
  Expect(!map.RecordMovedPort(1000, 11001), "reject wrong offset");
  Expect(!map.RecordMovedPort(55536, 0), "reject uint16 wraparound");
  Expect(map.MovedHostPort(1000) == 0, "rejected moves leave map empty");

  // Accept deterministic +10000 move and keep it safe against later ephemeral fallbacks.
  Expect(map.RecordMovedPort(1000, 11000), "accept deterministic 1000 -> 11000");
  Expect(!map.RecordMovedPort(1000, 11000), "duplicate 1000 -> 11000 is idempotent (false)");
  Expect(!map.RecordMovedPort(1000, 54321), "later ephemeral fallback refused");
  Expect(map.MovedHostPort(1000) == 11000, "MovedHostPort(1000) stays 11000");
  Expect(map.MovedGuestPort(11000) == 1000, "MovedGuestPort(11000) == 1000");
  Expect(map.MovedHostPort(3074) == 0, "unmoved port 3074 returns 0");
  Expect(map.MovedGuestPort(3074) == 0, "unmoved port 3074 reverse returns 0");

  // Edge of deterministic range (55535 -> 65535).
  Expect(map.RecordMovedPort(55535, 65535), "accept boundary 55535 -> 65535");
  Expect(map.MovedHostPort(55535) == 65535 && map.MovedGuestPort(65535) == 55535,
         "boundary 55535 <-> 65535 round-trips");
}

void CheckPs5ToPs5Flow() {
  const uint32_t ps5_a = Ipv4(192, 168, 0, 10);
  const uint32_t ps5_b = Ipv4(192, 168, 0, 20);

  // Control (without fix 310): PS5 A only listens on 11000; PS5 B sends to 1000 -> 0 delivered.
  auto delivered_to_ps5_a = [](uint16_t dst_port) { return dst_port == 11000; };
  Expect(!delivered_to_ps5_a(1000), "control: without fix 310, port 1000 misses PS5 A on 11000");

  // With fix 310: both PS5s recorded 1000 -> 11000 at XSocket::Bind.
  lpm::Map map_a, map_b;
  map_a.RecordMovedPort(1000, 11000);
  map_b.RecordMovedPort(1000, 11000);

  // Discovery on unmoved port 3074 passes straight through.
  const auto disc = map_b.PlanSend(ps5_a, 3074);
  Expect(disc.primary_port == 3074 && disc.secondary_port == 0 && !disc.translated && !disc.log_first,
         "PS5->PS5: unmoved discovery port 3074 untouched");

  // PS5 B initiates join to PS5 A on port 1000: unknown peer -> probes 11000 and 1000.
  const auto join1 = map_b.PlanSend(ps5_a, 1000);
  Expect(join1.primary_port == 11000 && join1.secondary_port == 1000 && join1.translated &&
             join1.log_first,
         "PS5 B first join send probes 11000 (primary) and 1000 (secondary)");
  Expect(delivered_to_ps5_a(join1.primary_port) && !delivered_to_ps5_a(join1.secondary_port),
         "PS5 A receives exactly one copy (on 11000, never duplicate)");

  // Second send before reply still probes, but does not repeat the first-send log.
  const auto join1b = map_b.PlanSend(ps5_a, 1000);
  Expect(join1b.primary_port == 11000 && join1b.secondary_port == 1000 && !join1b.log_first,
         "PS5 B second send before reply suppresses duplicate send log");

  // PS5 A receives packet from PS5 B's bound port 11000 -> shown as 1000, learns kMoved.
  const auto recv_a = map_a.OnRecv(ps5_b, 11000);
  Expect(recv_a.guest_port == 1000 && recv_a.translated && recv_a.learned == lpm::PeerKind::kMoved,
         "PS5 A sees PS5 B as port 1000 and learns kMoved");
  Expect(map_a.KnownPeer(ps5_b, 1000) == lpm::PeerKind::kMoved, "PS5 A stored kMoved for PS5 B");

  // PS5 A replies to PS5 B on port 1000 -> already learned kMoved -> single send to 11000!
  const auto reply_a = map_a.PlanSend(ps5_b, 1000);
  Expect(reply_a.primary_port == 11000 && reply_a.secondary_port == 0 && reply_a.translated,
         "PS5 A reply sends only to 11000 (no probe needed)");

  // PS5 B receives reply from PS5 A's bound port 11000 -> shown as 1000, learns kMoved.
  const auto recv_b = map_b.OnRecv(ps5_a, 11000);
  Expect(recv_b.guest_port == 1000 && recv_b.translated && recv_b.learned == lpm::PeerKind::kMoved,
         "PS5 B sees PS5 A as port 1000 and learns kMoved");
  // Next receive from same peer is translated, with learned == kUnknown (no re-log).
  const auto recv_b2 = map_b.OnRecv(ps5_a, 11000);
  Expect(recv_b2.guest_port == 1000 && recv_b2.translated &&
             recv_b2.learned == lpm::PeerKind::kUnknown,
         "PS5 B steady-state recv translates without re-learning");

  // PS5 B's steady-state sends go only to 11000.
  const auto join2 = map_b.PlanSend(ps5_a, 1000);
  Expect(join2.primary_port == 11000 && join2.secondary_port == 0 && join2.translated,
         "PS5 B steady-state send goes only to 11000");
}

void CheckMixedLanPs5ToPcOrXbox360() {
  const uint32_t pc_host = Ipv4(192, 168, 0, 30);
  auto delivered_to_pc = [](uint16_t dst_port) { return dst_port == 1000; };

  lpm::Map ps5;
  ps5.RecordMovedPort(1000, 11000);

  // PS5 joins PC Xenia / real Xbox 360 host: initial probe sends to 11000 and 1000.
  const auto probe = ps5.PlanSend(pc_host, 1000);
  Expect(probe.primary_port == 11000 && probe.secondary_port == 1000,
         "mixed LAN: unknown peer probes both 11000 and 1000");
  Expect(!delivered_to_pc(probe.primary_port) && delivered_to_pc(probe.secondary_port),
         "mixed LAN: PC/Xbox 360 receives the native 1000 packet (never duplicate)");

  // PC replies from native port 1000 -> PS5 learns kNative and leaves source port as 1000.
  const auto recv_pc = ps5.OnRecv(pc_host, 1000);
  Expect(recv_pc.guest_port == 1000 && !recv_pc.translated &&
             recv_pc.learned == lpm::PeerKind::kNative,
         "mixed LAN: recv from native 1000 learns kNative without translation");
  Expect(ps5.KnownPeer(pc_host, 1000) == lpm::PeerKind::kNative,
         "mixed LAN: stored kNative for PC");

  // Subsequent sends from PS5 to PC go ONLY to 1000 (not 11000!).
  const auto next_send = ps5.PlanSend(pc_host, 1000);
  Expect(next_send.primary_port == 1000 && next_send.secondary_port == 0 && !next_send.translated,
         "mixed LAN: steady-state sends to PC/Xbox 360 go directly to native port 1000");

  // If the same LAN IP is later reassigned to a PS5 (sends from 11000), peer kind updates.
  const auto switched = ps5.OnRecv(pc_host, 11000);
  Expect(switched.guest_port == 1000 && switched.translated &&
             switched.learned == lpm::PeerKind::kMoved,
         "mixed LAN: IP switching from native to moved updates to kMoved");
  const auto after_switch = ps5.PlanSend(pc_host, 1000);
  Expect(after_switch.primary_port == 11000 && after_switch.secondary_port == 0 &&
             after_switch.translated,
         "mixed LAN: after switch, sends go to 11000 only");
}

void CheckBroadcastLoopbackAndInternet() {
  lpm::Map map;
  map.RecordMovedPort(1000, 11000);

  // Limited broadcast always reaches both PS5 (11000) and PC/Xbox 360 (1000).
  const uint32_t bcast = Ipv4(255, 255, 255, 255);
  const auto b1 = map.PlanSend(bcast, 1000);
  Expect(b1.primary_port == 11000 && b1.secondary_port == 1000 && b1.translated && b1.log_first,
         "broadcast sends to both 11000 and 1000");
  const auto b_recv = map.OnRecv(bcast, 1000);
  Expect(!b_recv.translated && b_recv.learned == lpm::PeerKind::kUnknown,
         "broadcast source never pollutes peer table");
  const auto b2 = map.PlanSend(bcast, 1000);
  Expect(b2.primary_port == 11000 && b2.secondary_port == 1000 && !b2.log_first,
         "broadcast keeps probing both without spamming log");

  // Loopback always goes directly to moved port 11000 (this PS5 itself).
  const auto lo = map.PlanSend(Ipv4(127, 0, 0, 1), 1000);
  Expect(lo.primary_port == 11000 && lo.secondary_port == 0 && lo.translated,
         "loopback sends only to moved port 11000");

  // Internet peers (including CGNAT) are never touched either way.
  for (uint32_t wan : {Ipv4(203, 0, 113, 5), Ipv4(8, 8, 8, 8), Ipv4(100, 64, 1, 2)}) {
    const auto s = map.PlanSend(wan, 1000);
    Expect(s.primary_port == 1000 && s.secondary_port == 0 && !s.translated && !s.log_first,
           "internet send untouched");
    const auto r1 = map.OnRecv(wan, 11000);
    Expect(r1.guest_port == 11000 && !r1.translated && r1.learned == lpm::PeerKind::kUnknown,
           "internet recv on 11000 untouched");
    const auto r2 = map.OnRecv(wan, 1000);
    Expect(r2.guest_port == 1000 && !r2.translated && r2.learned == lpm::PeerKind::kUnknown,
           "internet recv on 1000 untouched");
  }
}

void CheckBoundsConcurrencyAndFormat() {
  // FormatIpv4
  char buf[16];
  lpm::FormatIpv4(Ipv4(192, 168, 0, 10), buf);
  Expect(std::strcmp(buf, "192.168.0.10") == 0, "FormatIpv4 192.168.0.10");
  lpm::FormatIpv4(Ipv4(255, 255, 255, 255), buf);
  Expect(std::strcmp(buf, "255.255.255.255") == 0, "FormatIpv4 255.255.255.255");
  lpm::FormatIpv4(Ipv4(10, 0, 0, 1), buf);
  Expect(std::strcmp(buf, "10.0.0.1") == 0, "FormatIpv4 10.0.0.1");

  // LRU eviction past kMaxPeers (64): newest 64 kept, oldest evicted cleanly.
  lpm::Map map;
  map.RecordMovedPort(1000, 11000);
  for (uint32_t i = 1; i <= 100; ++i) {
    const uint32_t ip = Ipv4(10, 0, 0, static_cast<uint8_t>(i));
    map.OnRecv(ip, (i % 2 == 0) ? 11000 : 1000);
  }
  Expect(map.KnownPeer(Ipv4(10, 0, 0, 1), 1000) == lpm::PeerKind::kUnknown,
         "LRU evicted oldest peer #1");
  Expect(map.KnownPeer(Ipv4(10, 0, 0, 36), 1000) == lpm::PeerKind::kUnknown,
         "LRU evicted peer #36");
  Expect(map.KnownPeer(Ipv4(10, 0, 0, 37), 1000) == lpm::PeerKind::kNative,
         "LRU kept peer #37 (native)");
  Expect(map.KnownPeer(Ipv4(10, 0, 0, 100), 1000) == lpm::PeerKind::kMoved,
         "LRU kept newest peer #100 (moved)");

  // Send log cap (kMaxSendLogs = 8) stops logging after 8 distinct unknown peers.
  map.Reset();
  map.RecordMovedPort(1000, 11000);
  int logged = 0;
  for (uint32_t i = 1; i <= 20; ++i) {
    if (map.PlanSend(Ipv4(192, 168, 1, static_cast<uint8_t>(i)), 1000).log_first) ++logged;
  }
  Expect(logged == int(lpm::Map::kMaxSendLogs), "send log capped at kMaxSendLogs (8)");

  // Multi-threaded stress across 4 threads.
  map.Reset();
  map.RecordMovedPort(1000, 11000);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 2000; ++i) {
        const uint32_t ip = Ipv4(192, 168, 2, static_cast<uint8_t>(1 + (i % 16)));
        if ((i + t) % 2 == 0) {
          const auto r = map.OnRecv(ip, (ip & 1u) ? 11000 : 1000);
          if (r.guest_port != 1000) bad.fetch_add(1);
        } else {
          const auto p = map.PlanSend(ip, 1000);
          if (p.primary_port != 1000 && p.primary_port != 11000) bad.fetch_add(1);
        }
      }
    });
  }
  for (auto& th : threads) th.join();
  Expect(bad.load() == 0, "concurrent PlanSend/OnRecv across 4 threads stays consistent");
}

void CheckTree() {
  const std::string xsocket = Read(".deps/xenia-canary/src/xenia/kernel/xsocket.cc");

  // Header include must precede fix 266's #define XELOGE(...) (check-log-shutdown requirement).
  const size_t inc = xsocket.find("#include \"xbox360ps5/lan_port_map.hpp\"");
  const size_t xeloge = xsocket.find("#define XELOGE(...)");
  Expect(inc != std::string::npos, "xsocket.cc includes xbox360ps5/lan_port_map.hpp");
  if (xeloge != std::string::npos) {
    Expect(inc < xeloge,
           "xsocket.cc includes lan_port_map.hpp before fix 266's #define XELOGE(...)");
  }

  // Helper guards: UDP only (X_SOCK_DGRAM, non-TCP), AF_INET, addr_len >= sizeof(sockaddr_in).
  const std::string plan_fn = Between(xsocket, "PlanLanSend(", "\n}\n");
  Expect(InOrder(plan_fn, {"sizeof(sockaddr_in)", "X_SOCK_DGRAM", "X_IPPROTO_TCP", "AF_INET",
                           "PlanSend("}),
         "xsocket.cc: PlanLanSend checks length, UDP/non-TCP, AF_INET, then calls PlanSend");

  const std::string recv_fn = Between(xsocket, "TranslateLanRecv(", "\n}\n");
  Expect(InOrder(recv_fn, {"sizeof(sockaddr_in)", "X_SOCK_DGRAM", "X_IPPROTO_TCP", "AF_INET",
                           "OnRecv(", "res.translated", "htons(res.guest_port)"}),
         "xsocket.cc: TranslateLanRecv checks length, UDP/non-TCP, AF_INET, rewrites on OnRecv");

  // XSocket::Bind records deterministic moved UDP bind port next to RecordMovedBindPort.
  const std::string bind_fn = Between(xsocket, "X_STATUS XSocket::Bind(", "\n}\n");
  Expect(InOrder(bind_fn, {"RecordMovedBindPort(port, ntohs(got.sin_port));", "X_SOCK_DGRAM",
                           "X_IPPROTO_TCP", "RecordMovedPort(port,", "ntohs(got.sin_port))"}),
         "xsocket.cc: XSocket::Bind records UDP moved bind port in lan_port_map");

  // XSocket::RecvFrom translates after recvfrom, guarded for from & from_len, preserving errno.
  const std::string recvfrom_fn = Between(xsocket, "int XSocket::RecvFrom(", "\n}\n");
  Expect(InOrder(recvfrom_fn, {"recvfrom(", "ret >= 0 && from", "sizeof(sockaddr_in)",
                               "saved_errno = errno", "TranslateLanRecv(", "errno = saved_errno",
                               "proto_ == X_IPPROTO_TCP", "from->to_guest(&sa)"}),
         "xsocket.cc: RecvFrom translates UDP LAN source port with length guard and errno save");

  // XSocket::PollWSASendTo mutates saddr in place (no peer_copy / msg_namelen mismatch) and dual-sends.
  const std::string wsa_send_fn = Between(xsocket, "int XSocket::PollWSASendTo(", "\n}\n");
  Expect(!Has(wsa_send_fn, "peer_copy"),
         "xsocket.cc: PollWSASendTo mutates saddr directly without peer_copy msg_namelen bug");
  Expect(InOrder(wsa_send_fn, {"message.msg_name = saddr_ptr;", "PlanLanSend(saddr_ptr",
                               "lan_plan.translated", "htons(lan_plan.primary_port)", "sendmsg(",
                               "lan_plan.secondary_port", "first_errno = errno", "EWOULDBLOCK",
                               "htons(lan_plan.secondary_port)", "sendmsg("}),
         "xsocket.cc: PollWSASendTo applies PlanLanSend, dual-sends secondary, preserves errno");

  // XSocket::PollWSARecvFrom translates after recvmsg with msg_namelen guard and errno save.
  const std::string wsa_recv_fn = Between(xsocket, "int XSocket::PollWSARecvFrom(", "\n}\n");
  Expect(InOrder(wsa_recv_fn, {"recvmsg(", "received_bytes >= 0 && message.msg_name",
                               "message.msg_namelen >= sizeof(sockaddr_in)", "saved_errno = errno",
                               "TranslateLanRecv(", "errno = saved_errno"}),
         "xsocket.cc: PollWSARecvFrom translates UDP LAN source port with length and errno guards");

  // XSocket::SendTo applies PlanLanSend, dual-sends secondary, preserves errno.
  const std::string sendto_fn = Between(xsocket, "int XSocket::SendTo(", "\n}\n");
  Expect(InOrder(sendto_fn, {"PlanLanSend(", "lan_plan.translated", "htons(lan_plan.primary_port)",
                             "sendto(", "lan_plan.secondary_port", "first_errno = errno",
                             "EWOULDBLOCK", "htons(lan_plan.secondary_port)", "sendto("}),
         "xsocket.cc: SendTo applies PlanLanSend, dual-sends secondary, preserves errno");
}

}  // namespace

int main(int argc, char** argv) {
  const bool tree = !(argc > 1 && std::string(argv[1]) == "--no-tree");
  CheckIsLocalNetwork();
  CheckDeterministicMove();
  CheckPs5ToPs5Flow();
  CheckMixedLanPs5ToPcOrXbox360();
  CheckBroadcastLoopbackAndInternet();
  CheckBoundsConcurrencyAndFormat();
  if (tree) CheckTree();
  if (failures) {
    std::printf("%d failure(s)\n", failures);
    return 1;
  }
  std::printf("check-lan-port-map: all passed\n");
  return 0;
}
#endif
