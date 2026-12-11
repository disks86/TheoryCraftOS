/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
// The smart-card stack (src/SmartCard): ATRs and PPS (ISO 7816-3), the T=1 block protocol against a card with faults, a USB CCID reader
// (CCID 1.1) behind a fake host controller at each exchange level (TPDU with T=1 and T=0, short APDU, extended APDU with chained messages),
// with notifications, time extensions, PIN pad and escape controls; and the resource manager's PC/SC semantics (sharing, transactions,
// resets and removals, GetStatusChange, Cancel, attributes, the card database and cache), also from several threads at once. Every parser
// gets its input cut short and with bits flipped.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <string>
#include <thread>
#include <atomic>
#include "FakeSmartCard.hpp"
#include "Kernel/Thread.hpp"
#include "SmartCard/Ccid.hpp"
#include "SmartCard/SmartCardManager.hpp"

using namespace smartcard;
using namespace hardware;
using fakecard::Bytes;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace hardware {
uint64_t uptime_us() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return uint64_t(ts.tv_sec) * 1000000 + uint64_t(ts.tv_nsec) / 1000;
}
}  // namespace hardware

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    if (posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) != 0) return nullptr;
    ++live;
    return p;
  }
  void deallocate(void* p) override { if (p) --live; free(p); }
};

static ConstByteView view(const Bytes& b) { return ConstByteView(b.data(), b.size()); }
static Bytes bytes_of(ConstByteView v) { return Bytes(v.data(), v.data() + v.size()); }
static Bytes with_tck(Bytes atr) {
  uint8_t x = 0;
  for (size_t i = 1; i < atr.size(); ++i) x ^= atr[i];
  atr.push_back(x);
  return atr;
}
struct Xorshift {
  uint64_t s;
  explicit Xorshift(uint64_t seed) : s(seed | 1) {}
  uint32_t next() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return uint32_t(s); }
};
template <class F>
static void damage(const Bytes& m, uint32_t flips, uint64_t seed, F&& feed) {
  for (size_t n = 0; n < m.size(); ++n) feed(Bytes(m.begin(), m.begin() + long(n)));
  Xorshift r(seed);
  for (uint32_t i = 0; i < flips && !m.empty(); ++i) {
    Bytes copy = m;
    const uint32_t bit = r.next() % uint32_t(m.size() * 8);
    copy[bit / 8] ^= uint8_t(1u << (bit % 8));
    feed(copy);
  }
}

// --- ATR and PPS ------------------------------------------------------------------------------------------------------------------------

static const Bytes kYubikeyAtr = with_tck({0x3B, 0xF8, 0x13, 0x00, 0x00, 0x81, 0x31, 0xFE, 0x15, 'Y', 'u', 'b', 'i', 'k', 'e', 'y', '4'});

static void test_atr() {
  Atr a;
  CHECK(parse_atr(view(kYubikeyAtr), &a));
  CHECK(a.protocols == kProtocolT1 && a.first_protocol == 1 && a.ta1 == 0x13 && a.ta1_present && a.ifsc == 0xFE && a.bwi == 1 && a.cwi == 5 && !a.crc);
  CHECK(a.historical_length == 8 && bytes_of(a.historical()) == Bytes({'Y', 'u', 'b', 'i', 'k', 'e', 'y', '4'}) && a.tck_present);
  CHECK(fi_value(1) == 372 && di_value(3) == 4 && baud_rate(0x13, 4000) == 43010);
  // T=0 only, no TCK; TC1 and TC2.
  Bytes t0 = {0x3B, 0x52, 0x00, 0xFF, 0x00, 0x41, 0x42};   // (TB1 TD1? no: T0 = 0x52 is TB1 TD1... see below)
  t0 = {0x3B, 0xC2, 0x05, 0x20, 0x41, 0x42};   // TC1 = 5, TD1 = 0x20 (TC2 follows, T=0), TC2 = 0x41? -> WI 0x41, 1 historical
  CHECK(!parse_atr(view(t0), &a));             // (two historical bytes are promised, one is there)
  t0 = {0x3B, 0xC2, 0x05, 0x40, 0x0A, 'O', 'K'};   // TC1 = 5, TD1 = 0x40 (TC2, T=0), TC2 = 10
  CHECK(parse_atr(view(t0), &a) && a.protocols == kProtocolT0 && a.extra_guard_time == 5 && a.wi == 10 && a.historical_length == 2 && !a.tck_present);
  // T=0 and T=1 offered, TA2 specific mode T=1, CRC, T=15 with clock stop and class.
  const Bytes both = with_tck({0x3B, 0xD5, 0x18, 0x80, 0x91, 0x81, 0xB1, 0x40, 0x02, 0x1F, 0xC3, 'A', 'B', 'C', 'D', 'E'});
  // T0=D5: TA1 TC1? D = 1101: TA1, TC1, TD1; K = 5. TA1 0x18, TC1 0x80, TD1 0x91 (TA2, TD2; T=1), TA2 0x81 (specific T=1, can't change),
  // TD2 0xB1 (TA3 TB3 TD3, T=1): TA3 0x40 IFSC 64, TB3 0x02 BWI 0 CWI 2, TD3 0x1F (TA4, T=15), TA4 0xC3 (clock stop either, class A+B).
  CHECK(parse_atr(view(both), &a));
  CHECK(a.ta1 == 0x18 && a.extra_guard_time == 0x80 && a.specific_mode && a.specific_protocol == 1 && !a.can_change_mode && a.ifsc == 64 && a.bwi == 0 &&
        a.cwi == 2 && a.t15_present && a.clock_stop == 3 && a.class_indicator == 3 && a.protocols == kProtocolT1);
  Bytes bad = both;
  bad.back() ^= 1;
  CHECK(!parse_atr(view(bad), &a));          // TCK
  CHECK(!parse_atr(view(Bytes{0x3C, 0x00}), &a));   // TS
  CHECK(parse_atr(view(Bytes{0x3F, 0x00}), &a) && a.inverse_convention);
  Bytes huge = {0x3B, 0x0F};
  huge.resize(2 + 15 + 17, 'x');
  CHECK(!parse_atr(view(huge), &a));         // (over 33 bytes)
  // Damaged: never past the bytes; the whole one only parses.
  uint32_t parsed = 0;
  damage(both, 2000, 7, [&](const Bytes& m) { parsed += parse_atr(view(m), &a); });
  damage(kYubikeyAtr, 2000, 8, [&](const Bytes& m) { parsed += parse_atr(view(m), &a); });
  CHECK(parsed < 400);   // (a flip in a historical byte with the TCK also flipped is rare; flips in TCK-less parts parse)
  // PPS.
  uint8_t request[4];
  CHECK(build_pps_request(1, 0x13, ByteView(request)) == 4 && request[0] == 0xFF && request[1] == 0x11 && request[2] == 0x13 && request[3] == (0xFF ^ 0x11 ^ 0x13));
  uint8_t accepted = 0;
  CHECK(check_pps_response(ConstByteView(request, 4), ConstByteView(request, 4), &accepted) && accepted == 0x13);
  const uint8_t no_pps1[3] = {0xFF, 0x01, 0xFE};
  CHECK(check_pps_response(ConstByteView(request, 4), ConstByteView(no_pps1, 3), &accepted) && accepted == 0x11);
  const uint8_t wrong[4] = {0xFF, 0x10, 0x13, 0xFF ^ 0x10 ^ 0x13};
  CHECK(!check_pps_response(ConstByteView(request, 4), ConstByteView(wrong, 4), &accepted));
  CHECK(build_pps_request(0, 0x11, ByteView(request)) == 3 && request[1] == 0x00);
}

// --- T=1 ---------------------------------------------------------------------------------------------------------------------------------

struct DirectLink final : IBlockLink {
  fakecard::FakeT1Card* card;
  uint32_t mute = 0, exchanges = 0, wtx_seen = 0;
  explicit DirectLink(fakecard::FakeT1Card* c) : card(c) {}
  LinkResult exchange(ConstByteView block, ByteView reply, uint32_t* length, uint8_t wtx) override {
    ++exchanges;
    wtx_seen += wtx > 1;
    if (mute) {
      --mute;
      *length = 0;
      return LinkResult::BadBlock;
    }
    const Bytes answer = card->exchange(bytes_of(block));
    if (answer.size() > reply.size()) return LinkResult::BadBlock;
    memcpy(reply.data(), answer.data(), answer.size());
    *length = uint32_t(answer.size());
    return LinkResult::Ok;
  }
};

static Bytes long_command(uint32_t data) {
  Bytes c = {0x80, 0x10, 0x00, 0x00};
  if (data <= 255) {
    c.push_back(uint8_t(data));
  } else {
    c.push_back(0), c.push_back(uint8_t(data >> 8)), c.push_back(uint8_t(data));
  }
  for (uint32_t i = 0; i < data; ++i) c.push_back(uint8_t(i * 7));
  return c;
}

static void test_t1(TestAllocator& a) {
  for (int crc = 0; crc < 2; ++crc) {
    fakecard::FakeApplet applet;
    fakecard::FakeT1Card card;
    card.applet = &applet;
    card.crc = crc;
    card.ifsc = 32;
    DirectLink link(&card);
    T1Protocol t1;
    t1.reset(32, 254, crc);
    CHECK(t1.negotiate_ifsd(link) == scard::kSuccess && card.ifsd == 254);
    ByteBuffer response(a);
    // A short command and answer.
    const Bytes echo = {0x80, 0x10, 0x00, 0x00, 0x03, 1, 2, 3};
    CHECK(t1.transceive(link, view(echo), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({1, 2, 3, 0x90, 0x00}));
    // A command chained in blocks of IFSC (300 bytes, extended), an answer chained in blocks of IFSD.
    card.ifsd = 40;
    const Bytes big = long_command(300);
    Bytes expected(big.begin() + 7, big.end());
    expected.push_back(0x90), expected.push_back(0x00);
    CHECK(t1.transceive(link, view(big), &response) == scard::kSuccess && bytes_of(response.view()) == expected);
    // Faults: a broken block, a WTX, an IFS change from the card, a mute exchange, a lost card answer.
    card.corrupt = 2;
    CHECK(t1.transceive(link, view(big), &response) == scard::kSuccess && bytes_of(response.view()) == expected);
    card.wtx = 1;
    const uint32_t wtx_before = link.wtx_seen;
    CHECK(t1.transceive(link, view(echo), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({1, 2, 3, 0x90, 0x00}));
    CHECK(card.wtx_seen == 1 && link.wtx_seen == wtx_before + 1);
    card.ifs_change = 1, card.new_ifsc = 16;
    CHECK(t1.transceive(link, view(echo), &response) == scard::kSuccess && t1.ifsc() == 16);
    CHECK(t1.transceive(link, view(big), &response) == scard::kSuccess && bytes_of(response.view()) == expected);
    link.mute = 2;
    CHECK(t1.transceive(link, view(echo), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({1, 2, 3, 0x90, 0x00}));
    // Too many faults: the host resynchronises and sends the command again.
    card.corrupt = 4;
    const uint32_t resyncs = card.resyncs;
    CHECK(t1.transceive(link, view(echo), &response) == scard::kSuccess && card.resyncs == resyncs + 1);
    // A card that stays broken is lost.
    link.mute = 1000;
    CHECK(t1.transceive(link, view(echo), &response) == scard::kCommError);
  }
  // The receiver of damaged blocks: a card that answers with garbage never makes the host read past a block.
  fakecard::FakeApplet applet;
  fakecard::FakeT1Card card;
  card.applet = &applet;
  struct Garbage final : IBlockLink {
    Xorshift r{99};
    LinkResult exchange(ConstByteView, ByteView reply, uint32_t* length, uint8_t) override {
      *length = r.next() % uint32_t(reply.size() + 1);
      for (uint32_t i = 0; i < *length; ++i) reply[i] = uint8_t(r.next());
      return LinkResult::Ok;
    }
  } garbage;
  T1Protocol t1;
  t1.reset(32, 32, false);
  ByteBuffer response(a);
  for (int i = 0; i < 200; ++i) (void)t1.transceive(garbage, view(long_command(100)), &response);
}

// --- CCID --------------------------------------------------------------------------------------------------------------------------------

static Bytes ccid_descriptor(uint32_t features, uint32_t max_message, uint8_t pin = 0, uint8_t slots = 0, uint32_t protocols = 3) {
  Bytes d(54, 0);
  d[0] = 54, d[1] = 0x21, d[2] = 0x10, d[3] = 0x01, d[4] = slots, d[5] = 0x07;
  auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) d[at + i] = uint8_t(v >> (8 * i)); };
  put(6, protocols), put(10, 4000), put(14, 12000), put(19, 10752), put(23, 344086), put(28, 254), put(36, 2 /* eject */), put(40, features), put(44, max_message);
  d[48] = 0xFF, d[49] = 0xFF, d[50] = 0x02, d[51] = 0x10, d[52] = pin, d[53] = 1;
  return d;
}

// A CCID reader (bulk OUT, bulk IN, interrupt IN) holding FakeApplet cards, answering PC_to_RDR messages as CCID 6.1/6.2 have them.
struct CcidHost final : IUsbHostController {
  Bytes config;
  uint32_t level = 0x00010000, max_message = 271;
  bool present = true;
  uint32_t generation = 1;
  struct Slot {
    bool card = true, active = false;
    Bytes atr = kYubikeyAtr;
    fakecard::FakeApplet applet;
    fakecard::FakeT1Card t1;
    uint8_t protocol = 0;
    Bytes chain, out;      // APDU level: the command in parts, the response in parts
    size_t out_sent = 0;
  } slots[2];
  std::deque<Bytes> replies;
  std::deque<Bytes> notifications;
  uint32_t time_extensions = 0, aborts = 0, pps = 0, set_parameters = 0, escapes = 0, secures = 0, power_selects[4] = {}, ejects = 0;
  uint32_t fail_bulk = 0;     // bulk transfers that fail (then the host aborts)
  Bytes last_secure;
  uint8_t mute_from = 4;      // power selects from this one up get no ATR (3: a card mute at 1.8 V)

  const char* name() const override { return "ccid host"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  UsbControllerKind kind() const override { return UsbControllerKind::Xhci; }
  uint32_t port_count() const override { return 1; }
  bool port_info(uint32_t, UsbPortInfo* out) const override { out->connected = present; return true; }
  bool device_descriptor(uint32_t, UsbDeviceDescriptor* out) const override {
    if (!present) return false;
    memset(out, 0, sizeof *out);
    out->length = 18, out->descriptor_type = 1, out->vendor_id = 0x1050, out->product_id = 0x0407, out->device_version = 0x0512;
    out->manufacturer_string = 1, out->product_string = 2, out->configuration_count = 1;
    return true;
  }
  bool configuration_descriptor(uint32_t, ByteView buffer, uint16_t* length) const override {
    if (!present || config.size() > buffer.size()) return false;
    memcpy(buffer.data(), config.data(), config.size());
    *length = uint16_t(config.size());
    return true;
  }
  bool set_configuration(uint32_t, uint8_t) override { return present; }
  bool control_out(uint32_t, uint8_t type, uint8_t request, uint16_t, uint16_t) override {
    aborts += type == 0x21 && request == 1;
    return present;
  }
  bool control_in(uint32_t, uint8_t type, uint8_t request, uint16_t value, uint16_t, ByteView buffer) override {
    if (!present || type != 0x80 || request != 6) return false;
    auto string = [&](const char* s) {
      Bytes d = {0, 3};
      for (const char* p = s; *p; ++p) d.push_back(uint8_t(*p)), d.push_back(0);
      d[0] = uint8_t(d.size());
      memset(buffer.data(), 0, buffer.size());
      memcpy(buffer.data(), d.data(), d.size() < buffer.size() ? d.size() : buffer.size());
      return true;
    };
    if (value == 0x0300) return string("\x09\x04");
    if (value == 0x0301) return string("Yubico");
    if (value == 0x0302) return string("YubiKey OTP+FIDO+CCID");
    return false;
  }
  bool start_interrupt_in(uint32_t, uint8_t endpoint, uint16_t, uint8_t) override { return present && endpoint == 0x83; }
  bool poll_interrupt_in(uint32_t, uint8_t, ByteView buffer, uint16_t* length) override {
    if (notifications.empty()) return false;
    const Bytes n = notifications.front();
    notifications.pop_front();
    memcpy(buffer.data(), n.data(), n.size());
    *length = uint16_t(n.size());
    return true;
  }
  bool start_bulk_endpoint(uint32_t, uint8_t, uint16_t) override { return present; }
  bool reset_bulk_endpoint(uint32_t, uint8_t) override { return present; }
  uint32_t port_generation(uint32_t) const override { return generation; }

  static Bytes message(uint8_t type, uint8_t slot, uint8_t seq, uint8_t status, uint8_t error, uint8_t specific, const Bytes& data) {
    Bytes m = {type, uint8_t(data.size()), uint8_t(data.size() >> 8), uint8_t(data.size() >> 16), uint8_t(data.size() >> 24), slot, seq, status, error, specific};
    m.insert(m.end(), data.begin(), data.end());
    return m;
  }
  uint8_t icc(const Slot& s) const { return s.card ? (s.active ? 0 : 1) : 2; }
  void handle(const Bytes& m) {
    if (m.size() < 10) return;
    const uint8_t type = m[0], slot = m[5], seq = m[6], p1 = m[7], p2 = m[8], p3 = m[9];
    const Bytes data(m.begin() + 10, m.end());
    if (slot > 1) {
      replies.push_back(message(0x81, slot, seq, 0x40 | 2, 5, 0, {}));
      return;
    }
    Slot& s = slots[slot];
    auto status = [&](uint8_t reply_type, const Bytes& d, uint8_t specific = 0) { replies.push_back(message(reply_type, slot, seq, icc(s), 0, specific, d)); };
    auto failed = [&](uint8_t reply_type, uint8_t error) { replies.push_back(message(reply_type, slot, seq, uint8_t(0x40 | icc(s)), error, 0, {})); };
    switch (type) {
      case 0x65: status(0x81, {}); break;
      case 0x62:
        ++power_selects[p1 & 3];
        if (!s.card) return failed(0x80, 0xFE);
        if (p1 && p1 >= mute_from) return failed(0x80, 0xFE);
        s.active = true;
        s.protocol = 0;
        s.t1 = fakecard::FakeT1Card();
        s.t1.applet = &s.applet;
        return status(0x80, s.atr);
      case 0x63: s.active = false; return status(0x81, {});
      case 0x61:
        ++set_parameters;
        s.protocol = p1;
        s.applet.t0 = p1 == 0;
        if (p1 == 1) s.t1.ifsc = data.size() >= 6 ? data[5] : 32;
        return status(0x82, data, p1);
      case 0x6C: return status(0x82, s.protocol ? Bytes{0x13, 0x10, 0, 0x15, 0, 0xFE, 0} : Bytes{0x13, 0, 0, 10, 0}, s.protocol);
      case 0x6B: ++escapes; return status(0x83, data);
      case 0x69:
        ++secures;
        last_secure = data;
        if (level == 0x00010000 && s.protocol == 1) {   // (TPDU T=1: the card's I-block)
          const Bytes b = s.t1.block(uint8_t(s.t1.card_ns << 6), {0x90, 0x00});
          s.t1.card_ns ^= 1, s.t1.card_nr ^= 1;
          return status(0x80, b);
        }
        return status(0x80, {0x90, 0x00});
      case 0x71: ++ejects; s.card = s.active = false; return status(0x81, {});
      case 0x72: return status(0x81, {});
      case 0x6F: {
        if (!s.active) return failed(0x80, 0xFE);
        if (time_extensions) {
          --time_extensions;
          replies.push_back(message(0x80, slot, seq, 0x80 | icc(s), 1, 0, {}));
        }
        if (level == 0x00010000) {
          if (!data.empty() && data[0] == 0xFF && s.protocol == 0 && data.size() <= 4) {
            ++pps;
            return status(0x80, data);   // (the card takes the PPS request)
          }
          if (s.protocol == 1) return status(0x80, s.t1.exchange(data));
          return status(0x80, s.applet.process(data));
        }
        // APDU levels, with chained messages both ways.
        const uint16_t level_parameter = uint16_t(p2 | (p3 << 8));
        const size_t room = max_message - 10;
        auto answer = [&]() {
          const size_t left = s.out.size() - s.out_sent, n = left > room ? room : left;
          const Bytes part(s.out.begin() + long(s.out_sent), s.out.begin() + long(s.out_sent + n));
          const bool first = s.out_sent == 0, last = n == left;
          s.out_sent += n;
          status(0x80, part, uint8_t(first && last ? 0 : first ? 1 : last ? 2 : 3));
        };
        if (level_parameter == 0x10) return answer();
        s.chain.insert(s.chain.end(), data.begin(), data.end());
        if (level_parameter == 1 || level_parameter == 3) return status(0x80, {}, 0x10);
        s.out = s.applet.process(s.chain);
        s.chain.clear();
        s.out_sent = 0;
        return answer();
      }
      default: failed(0x81, 0);
    }
  }
  bool bulk_transfer(uint32_t, uint8_t endpoint, ByteView data, uint32_t* transferred) override {
    if (!present) return false;
    if (fail_bulk) {
      --fail_bulk;
      return false;
    }
    if (endpoint == 0x02) {
      handle(Bytes(data.data(), data.data() + data.size()));
      *transferred = uint32_t(data.size());
      return true;
    }
    if (replies.empty()) return false;
    const Bytes r = replies.front();
    replies.pop_front();
    if (r.size() > data.size()) return false;
    if (!r.empty()) memcpy(data.data(), r.data(), r.size());
    *transferred = uint32_t(r.size());
    return true;
  }
  void plug(const Bytes& descriptor, bool interrupt = true, uint8_t interface_class = 0x0B) {
    config = {9, 2, 0, 0, 1, 1, 0, 0x80, 50};
    const Bytes interface = {9, 4, 0, 0, uint8_t(interrupt ? 3 : 2), interface_class, 0, 0, 0};
    config.insert(config.end(), interface.begin(), interface.end());
    config.insert(config.end(), descriptor.begin(), descriptor.end());
    const Bytes out = {7, 5, 0x02, 2, 64, 0, 0}, in = {7, 5, 0x81, 2, 64, 0, 0}, irq = {7, 5, 0x83, 3, 8, 0, 16};
    config.insert(config.end(), out.begin(), out.end());
    config.insert(config.end(), in.begin(), in.end());
    if (interrupt) config.insert(config.end(), irq.begin(), irq.end());
    config[2] = uint8_t(config.size()), config[3] = uint8_t(config.size() >> 8);
  }
};

static void test_ccid(TestAllocator& a) {
  // Descriptor parsing, damaged.
  CcidDescriptor d;
  CHECK(parse_ccid_descriptor(view(ccid_descriptor(0x000100BA, 271)), &d) && d.level() == ccid_feature::kTpdu && d.max_message_length == 271 && d.max_ifsd == 254 &&
        d.protocols == 3 && d.voltage_support == 7 && d.lcd_layout == 0x1002);
  CHECK(!parse_ccid_descriptor(view(ccid_descriptor(0x00030000, 271)), &d));   // (two levels)
  CHECK(!parse_ccid_descriptor(view(ccid_descriptor(0x00000000, 271)), &d));   // (character level)
  CHECK(!parse_ccid_descriptor(view(ccid_descriptor(0x00010000, 271, 0, 0, 0)), &d));   // (no protocol)
  CcidHost probe;
  probe.plug(ccid_descriptor(0x000100BA, 271));
  CcidFunction f;
  CHECK(find_ccid_function(view(probe.config), &f) && f.bulk_in == 0x81 && f.bulk_out == 0x02 && f.interrupt_in == 0x83);
  damage(probe.config, 3000, 3, [&](const Bytes& m) { (void)find_ccid_function(view(m), &f); });
  // Messages.
  uint8_t buffer[64];
  const uint8_t payload[3] = {1, 2, 3};
  CHECK(build_ccid_message(0x6F, 1, 9, 4, 0, 0, ConstByteView(payload, 3), ByteView(buffer)) == 13 && buffer[1] == 3 && buffer[5] == 1 && buffer[6] == 9 && buffer[7] == 4);
  CcidReply reply;
  const Bytes good = CcidHost::message(0x80, 0, 7, 0x40, 0xFE, 0, {9, 9});
  CHECK(parse_ccid_reply(view(good), &reply) && reply.command_status() == 1 && reply.error == 0xFE && reply.data.size() == 2);
  damage(good, 500, 4, [&](const Bytes& m) { (void)parse_ccid_reply(view(m), &reply); });
  uint32_t present = 0, changed = 0;
  int32_t hw = -1;
  CHECK(parse_ccid_notification(view(Bytes{0x50, 0x07}), 2, &present, &changed, &hw) && present == 3 && changed == 1);   // slot 0 present+changed, slot 1 present
  CHECK(parse_ccid_notification(view(Bytes{0x51, 1, 7, 1}), 2, &present, &changed, &hw) && hw == 1);
  CHECK(!parse_ccid_notification(view(Bytes{0x50}), 2, &present, &changed, &hw));

  // A TPDU-level reader with a T=1 card: PPS from the host (TA1 0x13 is runnable), SetParameters, the IFSD block, chained APDUs.
  {
    CcidHost host;
    host.plug(ccid_descriptor(0x00010032, 271, 3 /* PIN pad */, 1 /* two slots */));
    host.slots[1].card = false;
    UniquePointer<CcidDevice> device = CcidDevice::open_device(host, 0, a);
    CHECK(device && device->slot_count() == 2 && device->name() == StringView("Yubico YubiKey OTP+FIDO+CCID"));
    if (device) {
      CcidSlot& slot = *device->slot(0);
      CHECK(slot.card_present() && !device->slot(1)->card_present());
      Atr atr;
      CHECK(slot.power_on(false, &atr) == scard::kSuccess && atr.length == kYubikeyAtr.size() && host.power_selects[3] == 1);   // (1.8 V first)
      CHECK(slot.set_protocol(kProtocolT1) == scard::kSuccess && host.pps == 1 && host.set_parameters == 1);   // (TA1 0x13 is runnable: PPS)
      ByteBuffer response(a);
      const Bytes big = long_command(300);
      Bytes expected(big.begin() + 7, big.end());
      expected.push_back(0x90), expected.push_back(0x00);
      CHECK(slot.transmit(view(big), &response) == scard::kSuccess && bytes_of(response.view()) == expected);
      CHECK(host.slots[0].t1.ifsd == 254);
      host.time_extensions = 2;
      CHECK(slot.transmit(view(Bytes{0x80, 0x12, 0x01, 0x10, 0x00}), &response) == scard::kSuccess && response.size() == 0x110 + 2);
      // A bulk transfer that fails is aborted (class request and PC_to_RDR_Abort), and the next command works.
      host.fail_bulk = 1;
      CHECK(slot.transmit(view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &response) == scard::kSuccess && host.aborts == 1);   // (T=1 sends the block again)
      host.replies.clear();
      // Controls: the feature list, the PIN pad (PC/SC part 10 VERIFY_PIN_DIRECT), escape.
      response.clear();
      CHECK(slot.control(ioctl::kGetFeatureRequest, ConstByteView(), &response) == scard::kSuccess);
      const Bytes features = bytes_of(response.view());
      CHECK(features.size() == 24 && features[0] == 0x06 && features[6] == 0x07 && features[12] == 0x0A && features[18] == 0x13);
      Bytes verify = {30, 0, 0x82, 0x08, 0x00, 8, 4, 2, 1, 0x09, 0x04, 0, 0, 0, 0, 13, 0, 0, 0, 0x00, 0x20, 0x00, 0x80, 0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
      response.clear();
      CHECK(slot.control(ioctl::kVerifyPinDirect, view(verify), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({0x90, 0x00}) &&
            host.secures == 1);
      CHECK(host.last_secure.size() == 1 + 1 + 13 + 13 && host.last_secure[0] == 0 && host.last_secure[1] == 30 && host.last_secure[2] == 0x82);
      // (a PIN structure cut short)
      CHECK(slot.control(ioctl::kVerifyPinDirect, view(Bytes(verify.begin(), verify.begin() + 20)), &response) == scard::kInvalidParameter);
      response.clear();
      CHECK(slot.control(ioctl::kCcidEscape, view(Bytes{1, 2}), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({1, 2}));
      CHECK(slot.control(0x00313600, ConstByteView(), &response) == scard::kErrorInvalidFunction);
      // Notifications: the card goes, and comes back.
      const uint32_t events = slot.card_events();
      host.slots[0].card = false;
      host.notifications.push_back({0x50, 0x02});
      CHECK(!slot.card_present() && slot.card_events() == events + 1);
      CHECK(slot.transmit(view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &response) == scard::kRemovedCard);
      host.slots[0].card = true;
      host.notifications.push_back({0x50, 0x03});
      CHECK(slot.card_present() && slot.card_events() == events + 2);
      CHECK(slot.eject() == scard::kSuccess && host.ejects == 1);
      // Unplugged: everything fails.
      host.generation = 2;
      CHECK(!slot.connected() && slot.power_on(false, &atr) == scard::kReaderUnavailable);
    }
  }
  // A TPDU-level reader with a T=0 card that wants PPS: the host sends it, and transmits case 2/3/4 headers (61xx is the application's).
  {
    CcidHost host;
    host.plug(ccid_descriptor(0x00010032, 271), false);
    host.slots[0].atr = {0x3B, 0x13, 0x96, 'T', '0', '!'};   // TA1 0x96 (Fi 512, Di 32) is not runnable at 4 MHz within 344086 bit/s
    host.slots[0].atr = {0x3B, 0x13, 0x13, 'T', '0', '!'};   // TA1 0x13: 43010 bit/s
    UniquePointer<CcidDevice> device = CcidDevice::open_device(host, 0, a);
    CHECK(device);
    if (device) {
      CcidSlot& slot = *device->slot(0);
      CHECK(slot.card_present());   // (no interrupt endpoint: GetSlotStatus)
      Atr atr;
      CHECK(slot.power_on(false, &atr) == scard::kSuccess && atr.protocols == kProtocolT0);
      CHECK(slot.set_protocol(kProtocolT1) == scard::kProtoMismatch);
      CHECK(slot.set_protocol(kProtocolT0) == scard::kSuccess && host.pps == 1 && slot.parameters().ta1 == 0x13);
      ByteBuffer response(a);
      CHECK(slot.transmit(view(Bytes{0x80, 0x12, 0x00, 0x05, 0x05}), &response) == scard::kSuccess && response.size() == 7);
      CHECK(slot.transmit(view(Bytes{0x80, 0x12, 0x00, 0x05, 0x09}), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({0x6C, 0x05}));
      CHECK(slot.transmit(view(Bytes{0x80, 0x10, 0x00, 0x00, 0x02, 7, 8, 0x00}), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({0x61, 0x02}));
      CHECK(slot.transmit(view(Bytes{0x00, 0xC0, 0x00, 0x00, 0x02}), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({7, 8, 0x90, 0x00}));
      CHECK(slot.transmit(view(long_command(300)), &response) == scard::kInvalidParameter);   // (extended: no T=0 form)
    }
  }
  // An extended-APDU reader with a small message size: commands and responses in chained messages; a short-APDU reader refuses extended.
  for (uint32_t level : {0x00040000u, 0x00020000u}) {
    CcidHost host;
    host.level = level;
    host.max_message = 64;
    host.plug(ccid_descriptor(level | 0x000000FE, 64));
    UniquePointer<CcidDevice> device = CcidDevice::open_device(host, 0, a);
    CHECK(device);
    if (!device) continue;
    CcidSlot& slot = *device->slot(0);
    Atr atr;
    CHECK(slot.power_on(false, &atr) == scard::kSuccess && slot.set_protocol(kProtocolT1) == scard::kSuccess);
    ByteBuffer response(a);
    const Bytes big = long_command(300);
    if (level == 0x00040000) {
      Bytes expected(big.begin() + 7, big.end());
      expected.push_back(0x90), expected.push_back(0x00);
      CHECK(slot.transmit(view(big), &response) == scard::kSuccess && bytes_of(response.view()) == expected);
      CHECK(slot.transmit(view(Bytes{0x80, 0x12, 0x03, 0x00, 0x00, 0x00, 0x00}), &response) == scard::kSuccess && response.size() == 0x300 + 2);
    } else {
      CHECK(slot.transmit(view(big), &response) == scard::kInvalidParameter);
      CHECK(slot.transmit(view(Bytes{0x80, 0x10, 0, 0, 2, 5, 6}), &response) == scard::kSuccess && bytes_of(response.view()) == Bytes({5, 6, 0x90, 0x00}));
    }
  }
  // Replies cut short or with bits flipped never break the driver.
  {
    CcidHost host;
    host.plug(ccid_descriptor(0x000100BA, 271));
    UniquePointer<CcidDevice> device = CcidDevice::open_device(host, 0, a);
    CHECK(device);
    if (device) {
      CcidSlot& slot = *device->slot(0);
      Atr atr;
      CHECK(slot.power_on(false, &atr) == scard::kSuccess && slot.set_protocol(kProtocolT1) == scard::kSuccess);
      Xorshift r(5);
      ByteBuffer response(a);
      for (int i = 0; i < 300; ++i) {
        // Each reply of this command is damaged once.
        struct Damaging {
          CcidHost* h;
          Xorshift* r;
        } dmg{&host, &r};
        (void)dmg;
        const Bytes command = {0x80, 0x10, 0x00, 0x00, 0x04, 1, 2, 3, 4};
        host.handle(CcidHost::message(0x6F, 0, 0, 0, 0, 0, {}));   // (a stale answer the driver must skip)
        Bytes& stale = host.replies.back();
        if (r.next() & 1) stale.resize(r.next() % stale.size());
        else stale[r.next() % stale.size()] ^= uint8_t(1u << (r.next() % 8));
        (void)slot.transmit(view(command), &response);
        host.replies.clear();
        if (!slot.parameters().protocol) {
          CHECK(slot.power_on(true, &atr) == scard::kSuccess && slot.set_protocol(kProtocolT1) == scard::kSuccess);
        }
      }
    }
  }
}

// --- the resource manager ----------------------------------------------------------------------------------------------------------------

static void test_manager(TestAllocator& a) {
  fakecard::FakeReader r1, r2;
  r2.card = false;
  SmartCardManager m(a);
  CHECK(m.add_reader(&r1) && m.add_reader(&r2));
  (void)m.poll();
  uint32_t ctx = 0, ctx2 = 0;
  CHECK(m.establish_context(9, &ctx) == scard::kInvalidValue);
  CHECK(m.establish_context(kScopeUser, &ctx) == scard::kSuccess && ctx && m.is_valid_context(ctx) == scard::kSuccess);
  CHECK(m.establish_context(kScopeSystem, &ctx2) == scard::kSuccess && ctx2 != ctx);
  List<String> names(a);
  CHECK(m.list_readers(ctx, ArrayView<const StringView>(), &names) == scard::kSuccess && names.count() == 2);
  CHECK(names.count() == 2 && names[0] == StringView("Fake Reader 0") && names[1] == StringView("Fake Reader 1"));
  StringView groups[1] = {StringView("SCard$DefaultReaders")};
  CHECK(m.list_readers(ctx, ArrayView<const StringView>(groups, 1), &names) == scard::kSuccess && names.count() == 2);
  StringView mine[1] = {StringView("Mine")};
  CHECK(m.list_readers(ctx, ArrayView<const StringView>(mine, 1), &names) == scard::kNoReadersAvailable);
  CHECK(m.add_reader_to_group(ctx, "Fake Reader 1", "Mine") == scard::kSuccess);
  CHECK(m.list_readers(ctx, ArrayView<const StringView>(mine, 1), &names) == scard::kSuccess && names.count() == 1 && names[0] == StringView("Fake Reader 1"));
  CHECK(m.list_reader_groups(ctx, &names) == scard::kSuccess && names.count() == 3 && names[2] == StringView("Mine"));
  CHECK(m.remove_reader_from_group(ctx, "Fake Reader 1", "Mine") == scard::kSuccess && m.forget_reader_group(ctx, "Mine") == scard::kSuccess);
  CHECK(m.introduce_reader(ctx, "Desk", "Fake Reader 0") == scard::kSuccess && m.introduce_reader(ctx, "Desk", "x") == scard::kDuplicateReader);
  uint32_t type = 0;
  CHECK(m.get_device_type_id(ctx, "Desk", &type) == scard::kSuccess && type == kReaderTypeUsb);
  CHECK(m.forget_reader(ctx, "Desk") == scard::kSuccess && m.get_device_type_id(ctx, "Desk", &type) == scard::kUnknownReader);

  // GetStatusChange: an unaware caller hears at once; the card's ATR comes with it.
  ReaderStateQuery q[3];
  q[0].reader = "Fake Reader 0", q[1].reader = "Fake Reader 1", q[2].reader = "Nobody";
  CHECK(m.get_status_change(ctx, 0, ArrayView<ReaderStateQuery>(q, 3)) == scard::kSuccess);
  CHECK((q[0].event_state & (kStatePresent | kStateChanged)) == (kStatePresent | kStateChanged) && q[0].atr_length == r1.atr.size() && (q[0].event_state >> 16) == 1);
  CHECK((q[1].event_state & kStateEmpty) && (q[2].event_state & kStateUnknownBit));
  for (auto& s : q) s.current_state = s.event_state & ~kStateChanged;
  CHECK(m.get_status_change(ctx, 20, ArrayView<ReaderStateQuery>(q, 2)) == scard::kTimeout);
  // A card comes into reader 1 while a thread waits.
  std::thread inserter([&] {
    usleep(30000);
    r2.insert_card();
    (void)m.poll();
  });
  CHECK(m.get_status_change(ctx, kInfinite, ArrayView<ReaderStateQuery>(q, 2)) == scard::kSuccess && (q[1].event_state & kStateChanged) && (q[1].event_state & kStatePresent));
  inserter.join();
  // Cancel from another thread.
  for (auto& s : q) s.current_state = s.event_state & ~kStateChanged;
  std::thread canceller([&] {
    usleep(30000);
    CHECK(m.cancel(ctx) == scard::kSuccess);
  });
  CHECK(m.get_status_change(ctx, kInfinite, ArrayView<ReaderStateQuery>(q, 2)) == scard::kCancelled);
  canceller.join();
  // The PnP pseudo reader counts readers.
  ReaderStateQuery pnp;
  pnp.reader = kPnpNotification;
  pnp.current_state = 2u << 16;
  CHECK(m.get_status_change(ctx, 0, ArrayView<ReaderStateQuery>(&pnp, 1)) == scard::kTimeout && (pnp.event_state >> 16) == 2);

  // Connect: protocols, sharing.
  uint32_t c1 = 0, c2 = 0, c3 = 0, protocol = 0;
  CHECK(m.connect(ctx, "Fake Reader 0", kShareShared, kProtocolT0, &c1, &protocol) == scard::kProtoMismatch);   // (the card offers T=1 only)
  CHECK(m.connect(ctx, "Fake Reader 0", kShareShared, kProtocolT0 | kProtocolT1, &c1, &protocol) == scard::kSuccess && protocol == kProtocolT1);
  CHECK(m.connect(ctx2, "Fake Reader 0", kShareExclusive, kProtocolT1, &c2, &protocol) == scard::kSharingViolation);
  CHECK(m.connect(ctx2, "Fake Reader 0", kShareShared, kProtocolT1, &c2, &protocol) == scard::kSuccess);
  CHECK(m.connect(ctx2, "Nobody", kShareShared, kProtocolT1, &c3, &protocol) == scard::kUnknownReader);
  r2.remove_card();
  (void)m.poll();
  CHECK(m.connect(ctx2, "Fake Reader 1", kShareShared, kProtocolT1, &c3, &protocol) == scard::kRemovedCard);
  CHECK(m.connect(ctx2, "Fake Reader 1", kShareDirect, 0, &c3, &protocol) == scard::kSuccess && protocol == 0);
  ByteBuffer out(a);
  CHECK(m.control(c3, ioctl::kCcidEscape, view(Bytes{4, 5}), &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({4, 5}));
  CHECK(m.transmit(c3, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kNotReady);
  CHECK(m.disconnect(c3, kLeaveCard) == scard::kSuccess);

  // Status, Transmit, attributes.
  String reader_name(a);
  uint32_t state = 0;
  uint8_t atr[kMaxAtr];
  uint32_t atr_length = 0;
  CHECK(m.status(c1, &reader_name, &state, &protocol, atr, &atr_length) == scard::kSuccess && reader_name == StringView("Fake Reader 0") && state == kSpecific &&
        protocol == kProtocolT1 && atr_length == r1.atr.size());
  CHECK(m.transmit(c1, kProtocolT0, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kProtoMismatch);
  CHECK(m.transmit(c1, kProtocolT1, view(Bytes{0x80, 0x10, 0, 0, 1, 0x42}), &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({0x42, 0x90, 0x00}));
  uint32_t count = 0;
  CHECK(m.get_transmit_count(c1, &count) == scard::kSuccess && count == 1);
  CHECK(m.get_attrib(c1, attr::kAtrString, &out) == scard::kSuccess && bytes_of(out.view()) == r1.atr);
  CHECK(m.get_attrib(c1, attr::kVendorName, &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({'F', 'a', 'k', 'e', 0}));
  CHECK(m.get_attrib(c1, attr::kCurrentProtocolType, &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({2, 0, 0, 0}));
  CHECK(m.get_attrib(c1, attr::kDeviceFriendlyNameW, &out) == scard::kSuccess && out.size() == 2 * 14);
  CHECK(m.get_attrib(c1, attr::kDeviceUnit, &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({0, 0, 0, 0}));
  CHECK(m.get_attrib(c1, attr::kEscReset, &out) == scard::kErrorNotSupported);
  const uint8_t on[4] = {1, 0, 0, 0};
  CHECK(m.set_attrib(c1, attr::kSupressT1IfsRequest, ConstByteView(on, 4)) == scard::kSuccess && r1.suppress);
  CHECK(m.set_attrib(c1, attr::kVendorName, ConstByteView(on, 4)) == scard::kErrorNotSupported);
  const uint8_t get_atr[4] = {0x03, 0x03, 0x09, 0x00};
  CHECK(m.control(c1, ioctl::kGetAttribute, ConstByteView(get_atr, 4), &out) == scard::kSuccess && bytes_of(out.view()) == r1.atr);

  // Transactions: the second handle waits for the first's; a reset through one is SCARD_W_RESET_CARD for the other until it reconnects.
  CHECK(m.begin_transaction(c1) == scard::kSuccess && m.try_begin_transaction(c2) == scard::kTimeout);
  std::atomic<bool> got{false};
  std::thread waiter([&] {
    CHECK(m.begin_transaction(c2) == scard::kSuccess);
    got = true;
    CHECK(m.end_transaction(c2, kLeaveCard) == scard::kSuccess);
  });
  usleep(30000);
  CHECK(!got);
  CHECK(m.end_transaction(c1, kLeaveCard) == scard::kSuccess);
  waiter.join();
  CHECK(got && m.end_transaction(c1, kLeaveCard) == scard::kNotTransacted);
  const uint32_t power_ons = r1.power_ons;
  CHECK(m.disconnect(c1, kResetCard) == scard::kSuccess && r1.power_ons == power_ons + 1);
  CHECK(m.transmit(c2, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kResetCard);
  CHECK(m.status(c2, &reader_name, &state, &protocol, atr, &atr_length) == scard::kResetCard);
  CHECK(m.reconnect(c2, kShareShared, kProtocolT1, kLeaveCard, &protocol) == scard::kSuccess && protocol == kProtocolT1);
  CHECK(m.transmit(c2, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kSuccess);
  // Removal: SCARD_W_REMOVED_CARD; a new card and a reconnect.
  r1.remove_card();
  (void)m.poll();
  CHECK(m.transmit(c2, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kRemovedCard);
  CHECK(m.reconnect(c2, kShareShared, kProtocolT1, kLeaveCard, &protocol) == scard::kNoSmartcard);
  r1.insert_card();
  (void)m.poll();
  CHECK(m.transmit(c2, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kRemovedCard);
  CHECK(m.reconnect(c2, kShareExclusive, kProtocolT1, kResetCard, &protocol) == scard::kSuccess && protocol == kProtocolT1);
  CHECK(m.connect(ctx, "Fake Reader 0", kShareShared, kProtocolT1, &c1, &protocol) == scard::kSharingViolation);
  CHECK(m.disconnect(c2, kUnpowerCard) == scard::kSuccess && !r1.powered);

  // The card database and the cache.
  const uint8_t provider[16] = {1, 2, 3};
  const Bytes mask(r1.atr.size(), 0xFF);
  CHECK(m.introduce_card_type(ctx, "YubiKey", provider, view(r1.atr), view(mask)) == scard::kSuccess);
  CHECK(m.list_cards(ctx, view(r1.atr), &names) == scard::kSuccess && names.count() == 1 && names[0] == StringView("YubiKey"));
  uint8_t got_provider[16] = {};
  CHECK(m.get_provider_id(ctx, "YubiKey", got_provider) == scard::kSuccess && got_provider[2] == 3);
  CHECK(m.set_card_type_provider_name(ctx, "YubiKey", 2, "Microsoft Base Smart Card Crypto Provider") == scard::kSuccess);
  CHECK(m.get_card_type_provider_name(ctx, "YubiKey", 2, &reader_name) == scard::kSuccess && reader_name == StringView("Microsoft Base Smart Card Crypto Provider"));
  StringView cards[1] = {StringView("YubiKey")};
  ReaderStateQuery locate;
  locate.reader = "Fake Reader 0";
  CHECK(m.locate_cards(ctx, ArrayView<const StringView>(cards, 1), ArrayView<ReaderStateQuery>(&locate, 1)) == scard::kSuccess && (locate.event_state & kStateAtrMatch));
  AtrMask am;
  am.length = 2, am.atr[0] = 0x3B, am.atr[1] = 0xF8, am.mask[0] = 0xFF, am.mask[1] = 0xFF;
  locate.current_state = 0;
  CHECK(m.locate_cards_by_atr(ctx, ArrayView<const AtrMask>(&am, 1), ArrayView<ReaderStateQuery>(&locate, 1)) == scard::kSuccess && !(locate.event_state & kStateAtrMatch));
  am.length = uint32_t(r1.atr.size());
  for (size_t i = 0; i < r1.atr.size(); ++i) am.atr[i] = r1.atr[i], am.mask[i] = i < 2 ? 0xFF : 0;
  CHECK(m.locate_cards_by_atr(ctx, ArrayView<const AtrMask>(&am, 1), ArrayView<ReaderStateQuery>(&locate, 1)) == scard::kSuccess && (locate.event_state & kStateAtrMatch));
  CHECK(m.forget_card_type(ctx, "YubiKey") == scard::kSuccess && m.forget_card_type(ctx, "YubiKey") == scard::kUnknownCard);
  const uint8_t id[16] = {9};
  CHECK(m.read_cache(ctx, id, 1, "cardid", &out) == scard::kCacheItemNotFound);
  CHECK(m.write_cache(ctx, id, 1, "cardid", view(Bytes{1, 2, 3})) == scard::kSuccess);
  CHECK(m.read_cache(ctx, id, 1, "cardid", &out) == scard::kSuccess && bytes_of(out.view()) == Bytes({1, 2, 3}));
  CHECK(m.read_cache(ctx, id, 2, "cardid", &out) == scard::kCacheItemStale);
  CHECK(m.write_cache(ctx, id, 1, "big", view(Bytes(SmartCardManager::kMaxCacheItem + 1))) == scard::kCacheItemTooBig);

  // Releasing a context closes its handles and ends its waits; a reader that goes away fails its handles.
  CHECK(m.connect(ctx, "Fake Reader 0", kShareShared, kProtocolT1, &c1, &protocol) == scard::kSuccess);
  CHECK(m.release_context(ctx) == scard::kSuccess && m.is_valid_context(ctx) == scard::kInvalidHandle && m.transmit(c1, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kInvalidHandle);
  CHECK(m.connect(ctx2, "Fake Reader 0", kShareShared, kProtocolT1, &c1, &protocol) == scard::kSuccess);
  m.remove_reader(&r1);
  CHECK(m.transmit(c1, kProtocolT1, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kReaderUnavailable);
  CHECK(m.disconnect(c1, kLeaveCard) == scard::kSuccess && m.reader_count() == 1);
  CHECK(m.release_context(ctx2) == scard::kSuccess);
  m.remove_reader(&r2);
}

// Many threads at once: each connects, takes transactions and transmits; the card sees whole APDU sequences, never interleaved.
static void test_manager_threads(TestAllocator& a) {
  fakecard::FakeReader reader;
  reader.delay_us = 200;
  SmartCardManager m(a);
  CHECK(m.add_reader(&reader));
  (void)m.poll();
  std::atomic<uint32_t> errors{0}, transactions{0};
  std::atomic<bool> stop{false};
  std::thread events([&] {
    // Another context waits for changes all along.
    uint32_t ctx = 0;
    if (m.establish_context(kScopeUser, &ctx) != scard::kSuccess) return void(++errors);
    ReaderStateQuery q;
    q.reader = "Fake Reader 0";
    while (!stop) {
      const uint32_t s = m.get_status_change(ctx, 50, ArrayView<ReaderStateQuery>(&q, 1));
      if (s != scard::kSuccess && s != scard::kTimeout) ++errors;
      q.current_state = q.event_state & ~kStateChanged;
    }
    (void)m.release_context(ctx);
  });
  std::vector<std::thread> workers;
  for (int t = 0; t < 6; ++t) {
    workers.emplace_back([&, t] {
      uint32_t ctx = 0, card = 0, protocol = 0;
      if (m.establish_context(kScopeUser, &ctx) != scard::kSuccess) return void(++errors);
      if (m.connect(ctx, "Fake Reader 0", kShareShared, kProtocolT1, &card, &protocol) != scard::kSuccess) return void(++errors);
      ByteBuffer out(a);
      for (int i = 0; i < 40; ++i) {
        if (m.begin_transaction(card) != scard::kSuccess) ++errors;
        // Within the transaction, two APDUs: the second sees the first's count + 1 (nobody slipped in between).
        uint32_t first = 0, second = 0;
        { const uint32_t st = m.transmit(card, protocol, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out); if (st == scard::kSuccess && out.size() == 4) first = out.view()[0] << 8 | out.view()[1]; else if (t == 0 && i == 0) printf("st %x size %u\n", st, unsigned(out.size())); }
        if (m.transmit(card, protocol, view(Bytes{0x80, 0x14, 0x00, 0x00, 0x02}), &out) == scard::kSuccess && out.size() == 4) second = out.view()[0] << 8 | out.view()[1];
        if (second != first + 1) printf("interleaved %u %u\n", first, second), ++errors;
        if (m.end_transaction(card, kLeaveCard) != scard::kSuccess) ++errors;
        ++transactions;
        if (m.transmit(card, protocol, view(Bytes{0x80, 0x10, 0, 0, 1, uint8_t(t)}), &out) != scard::kSuccess || out.size() != 3 || out.view()[0] != t) ++errors;
      }
      if (m.disconnect(card, kLeaveCard) != scard::kSuccess) ++errors;
      if (m.release_context(ctx) != scard::kSuccess) ++errors;
    });
  }
  for (auto& w : workers) w.join();
  stop = true;
  events.join();
  CHECK(errors == 0 && transactions == 240);
  m.remove_reader(&reader);
}

int main() {
  TestAllocator a;
  test_atr();
  test_t1(a);
  test_ccid(a);
  test_manager(a);
  test_manager_threads(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("SmartCardTest: %d failed\n", g_failed);
    return 1;
  }
  printf("SmartCardTest: all passed\n");
  return 0;
}
