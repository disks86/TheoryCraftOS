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

// HDCP 1.4 (document 12.14, 12.14.1, 12.14.2) against a cipher model (An capture, R0, Ri match against an expected R0', the SHA-1
// engine's ready/complete/V-match handshake with every text write recorded with its mode, MST stream bits) and receivers over DPCD
// (with the 15-byte KSV FIFO window) and the HDMI DDC: the unit tables, availability, line rekeying per version, the key load (by
// HDCP_KEY_CONF, by pcode, failing five times), the authentication with its byte orders and the 300 ms R0' wait, each refusal
// (capability, BKSV, revocation, R0, Ri three times), the repeater part (KSV FIFO time-out, topology, revocation, the SHA-1 word
// stream for each leftover byte count worked by hand), the link check, the Kaby Lake signalling toggle, MST streams and the disable.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklHdcp.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using hardware::II2cBus;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_of(Platform platform, uint8_t version, uint8_t release = 0, Stepping stepping = step('B', 0)) {
  DisplayInfo info;
  info.platform = platform;
  info.version = version;
  info.release = release;
  info.stepping = stepping;
  info.pipe_mask = 0xF;
  info.transcoder_mask = version >= 14 ? 0x0F : 0x1F;
  info.port_mask = 0x1FF;
  info.has_hdcp = true;
  return info;
}

const uint8_t kBksv[5] = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F};       // 20 ones
const uint8_t kKsv2[5] = {0xFF, 0xFF, 0x00, 0x00, 0x00};       // 16 ones: invalid
const uint8_t kDev[3][5] = {{0xF0, 0xF0, 0xF0, 0xF0, 0xF0}, {0x33, 0x33, 0x33, 0x33, 0x33}, {0x55, 0x55, 0x55, 0x55, 0x55}};

struct FixedRandom final : IHdcpRandom {
  uint32_t n = 0x1000;
  uint32_t random32() override { return n++; }
};

// The cipher and SHA-1 model of one unit (12.14.1).
struct Cipher {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  uint32_t base = 0;
  uint32_t expected_r0 = 0x4321;
  bool keys_fail = false, an_stuck = false, r0_stuck = false, v_match = true, sha_stuck = false, stream_stuck = false;
  uint32_t key_loads = 0;
  struct ShaWrite {
    uint32_t mode, value;
  };
  std::vector<ShaWrite> sha;
  uint64_t an_time = 0, rprime_time = 0;

  explicit Cipher(uint32_t unit_base) : base(unit_base) {
    r.define(kHdcpKeyConf).on_write([this](uint64_t v) {
      if (v & hdcpreg::kKeyConfLoad) {
        ++key_loads;
        r.poke(kHdcpKeyStatus, keys_fail ? hdcpreg::kKeyLoadDone : (hdcpreg::kKeyLoadDone | hdcpreg::kKeyLoadOk));
      }
    });
    r.define(kHdcpKeyStatus).write_one_to_clear(0xE3);
    r.poke(kHdcpAksvLo, 0x44332211u);
    r.poke(kHdcpAksvHi, 0x55u);
    r.poke(base + hdcpreg::kAnLo, 0xA3A2A1A0u);
    r.poke(base + hdcpreg::kAnHi, 0xA7A6A5A4u);
    r.define(base + hdcpreg::kConf).on_write([this](uint64_t v) {
      if (v == hdcpreg::kConfCaptureAn && !an_stuck) r.poke_bits(base + hdcpreg::kStatus, hdcpreg::kStatusAnReady);
      if (v == hdcpreg::kConfAuthEncrypt && !r0_stuck) r.poke_bits(base + hdcpreg::kStatus, hdcpreg::kStatusR0Ready | hdcpreg::kStatusCipher);
      if (v == 0) r.poke(base + hdcpreg::kStatus, 0);
    });
    r.define(base + hdcpreg::kRPrime).on_write([this](uint64_t v) {
      rprime_time = time.now_us();
      if (v == expected_r0)
        r.poke_bits(base + hdcpreg::kStatus, hdcpreg::kStatusRiMatch | hdcpreg::kStatusAuth | hdcpreg::kStatusEnc);
      else
        r.poke_bits(base + hdcpreg::kStatus, 0, hdcpreg::kStatusRiMatch);
    });
    r.define(kHdcpShaText).on_write([this](uint64_t v) {
      sha.push_back({uint32_t(r.peek(kHdcpRepCtl) & 0xE), uint32_t(v)});
      if (!sha_stuck) r.poke_bits(kHdcpRepCtl, hdcpreg::kRepShaReady);
    });
    r.define(kHdcpRepCtl).on_write([this](uint64_t v) {
      uint64_t s = v & ~uint64_t(hdcpreg::kRepShaComplete | hdcpreg::kRepVMatch);
      if ((v & 0xE) == hdcpreg::kCompleteHash && !sha_stuck) s |= hdcpreg::kRepShaComplete | (v_match ? hdcpreg::kRepVMatch : 0u);
      r.poke(kHdcpRepCtl, s);
    });
    for (uint8_t t = 0; t < 4; ++t) {
      const uint32_t func = 0x60400u + 0x1000u * t;
      r.define(func).on_write([this, t](uint64_t v) {
        if (stream_stuck) return;
        if (v & hdcpreg::kDdiFuncHdcpSelect) r.poke_bits(base + hdcpreg::kStatus, 1u << (31 - t));
        else r.poke_bits(base + hdcpreg::kStatus, 0, 1u << (31 - t));
      });
    }
  }
};

// A DP receiver: the DPCD sink with the KSV FIFO window advancing on each read.
struct DpReceiver final : hardware::IDpcdAux {
  FakeIntelDisplaySklDpSink dpcd;
  std::vector<uint8_t> fifo;
  uint32_t fifo_at = 0, fifo_reads = 0;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address == hdcp1dp::kKsvFifo) {
      ++fifo_reads;
      for (uint64_t i = 0; i < out.size(); ++i) out[i] = fifo_at < fifo.size() ? fifo[fifo_at++] : 0;
      return true;
    }
    return dpcd.dpcd_read(address, out);
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return dpcd.dpcd_write(address, data); }
};

void receiver_basics(DpReceiver& rx, uint16_t r0) {
  rx.dpcd.dpcd[hdcp1dp::kBcaps] = hdcp1dp::kBcapsCapable;
  memcpy(&rx.dpcd.dpcd[hdcp1dp::kBksv], kBksv, 5);
  rx.dpcd.dpcd[hdcp1dp::kRiPrime] = uint8_t(r0), rx.dpcd.dpcd[hdcp1dp::kRiPrime + 1] = uint8_t(r0 >> 8);
}

// An HDMI receiver on the DDC at 0x3A.
struct HdmiReceiver final : II2cBus {
  uint8_t regs[256] = {};
  std::vector<uint8_t> fifo;
  std::vector<std::vector<uint8_t>> writes;
  bool fail = false;
  bool transfer(ArrayView<Message> messages) override {
    if (fail) return false;
    uint8_t offset = 0;
    for (const Message& m : messages) {
      if (m.address != hdcp1hdmi::kAddress) return false;
      if (!m.read) {
        if (m.data.size() == 0) return false;
        offset = m.data[0];
        std::vector<uint8_t> w;
        for (uint64_t i = 0; i < m.data.size(); ++i) w.push_back(m.data[i]);
        if (m.data.size() > 1) writes.push_back(w);
        for (uint64_t i = 1; i < m.data.size(); ++i) regs[uint8_t(offset + i - 1)] = m.data[i];
      } else {
        for (uint64_t i = 0; i < m.data.size(); ++i)
          m.data[i] = offset == hdcp1hdmi::kKsvFifo ? (i < fifo.size() ? fifo[i] : 0) : regs[uint8_t(offset + i)];
      }
    }
    return true;
  }
};

// ------------------------------------------------------------------ tables
void test_tables() {
  const DisplayInfo skl = info_of(Platform::Skylake, 9), tgl = info_of(Platform::TigerLake, 12);
  HdcpUnit u;
  CHECK(hdcp_unit(skl, kPortA, 0, &u) && u.base == 0x66800 && u.repeater_bit == 1u << 29 && u.m0_select == 2u << 20);
  CHECK(hdcp_unit(skl, kPortE, 0, &u) && u.base == 0x66A00 && u.repeater_bit == 1u << 25 && u.m0_select == 6u << 20);
  CHECK(hdcp_unit(skl, kPortF, 0, &u) && u.base == 0x66900 && u.repeater_bit == 1u << 26 && u.m0_select == 5u << 20);
  CHECK(!hdcp_unit(skl, kPortG, 0, &u));
  CHECK(hdcp_unit(tgl, kPortB, kTranscoderC, &u) && u.base == 0x66600 && u.repeater_bit == 1u << 29 && u.m0_select == 3u << 20);
  CHECK(!hdcp_unit(tgl, kPortB, kTranscoderEdp, &u));
  CHECK(hdcp_available(skl, kPortD, false) && !hdcp_available(skl, kPortE, false) && !hdcp_available(skl, kPortA, true));
  CHECK(hdcp_available(tgl, kPortE, false));
  DisplayInfo fused = tgl;
  fused.has_hdcp = false;
  CHECK(!hdcp_available(fused, kPortB, false));
  CHECK(!hdcp2_available(skl, kPortB, false) && hdcp2_available(info_of(Platform::KabyLake, 9), kPortB, false));
  CHECK(hdcp2_available(info_of(Platform::GeminiLake, 10), kPortB, false));
  uint8_t k[5] = {0x0F, 0x0F, 0x0F, 0x0F, 0x0F};
  CHECK(hdcp_ksv_valid(k));
  k[4] = 0x1F;
  CHECK(!hdcp_ksv_valid(k));
  const uint8_t binfo[2] = {0x83, 0x0A};
  const HdcpTopology t = hdcp_topology(binfo);
  CHECK(t.device_count == 3 && t.max_devices_exceeded && t.depth == 2 && t.max_cascade_exceeded);

  // Line rekeying controls per version (HDMI only).
  struct Case {
    DisplayInfo info;
    uint32_t offset, bit;
  } cases[] = {
      {info_of(Platform::PantherLake, 30), 0x60400, 1u << 15},
      {info_of(Platform::Battlemage, 14, 1, step('B', 0)), 0x60400, 1u << 12},
      {info_of(Platform::LunarLake, 20, 0, step('B', 0)), 0x60400, 1u << 12},
      {info_of(Platform::MeteorLake, 14, 0, step('D', 0)), 0x604E0, 1u << 0},
  };
  for (const Case& c : cases) {
    RegisterModel r("display", 0x200000);
    hdcp_set_line_rekeying(r, c.info, kTranscoderA, true, true);
    CHECK(r.peek(c.offset) == c.bit);
    hdcp_set_line_rekeying(r, c.info, kTranscoderA, true, false);
    CHECK(r.peek(c.offset) == 0);
    hdcp_set_line_rekeying(r, c.info, kTranscoderA, false, true);   // DP: nothing
    CHECK(r.peek(c.offset) == 0);
  }
  for (const DisplayInfo& none : {info_of(Platform::MeteorLake, 14, 0, step('C', 0)), info_of(Platform::LunarLake, 20, 0, step('A', 0)),
                                  info_of(Platform::TigerLake, 12)}) {
    RegisterModel r("display", 0x200000);
    hdcp_set_line_rekeying(r, none, kTranscoderA, true, true);
    CHECK(r.write_count() == 0);
  }
}

// ------------------------------------------------------------------ keys
void test_keys() {
  {
    Cipher m(0x66500);
    FixedRandom rnd;
    IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::TigerLake, 12), nullptr, rnd);
    m.r.poke(kHdcpKeyStatus, hdcpreg::kKeyLoadDone | hdcpreg::kKeyLoadOk);
    CHECK(h.load_keys() == HdcpStatus::Ok && m.key_loads == 0);
    CHECK(m.r.writes_to(kHdcpKeyConf) == std::vector<uint64_t>{hdcpreg::kKeyConfSendAksv});
    m.r.poke(kHdcpKeyStatus, 0);
    CHECK(h.load_keys() == HdcpStatus::Ok && m.key_loads == 1);
    // Done but not OK, five times: clear keys and the status after each.
    m.r.poke(kHdcpKeyStatus, 0);
    m.keys_fail = true;
    const uint64_t before = m.r.writes_to(kHdcpKeyStatus).size();
    CHECK(h.load_keys() == HdcpStatus::KeysFailed && m.key_loads == 6);
    CHECK(m.r.writes_to(kHdcpKeyStatus).size() == before + 5);
    CHECK(m.r.writes_to(kHdcpKeyConf).back() == hdcpreg::kKeyConfClearKeys);
    m.r.set_dead(true);
    CHECK(h.load_keys() == HdcpStatus::DeviceNotAnswering);
  }
  {
    // Skylake: through the pcode mailbox (command 5, data 1).
    Cipher m(0x66500);
    FixedRandom rnd;
    std::vector<uint32_t> commands;
    m.r.define(IntelDisplaySklPcode::kMailbox).on_write([&](uint64_t v) {
      if (!(v & (1u << 31))) return;
      commands.push_back(uint32_t(v) & 0xFF);
      if ((v & 0xFF) == 5 && m.r.peek(IntelDisplaySklPcode::kData0) == 1)
        m.r.poke(kHdcpKeyStatus, hdcpreg::kKeyLoadDone | hdcpreg::kKeyLoadOk);
      m.r.poke(IntelDisplaySklPcode::kMailbox, uint32_t(v) & ~(1u << 31) & ~0xFFu);
    });
    IntelDisplaySklPcode pcode(m.r, m.time);
    IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::Skylake, 9), &pcode, rnd);
    CHECK(h.load_keys() == HdcpStatus::Ok && commands == std::vector<uint32_t>{5} && m.key_loads == 0);
    IntelDisplaySklHdcp no_pcode(m.r, m.time, info_of(Platform::Skylake, 9), nullptr, rnd);
    m.r.poke(kHdcpKeyStatus, 0);
    CHECK(no_pcode.load_keys() == HdcpStatus::KeysFailed);
    // Broxton loads through HDCP_KEY_CONF.
    IntelDisplaySklHdcp bxt(m.r, m.time, info_of(Platform::Broxton, 9), nullptr, rnd);
    CHECK(bxt.load_keys() == HdcpStatus::Ok && m.key_loads == 1);
  }
}

// ------------------------------------------------------------------ authentication over DP
HdcpLink dp_link(uint8_t port, uint8_t transcoder) {
  HdcpLink l;
  l.port = port, l.transcoder = transcoder;
  return l;
}

void test_dp_auth() {
  Cipher m(0x66400);   // Tiger Lake transcoder A
  FixedRandom rnd;
  IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::TigerLake, 12), nullptr, rnd);
  DpReceiver rx;
  receiver_basics(rx, 0x4321);
  IntelDisplaySklHdcpDpSink sink(rx);
  const HdcpLink link = dp_link(kPortB, kTranscoderA);
  CHECK(h.enable(link, sink) == HdcpStatus::Ok && h.enabled(link));
  // An seeded twice, captured; An and AKSV to the sink little-endian; BKSV into the unit.
  CHECK(m.r.writes_to(0x66404) == (std::vector<uint64_t>{0x1000, 0x1001}));
  CHECK(rx.dpcd.writes_to(hdcp1dp::kAn) == std::vector<uint8_t>{0xA0} && rx.dpcd.dpcd[hdcp1dp::kAn + 7] == 0xA7);
  CHECK(rx.dpcd.dpcd[hdcp1dp::kAksv] == 0x11 && rx.dpcd.dpcd[hdcp1dp::kAksv + 4] == 0x55);
  CHECK(rx.dpcd.log.size() == 13 && rx.dpcd.log.front().address == hdcp1dp::kAn && rx.dpcd.log.back().address == hdcp1dp::kAksv + 4);
  CHECK(m.r.peek(0x66410) == 0x0F0F0F0Fu && m.r.peek(0x66414) == 0x0F);
  CHECK(m.r.wrote_in_order({{0x66400, 1}, {0x66410, 0x0F0F0F0Fu}, {0x66400, 3}, {0x66418, 0x4321}}));
  CHECK(m.rprime_time >= 300'000);   // R0' read 300 ms after An
  CHECK(m.r.peek(kHdcpRepCtl) == 0);  // not a repeater
  CHECK(m.r.writes_to(0x60400).empty());   // DP: no signalling bit
  // Link check: fine; then the sink asks for reauthentication; then the cipher stops.
  CHECK(h.check_link(link, sink) == HdcpStatus::Ok);
  rx.dpcd.dpcd[hdcp1dp::kBstatus] = hdcp1dp::kBstatusReauth;
  CHECK(h.check_link(link, sink) == HdcpStatus::LinkFailed);
  rx.dpcd.dpcd[hdcp1dp::kBstatus] = 0;
  m.r.poke_bits(0x6641C, 0, hdcpreg::kStatusEnc);
  CHECK(h.check_link(link, sink) == HdcpStatus::LinkFailed);
  // Disable.
  CHECK(h.disable(link) == HdcpStatus::Ok && !h.enabled(link) && m.r.peek(0x66400) == 0);
  CHECK(h.disable(link) == HdcpStatus::NotEnabled && h.check_link(link, sink) == HdcpStatus::NotEnabled);

  // Refusals: each leaves the unit off.
  rx.dpcd.dpcd[hdcp1dp::kBcaps] = 0;
  CHECK(h.enable(link, sink) == HdcpStatus::NotCapable && !h.enabled(link));
  receiver_basics(rx, 0x4321);
  memcpy(&rx.dpcd.dpcd[hdcp1dp::kBksv], kKsv2, 5);
  CHECK(h.enable(link, sink) == HdcpStatus::BadKsv && !h.enabled(link) && m.r.peek(0x66400) == 0);
  receiver_basics(rx, 0x4321);
  const HdcpKsv revoked_list[1] = {{0x0F, 0x0F, 0x0F, 0x0F, 0x0F}};
  HdcpLink rl = link;
  rl.revoked = ArrayView<const HdcpKsv>(revoked_list);
  CHECK(h.enable(rl, sink) == HdcpStatus::Revoked);
  receiver_basics(rx, 0x1111);   // the wrong R0': three tries
  const uint64_t n = m.r.writes_to(0x66418).size();
  CHECK(h.enable(link, sink) == HdcpStatus::RiMismatch && m.r.writes_to(0x66418).size() == n + 3);
  receiver_basics(rx, 0x4321);
  m.r0_stuck = true;
  CHECK(h.enable(link, sink) == HdcpStatus::R0Timeout);
  m.r0_stuck = false;
  m.an_stuck = true;
  m.r.poke(0x6641C, 0);
  CHECK(h.enable(link, sink) == HdcpStatus::AnTimeout);
  m.an_stuck = false;
  rx.dpcd.fail_read = hdcp1dp::kBksv;
  CHECK(h.enable(link, sink) == HdcpStatus::AuxFailed && !h.enabled(link));
  rx.dpcd.fail_read = 0xFFFFFFFF;
  // Not available: eDP, a fused part.
  HdcpLink edp = link;
  edp.edp = true;
  CHECK(h.enable(edp, sink) == HdcpStatus::NotAvailable);
  CHECK(h.enable(dp_link(kPortB, kTranscoderEdp), sink) == HdcpStatus::NoSuchUnit);
}

// ------------------------------------------------------------------ the repeater and SHA-1
void test_sha_tails() {
  Cipher m(0x66500);
  FixedRandom rnd;
  IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::Skylake, 9), nullptr, rnd);
  HdcpUnit u;
  CHECK(hdcp_unit(info_of(Platform::Skylake, 9), kPortB, 0, &u));
  const uint8_t binfo[2] = {0xB0, 0xB1};
  const uint32_t v[5] = {1, 2, 3, 4, 5};
  using hdcpreg::kText0, hdcpreg::kText8, hdcpreg::kText16, hdcpreg::kText24, hdcpreg::kText32;
  auto run = [&](uint32_t devices) {
    m.sha.clear();
    uint8_t list[15] = {};
    for (uint32_t i = 0; i < devices * 5; ++i) list[i] = uint8_t(0x10 + i);
    return h.verify_v_prime(u, ConstByteView(list).first(devices * 5u), binfo, v);
  };
  auto check_tail = [&](std::vector<Cipher::ShaWrite> head, uint32_t length_bits) {
    CHECK(m.sha.size() == 16);   // one 64-byte block
    for (uint32_t i = 0; i < head.size(); ++i) CHECK(m.sha[i].mode == head[i].mode && m.sha[i].value == head[i].value);
    for (uint32_t i = uint32_t(head.size()); i < 15; ++i) CHECK(m.sha[i].mode == kText32 && m.sha[i].value == 0);
    CHECK(m.sha[15].mode == kText32 && m.sha[15].value == length_bits);
  };
  // 1 device: 5 bytes = one word + 1 left over.
  CHECK(run(1) == HdcpStatus::Ok);
  check_tail({{kText32, 0x10111213}, {kText24, 0x14B0B1}, {kText0, 0}, {kText8, 0}}, (5 + 10) * 8);
  // 2 devices: 10 bytes = two words + 2.
  CHECK(run(2) == HdcpStatus::Ok);
  check_tail({{kText32, 0x10111213}, {kText32, 0x14151617}, {kText32, 0x1819B0B1}, {kText0, 0}, {kText0, 0}, {kText32, 0x80000000}},
             (10 + 10) * 8);
  // 3 devices: 15 bytes = three words + 3.
  CHECK(run(3) == HdcpStatus::Ok);
  check_tail({{kText32, 0x10111213},
              {kText32, 0x14151617},
              {kText32, 0x18191A1B},
              {kText32, 0x1C1D1EB0},
              {kText8, 0xB1},
              {kText0, 0},
              {kText24, 0}},
             (15 + 10) * 8);
  // V' into the five registers; REP_CTL carries the unit's repeater bit and M0 select, and ends in "complete hash" with V match.
  CHECK(m.r.peek(kHdcpShaVPrime0) == 1 && m.r.peek(kHdcpShaVPrime0 + 16) == 5);
  CHECK((m.r.peek(kHdcpRepCtl) & (u.repeater_bit | u.m0_select | 0xEu)) == (u.repeater_bit | u.m0_select | hdcpreg::kCompleteHash));
  // 4 devices: 20 bytes = five words, nothing left: 16 bits of text + 16 of M0, 32 of M0, 16 of M0.
  {
    m.sha.clear();
    uint8_t list[20] = {};
    for (uint32_t i = 0; i < 20; ++i) list[i] = uint8_t(i);
    CHECK(h.verify_v_prime(u, ConstByteView(list), binfo, v) == HdcpStatus::Ok);
    CHECK(m.sha.size() == 16 && m.sha[5].mode == kText16 && m.sha[5].value == 0xB0B1 && m.sha[6].mode == kText0 &&
          m.sha[7].mode == kText16 && m.sha[15].value == (20 + 10) * 8);
  }
  // 13 devices (65 bytes): the control register is written again after 64 bytes, and the tail spills into a second block.
  {
    m.sha.clear();
    uint8_t list[65] = {};
    const uint64_t rep_writes = m.r.writes_to(kHdcpRepCtl).size();
    CHECK(h.verify_v_prime(u, ConstByteView(list), binfo, v) == HdcpStatus::Ok);
    CHECK(m.sha.size() == 32 && m.sha[31].value == (65 + 10) * 8);
    // initial + after 64 bytes + 3 tail modes + padding mode + complete
    CHECK(m.r.writes_to(kHdcpRepCtl).size() == rep_writes + 1 + 1 + 3 + 1 + 1);
  }
  // Another unit's repeater bit is kept.
  m.r.poke(kHdcpRepCtl, 1u << 29);
  CHECK(run(1) == HdcpStatus::Ok && (m.r.peek(kHdcpRepCtl) & (1u << 29)));
  // Failures.
  m.v_match = false;
  CHECK(run(1) == HdcpStatus::VMismatch);
  m.v_match = true;
  m.sha_stuck = true;
  m.r.poke(kHdcpRepCtl, 0);
  CHECK(run(1) == HdcpStatus::ShaTimeout);
  m.sha_stuck = false;
  CHECK(h.verify_v_prime(u, ConstByteView(), binfo, v) == HdcpStatus::BadMessage);
}

void test_repeater() {
  Cipher m(0x66500);   // Skylake DDI B
  FixedRandom rnd;
  IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::Broxton, 9), nullptr, rnd);
  DpReceiver rx;
  receiver_basics(rx, 0x4321);
  rx.dpcd.dpcd[hdcp1dp::kBcaps] = hdcp1dp::kBcapsCapable | hdcp1dp::kBcapsRepeater;
  rx.dpcd.dpcd[hdcp1dp::kBinfo] = 3, rx.dpcd.dpcd[hdcp1dp::kBinfo + 1] = 1;
  for (const auto& d : kDev)
    for (uint8_t b : d) rx.fifo.push_back(b);
  for (uint32_t i = 0; i < 20; ++i) rx.dpcd.dpcd[hdcp1dp::kVPrime + i] = uint8_t(i);
  IntelDisplaySklHdcpDpSink sink(rx);
  const HdcpLink link = dp_link(kPortB, 0);
  // The KSV list becomes ready after 1.2 s.
  m.time.at(1'200'000, [&] { rx.dpcd.dpcd[hdcp1dp::kBstatus] = hdcp1dp::kBstatusReady; });
  CHECK(h.enable(link, sink) == HdcpStatus::Ok);
  CHECK(rx.fifo_reads == 1 && m.sha.size() == 16 && m.sha[0].value == 0xF0F0F0F0u);
  CHECK(m.r.peek(kHdcpShaVPrime0) == 0x03020100u && m.r.peek(kHdcpShaVPrime0 + 16) == 0x13121110u);
  CHECK(m.r.peek(kHdcpRepCtl) & (1u << 30));   // DDI B repeater bit
  CHECK(h.disable(link) == HdcpStatus::Ok && !(m.r.peek(kHdcpRepCtl) & (1u << 30)) && !(m.r.peek(kHdcpRepCtl) & (7u << 20)));

  // V' mismatching three times.
  rx.fifo_at = 0;
  m.v_match = false;
  m.sha.clear();
  CHECK(h.enable(link, sink) == HdcpStatus::VMismatch && m.sha.size() == 48 && !h.enabled(link));
  m.v_match = true;
  // A revoked downstream device.
  rx.fifo_at = 0;
  const HdcpKsv revoked_list[1] = {{0x33, 0x33, 0x33, 0x33, 0x33}};
  HdcpLink rl = link;
  rl.revoked = ArrayView<const HdcpKsv>(revoked_list);
  CHECK(h.enable(rl, sink) == HdcpStatus::Revoked);
  // Topology.
  rx.fifo_at = 0;
  rx.dpcd.dpcd[hdcp1dp::kBinfo] = 0x80 | 3;
  CHECK(h.enable(link, sink) == HdcpStatus::TopologyExceeded);
  rx.dpcd.dpcd[hdcp1dp::kBinfo] = 3, rx.dpcd.dpcd[hdcp1dp::kBinfo + 1] = 0x08;
  CHECK(h.enable(link, sink) == HdcpStatus::TopologyExceeded);
  rx.dpcd.dpcd[hdcp1dp::kBinfo] = 0, rx.dpcd.dpcd[hdcp1dp::kBinfo + 1] = 0;
  CHECK(h.enable(link, sink) == HdcpStatus::NoDownstream);
  // Never ready: 5 s.
  rx.dpcd.dpcd[hdcp1dp::kBstatus] = 0;
  const uint64_t t0 = m.time.now_us();
  CHECK(h.enable(link, sink) == HdcpStatus::KsvFifoTimeout && m.time.now_us() - t0 >= 5'000'000);
  // The DP FIFO is read 15 bytes at a time: 4 devices take two reads.
  DpReceiver big;
  for (uint32_t i = 0; i < 20; ++i) big.fifo.push_back(uint8_t(i));
  IntelDisplaySklHdcpDpSink big_sink(big);
  uint8_t out[20] = {};
  CHECK(big_sink.read_ksv_fifo(ByteView(out)) && big.fifo_reads == 2 && out[19] == 19);
}

// ------------------------------------------------------------------ HDMI, Kaby Lake, MST
void test_hdmi() {
  Cipher m(0x66500);
  FixedRandom rnd;
  const DisplayInfo kbl = info_of(Platform::KabyLake, 9);
  // PIPEDSL of pipe A: outside the window at first, then inside.
  uint32_t line = 0;
  m.r.define(0x70000).on_read([&](uint64_t) -> uint64_t { return (line += 37) % 1125; });
  m.r.poke(kHdcpKeyStatus, hdcpreg::kKeyLoadDone | hdcpreg::kKeyLoadOk);
  IntelDisplaySklHdcp h(m.r, m.time, kbl, nullptr, rnd);
  HdmiReceiver rx;
  memcpy(&rx.regs[hdcp1hdmi::kBksv], kBksv, 5);
  rx.regs[hdcp1hdmi::kRiPrime] = 0x21, rx.regs[hdcp1hdmi::kRiPrime + 1] = 0x43;
  IntelDisplaySklHdcpHdmiSink sink(rx);
  HdcpLink link = dp_link(kPortB, kTranscoderA);
  link.hdmi = true;
  CHECK(h.enable(link, sink) == HdcpStatus::Ok);
  // An then AKSV over the DDC.
  CHECK(rx.writes.size() == 2 && rx.writes[0][0] == hdcp1hdmi::kAn && rx.writes[0].size() == 9 && rx.writes[1][0] == hdcp1hdmi::kAksv &&
        rx.writes[1][1] == 0x11);
  // Signalling: set, then (Kaby Lake, PIPEDSL in 100..200) off and on again.
  CHECK(m.r.writes_to(0x60400) == (std::vector<uint64_t>{1u << 9, 0, 1u << 9}));
  CHECK(h.check_link(link, sink) == HdcpStatus::Ok);
  rx.regs[hdcp1hdmi::kRiPrime] = 0x99;
  CHECK(h.check_link(link, sink) == HdcpStatus::LinkFailed);
  rx.fail = true;
  CHECK(h.check_link(link, sink) == HdcpStatus::AuxFailed);
  rx.fail = false;
  const uint64_t t0 = m.time.now_us();
  CHECK(h.disable(link) == HdcpStatus::Ok && m.r.peek(0x60400) == 0 && m.time.now_us() - t0 >= 6);
  // An HDMI receiver with an invalid BKSV is not capable.
  rx.regs[hdcp1hdmi::kBksv] = 0;
  CHECK(h.enable(link, sink) == HdcpStatus::NotCapable);
  // HDMI repeater: Bcaps bit 6, ready bit 5, BSTATUS at 0x41, the FIFO read at once.
  memcpy(&rx.regs[hdcp1hdmi::kBksv], kBksv, 5);
  rx.regs[hdcp1hdmi::kRiPrime] = 0x21, rx.regs[hdcp1hdmi::kRiPrime + 1] = 0x43;
  rx.regs[hdcp1hdmi::kBcaps] = hdcp1hdmi::kBcapsRepeater | hdcp1hdmi::kBcapsReady;
  rx.regs[hdcp1hdmi::kBstatus] = 2;
  for (uint32_t i = 0; i < 10; ++i) rx.fifo.push_back(kDev[i / 5][i % 5]);
  m.sha.clear();
  CHECK(h.enable(link, sink) == HdcpStatus::Ok && m.sha.size() == 16 && m.sha[1].value == 0xF0333333u);
}

void test_mst() {
  Cipher m(0x66400);
  FixedRandom rnd;
  IntelDisplaySklHdcp h(m.r, m.time, info_of(Platform::TigerLake, 12), nullptr, rnd);
  DpReceiver rx;
  receiver_basics(rx, 0x4321);
  IntelDisplaySklHdcpDpSink sink(rx);
  HdcpLink a = dp_link(kPortB, kTranscoderA);
  a.mst = true, a.stream_transcoder = kTranscoderA;
  HdcpLink b = a;
  b.stream_transcoder = kTranscoderB;
  CHECK(h.enable(a, sink) == HdcpStatus::Ok);
  const uint64_t confs = m.r.writes_to(0x66400).size();
  CHECK(h.enable(b, sink) == HdcpStatus::Ok && m.r.writes_to(0x66400).size() == confs);   // the second stream reuses the link
  CHECK((m.r.peek(0x60400) & (1u << 5)) && (m.r.peek(0x61400) & (1u << 5)) && (m.r.peek(0x6641C) & (3u << 30)) == (3u << 30));
  CHECK(h.disable(b) == HdcpStatus::Ok && h.enabled(a) && !(m.r.peek(0x61400) & (1u << 5)));
  CHECK(h.disable(a) == HdcpStatus::Ok && !h.enabled(a) && m.r.peek(0x66400) == 0);
  // A stream whose bit never comes: StreamTimeout, the link off again.
  m.stream_stuck = true;
  CHECK(h.enable(a, sink) == HdcpStatus::StreamTimeout && !h.enabled(a));
  m.stream_stuck = false;
  HdcpLink bad = a;
  bad.stream_transcoder = kTranscoderEdp;
  CHECK(h.enable(bad, sink) == HdcpStatus::NoSuchUnit);
}

}  // namespace

int main() {
  test_tables();
  test_keys();
  test_dp_auth();
  test_sha_tails();
  test_repeater();
  test_hdmi();
  test_mst();
  if (g_failed) {
    printf("IntelDisplaySklHdcpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklHdcpTest: passed\n");
  return 0;
}
