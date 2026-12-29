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

// Host test of HDCP 1.x on Tegra (Tegra.md 12.13) against tests/FakeNvTegraHdcp.hpp: the generated register columns against literal rows of the
// document, the SOR_LVDS fields of 12.14; KSV validity; the V' check against a SHA-1 known answer computed outside this code base (Python's
// hashlib), with bit flips and truncation; the KFUSE read and each of its failures; the key load (all 36 groups, AUTOINC after the first) and its
// timeouts; the HDMI-block authentication with and without the 1.1 features, a repeater with its KSV list, V' and the topology and revocation
// checks; the SOR in TMDS and DP mode (DP: no 1.1 mode, Bstatus, repeaters and sinks without HDCP refused); every failure of the sequence with the
// cipher stopped; the Ri re-check every 1.5 s, the retry 1 s after a failure, an output that goes away; the S' read; the link adapters on real
// HDMI and SOR objects.
//
// Run: tests/run_host_tests.sh NvTegraHdcpTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvTegraHdcp.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdcp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using RS = driver::ResourceStatus;
using Port = NvTegraHdcpPort;
using State = NvTegraHdcpState;

// The V' known answer: SHA-1 of the KSVs 0x0f0f0f0f0f and 0x3333333333 (five bytes each, least significant first), BSTATUS 0x0102 and M0
// 0x1122334455667788 (least significant first), as V' sends it (each 32-bit word least significant byte first); computed with Python's hashlib.
constexpr uint8_t kVprime[20] = {0x71, 0x67, 0x10, 0x17, 0x85, 0xed, 0x5d, 0x10, 0x7d, 0xdb, 0x02, 0xc9, 0x03, 0x71, 0xd4, 0xcd, 0xa4, 0x24, 0x97, 0x71};
constexpr uint8_t kKsvList[10] = {0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x33, 0x33, 0x33, 0x33, 0x33};

struct FakeLink final : INvTegraHdcpLink {
  bool capable = true, enabled = true;
  Port port = Port::HdmiBlock;
  bool hdcp_capable() const override { return capable; }
  bool link_enabled() const override { return enabled; }
  NvTegraHdcpPort hdcp_port() const override { return port; }
};

// A KFUSE, a transmitter of the given kind, a receiver and the HDCP object.
struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  driver::PlatformDevice kfuse_node;
  FakeKfuse kfuse_regs;
  NvTegraKfuse kfuse;
  FakeHdcpTransmitter tx;
  FakeHdcpReceiver rx{&time};
  FakeLink link;
  NvTegraHdcp hdcp;
  NvTegraHdcp::Config config;

  static std::vector<FakeHdcpTransmitter::Column> columns(Port port) {
    if (port == Port::HdmiBlock) return {FakeHdcpTransmitter::hdmi_column()};
    return {FakeHdcpTransmitter::sor_tmds_column(), FakeHdcpTransmitter::sor_dp_column()};
  }
  explicit Rig(Port port, bool build = true)
      : tx(columns(port), port == Port::HdmiBlock ? FakeHdcpTransmitter::hdmi_keys() : FakeHdcpTransmitter::sor_keys(), 0x40000) {
    kfuse_node = FakePlatformBus::make("kfuse@7000fc00", "nvidia,tegra124-kfuse");
    FakePlatformBus::add_reference(kfuse_node, driver::PlatformReferenceKind::Clock, "kfuse", 1, {40});
    NvTegraKfuse::Config kc;
    kc.device = &kfuse_node;
    kc.registers = &kfuse_regs;
    kc.resources = &resources;
    kc.time = &time;
    CHECK(kfuse.initialize(kc));
    tx.expected_keys.assign(kfuse_regs.keys, kfuse_regs.keys + 144);
    link.port = port;
    config.registers = &tx;
    config.time = &time;
    config.kfuse = &kfuse;
    config.link = &link;
    if (port == Port::SorDp) config.aux = &rx;
    else config.ddc = &rx;
    if (build) CHECK(hdcp.initialize(config));
  }
  uint32_t ctrl() { return tx.reg(hdcp_words(link.port).ctrl); }
};

void test_tables() {
  // 12.13 columns, as literals.
  const hdcp_reg::NvTegraHdcpWords& h = hdcp_words(Port::HdmiBlock);
  CHECK(h.an_msb == 0x04 && h.an_lsb == 0x05 && h.aksv_msb == 0x08 && h.bksv_lsb == 0x0b && h.ctrl == 0x10 && h.cmode == 0x11);
  CHECK(h.mprime_msb == 0x12 && h.sprime_lsb1 == 0x16 && h.ri == 0x17 && h.cs_lsb == 0x19 && h.cya == 0);
  CHECK(h.key_ctrl == 0x9a && h.key_debug0 == 0x9b && h.key_debug2 == 0x9d && h.key_hdcp_key_0 == 0x9e && h.key_hdcp_key_3 == 0xa1);
  CHECK(h.key_hdcp_key_trig == 0xa2 && h.key_skey_index == 0xa3);
  const hdcp_reg::NvTegraHdcpWords& t = hdcp_words(Port::SorTmds);
  CHECK(t.an_msb == 0x80 && t.cn_lsb == 0x83 && t.dksv_lsb == 0x8b && t.ctrl == 0x8c && t.cmode == 0x8d && t.sprime_msb == 0x90 && t.ri == 0x93);
  CHECK(t.cs_msb == 0x94 && t.key_ctrl == 0xea && t.key_hdcp_key_0 == 0xee && t.key_hdcp_key_trig == 0xf2 && t.key_skey_index == 0xf3);
  const hdcp_reg::NvTegraHdcpWords& d = hdcp_words(Port::SorDp);
  CHECK(d.an_msb == 0x75 && d.an_lsb == 0x76 && d.aksv_msb == 0x77 && d.bksv_msb == 0x79 && d.bksv_lsb == 0x7a && d.ctrl == 0x7b && d.ri == 0x7c);
  CHECK(d.cya == 0x7f && d.cn_msb == 0 && d.cmode == 0 && d.mprime_msb == 0 && d.key_ctrl == 0);
  CHECK(&hdcp_key_words(Port::SorDp) == &hdcp_words(Port::SorTmds) && &hdcp_key_words(Port::HdmiBlock) == &hdcp_words(Port::HdmiBlock));
  CHECK(hdcp_reg::CTRL_RUN == 0x1 && hdcp_reg::CTRL_CRYPT_ENABLED == 0x2 && hdcp_reg::CTRL_ONEONE_ENABLED == 0x8 && hdcp_reg::CTRL_AN_VALID == 0x100);
  CHECK(hdcp_reg::CTRL_R0_VALID == 0x200 && hdcp_reg::CTRL_SPRIME_VALID == 0x400 && hdcp_reg::CTRL_MPRIME_VALID == 0x800 && hdcp_reg::CTRL_SROM_ERR == 0x2000);
  CHECK(hdcp_reg::KEY_CTRL_LOCAL_KEYS == 1 && hdcp_reg::KEY_CTRL_AUTOINC == 2 && hdcp_reg::KEY_CTRL_WRITE16 == 0x10);
  CHECK(hdcp_reg::KEY_CTRL_PKEY_RELOAD_TRIGGER == 0x20 && hdcp_reg::KEY_CTRL_PKEY_LOADED == 0x40);
  // 12.14 SOR_LVDS.
  using namespace sor_lvds;
  CHECK(SOR_LVDS_ROTDAT == 0x70000000 && SOR_LVDS_ROTCLK == 0x0f000000 && SOR_LVDS_PLLDIV == 0x200000 && SOR_LVDS_BALANCED == 0x80000);
  CHECK(SOR_LVDS_NEW_MODE == 0x40000 && SOR_LVDS_DUP_SYNC == 0x20000 && SOR_LVDS_LVDS_EN == 0x10000 && SOR_LVDS_LINKACTB == 0x8000);
  CHECK(SOR_LVDS_LINKACTA == 0x4000 && SOR_LVDS_MODE == 0x3000 && SOR_LVDS_UPPER == 0x800 && SOR_LVDS_PD_TXCB == 0x200 && SOR_LVDS_PD_TXCA == 0x100);
  CHECK(SOR_LVDS_PD_TXDB_3 == 0x80 && SOR_LVDS_PD_TXDB_0 == 0x10 && SOR_LVDS_PD_TXDA_3 == 0x8 && SOR_LVDS_PD_TXDA_0 == 0x1);
  CHECK(SOR_LVDS_PD_TXDB_ALL == 0xf0 && SOR_LVDS_PD_TXDA_ALL == 0xf && SOR_LVDS_ROTCLK_VALUE(2) == 0x02000000);
}

void test_ksv_and_vprime() {
  CHECK(hdcp_ksv_valid(0x0f0f0f0f0full) && hdcp_ksv_valid(0xfffffull) && hdcp_ksv_valid(0xfffff00000ull));
  CHECK(!hdcp_ksv_valid(0x0f0f0f0f0eull) && !hdcp_ksv_valid(0x0f0f0f0f1full) && !hdcp_ksv_valid(0) && !hdcp_ksv_valid(0xffffffffffull));
  CHECK(!hdcp_ksv_valid((uint64_t{1} << 40) | 0x7ffffull));   // 20 bits, one of them above bit 39
  const uint8_t bytes[5] = {0x01, 0x02, 0x03, 0x04, 0x85};
  CHECK(hdcp_ksv_from_bytes(ConstByteView(bytes, 5)) == 0x8504030201ull);
  CHECK(hdcp_ksv_from_bytes(ConstByteView(bytes, 2)) == 0x0201ull);   // truncated: what there is
  // Known answer.
  CHECK(hdcp_vprime_matches(ConstByteView(kKsvList, 10), 0x0102, 0x1122334455667788ull, ConstByteView(kVprime, 20)));
  // Every single bit flip of V', of the list, of BSTATUS and of M0 is caught.
  int missed = 0;
  for (uint32_t bit = 0; bit < 160; ++bit) {
    uint8_t v[20];
    memcpy(v, kVprime, 20);
    v[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    missed += hdcp_vprime_matches(ConstByteView(kKsvList, 10), 0x0102, 0x1122334455667788ull, ConstByteView(v, 20));
  }
  for (uint32_t bit = 0; bit < 80; ++bit) {
    uint8_t l[10];
    memcpy(l, kKsvList, 10);
    l[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    missed += hdcp_vprime_matches(ConstByteView(l, 10), 0x0102, 0x1122334455667788ull, ConstByteView(kVprime, 20));
  }
  for (uint32_t bit = 0; bit < 16; ++bit) missed += hdcp_vprime_matches(ConstByteView(kKsvList, 10), static_cast<uint16_t>(0x0102 ^ (1u << bit)), 0x1122334455667788ull, ConstByteView(kVprime, 20));
  for (uint32_t bit = 0; bit < 64; ++bit) missed += hdcp_vprime_matches(ConstByteView(kKsvList, 10), 0x0102, 0x1122334455667788ull ^ (uint64_t{1} << bit), ConstByteView(kVprime, 20));
  CHECK(missed == 0);
  // Truncation.
  CHECK(!hdcp_vprime_matches(ConstByteView(kKsvList, 10), 0x0102, 0x1122334455667788ull, ConstByteView(kVprime, 19)));
  CHECK(!hdcp_vprime_matches(ConstByteView(kKsvList, 9), 0x0102, 0x1122334455667788ull, ConstByteView(kVprime, 20)));
  CHECK(!hdcp_vprime_matches(ConstByteView(kKsvList, 5), 0x0102, 0x1122334455667788ull, ConstByteView(kVprime, 20)));
}

void test_kfuse() {
  {
    Rig r(Port::HdmiBlock, false);
    const uint64_t start = r.time.now_us();
    uint32_t keys[144] = {};
    CHECK(r.kfuse.read_keys(ArrayView<uint32_t>(keys)) == 0);
    CHECK(memcmp(keys, r.kfuse_regs.keys, sizeof(keys)) == 0 && r.kfuse_regs.pd == 1 && r.kfuse_regs.violations.empty());
    CHECK(r.resources.enable_count(r.kfuse_node, "kfuse") == 0 && r.resources.unbalanced == 0 && r.kfuse.reads() == 1);
    CHECK(r.log.contains("clock_enable kfuse@7000fc00 kfuse") && r.log.contains("clock_disable kfuse@7000fc00 kfuse"));
    // Two 10 ms waits for DONE on the third read, and the 2 us after PD.
    CHECK(r.time.now_us() - start == 2 + 20'000);
    uint32_t small[143];
    CHECK(r.kfuse.read_keys(ArrayView<uint32_t>(small)) == E::kEinval);
  }
  {
    Rig r(Port::HdmiBlock, false);
    r.kfuse_regs.crc_ok = false;
    uint32_t keys[144];
    for (uint32_t& k : keys) k = 0xdead;
    CHECK(r.kfuse.read_keys(ArrayView<uint32_t>(keys)) == E::kEio);
    bool wiped = true;
    for (const uint32_t k : keys) wiped &= k == 0;
    CHECK(wiped && r.kfuse_regs.pd == 1 && r.kfuse_regs.key_reads == 0 && r.resources.enable_count(r.kfuse_node, "kfuse") == 0);
  }
  {
    Rig r(Port::HdmiBlock, false);
    r.kfuse_regs.done_reads = 1000;
    const uint64_t start = r.time.now_us();
    uint32_t keys[144];
    CHECK(r.kfuse.read_keys(ArrayView<uint32_t>(keys)) == E::kEtimedout);
    CHECK(r.time.now_us() - start == 2 + 49 * 10'000 && r.kfuse_regs.pd == 1);   // 50 polls 10 ms apart
  }
  {
    Rig r(Port::HdmiBlock, false);
    r.resources.fail("clock_enable", "kfuse", RS::Failed);
    uint32_t keys[144];
    CHECK(r.kfuse.read_keys(ArrayView<uint32_t>(keys)) == E::kEio && r.kfuse_regs.pd == 1 && !r.log.contains("clock_disable"));
  }
  {
    NvTegraKfuse k;
    NvTegraKfuse::Config c;
    CHECK(!k.initialize(c));
    uint32_t keys[144];
    CHECK(k.read_keys(ArrayView<uint32_t>(keys)) == E::kEnodev);
  }
}

void test_hdmi_block() {
  Rig r(Port::HdmiBlock);
  r.rx.bcaps = 0x02;   // HDCP 1.1 features, not a repeater
  CHECK(r.hdcp.enable() == 0);
  CHECK(r.hdcp.state() == State::Authenticated && r.hdcp.encrypted() && r.hdcp.requested() && r.hdcp.hdcp11() && !r.hdcp.repeater());
  // Key load: 36 groups of four, AUTOINC on every group after the first, SKEY_INDEX 0, the trigger.
  CHECK(r.tx.loaded == r.tx.expected_keys && r.tx.autoinc.size() == 36 && !r.tx.autoinc[0] && r.tx.autoinc[1] && r.tx.autoinc[35]);
  CHECK(r.tx.last_write(0xa3) == 0 && r.tx.write_count(0xa2) == 36 && r.tx.last_write(0xa2) == 0x100);
  // The keys loaded through LOCAL_KEYS then PKEY_RELOAD_TRIGGER | LOCAL_KEYS.
  std::vector<uint32_t> key_ctrl;
  for (const auto& w : r.tx.history)
    if (w.first == 0x9a) key_ctrl.push_back(w.second);
  CHECK(key_ctrl.size() == 38 && key_ctrl[0] == 0x01 && key_ctrl[1] == 0x21 && key_ctrl[2] == 0x11 && key_ctrl[3] == 0x13 && key_ctrl[37] == 0x13);
  // BKSV 0 (with the receiver's REPEATER bit) before the keys, then the receiver's: LSB first.
  std::vector<std::pair<uint32_t, uint32_t>> bksv;
  for (const auto& w : r.tx.history)
    if (w.first == 0x0a || w.first == 0x0b) bksv.push_back(w);
  CHECK(bksv.size() == 4 && bksv[0] == std::make_pair(0x0bu, 0u) && bksv[1] == std::make_pair(0x0au, 0u) && bksv[2].first == 0x0b && bksv[3].first == 0x0a);
  // An and Aksv went to the receiver as the transmitter made them; Bksv came back to the transmitter.
  CHECK(r.rx.an_seen == r.tx.an && r.rx.aksv_seen == r.tx.aksv && r.hdcp.aksv() == r.tx.aksv && r.hdcp.an() == r.tx.an);
  CHECK(r.tx.bksv_written == r.rx.bksv && !r.tx.repeater_bit && r.hdcp.bksv() == r.rx.bksv);
  CHECK(r.rx.ainfo == 0x02);
  CHECK((r.ctrl() & 0xb) == 0xb);   // RUN | CRYPT_ENABLED | ONEONE_ENABLED
  // 20 ms after the keys, 25 ms after An, 100 ms after R0_VALID, plus the KFUSE's 10 ms waits.
  CHECK(r.time.now_us() >= 145'000);
  CHECK(strcmp(r.hdcp.status(), "encrypted") == 0 && r.hdcp.authentications() == 1 && r.hdcp.failures() == 0);
  // Without the 1.1 features: no Ainfo, no ONEONE.
  Rig s(Port::HdmiBlock);
  CHECK(s.hdcp.enable() == 0 && s.rx.ainfo == -1 && (s.ctrl() & 0xb) == 0x3 && !s.hdcp.hdcp11());
  // Disable: CTRL = 0, no retries.
  s.hdcp.disable();
  CHECK(s.ctrl() == 0 && s.hdcp.state() == State::Off && !s.hdcp.requested());
  const uint32_t auths = static_cast<uint32_t>(s.hdcp.authentications());
  s.time.advance(5'000'000);
  s.hdcp.poll();
  CHECK(s.hdcp.authentications() == auths);
}

// Every failure of the sequence: the error, the cipher stopped, the state Failed.
void test_failures() {
  struct Case {
    const char* what;
    int expected;
    void (*setup)(Rig&);
  };
  const Case cases[] = {
      {"receiver silent", E::kEio, [](Rig& r) { r.rx.nack = true; }},
      {"R0 mismatch", E::kEio, [](Rig& r) { r.rx.ri_wrong = true; }},
      {"invalid Bksv", E::kEio, [](Rig& r) { r.rx.bksv = 0x3333333332ull; }},
      {"revoked Bksv", E::kEperm, [](Rig& r) { const uint64_t list[2] = {0x1, 0x3333333333ull}; CHECK(r.hdcp.set_revocation_list(ArrayView<const uint64_t>(list, 2)) == 0); }},
      {"SROM_ERR", E::kEio, [](Rig& r) { r.tx.expected_keys[7] ^= 1; }},
      {"An never valid", E::kEtimedout, [](Rig& r) { r.tx.never_an = true; }},
      {"R0 never valid", E::kEtimedout, [](Rig& r) { r.tx.r0_stuck = true; }},
      {"PKEY_LOADED stuck", E::kEtimedout, [](Rig& r) { r.tx.pkey_stuck = true; }},
      {"WRITE16 stuck", E::kEtimedout, [](Rig& r) { r.tx.write16_stuck = true; }},
      {"key logic busy", E::kEtimedout, [](Rig& r) { r.tx.key_busy = 1; }},
      {"KFUSE CRC", E::kEio, [](Rig& r) { r.kfuse_regs.crc_ok = false; }},
      {"invalid Aksv", E::kEio, [](Rig& r) { r.tx.aksv = 0x0f0f0f0f0eull; }},
  };
  for (const Case& c : cases) {
    Rig r(Port::HdmiBlock);
    c.setup(r);
    const int error = r.hdcp.enable();
    if (error != c.expected) printf("case %s: %d\n", c.what, error);
    CHECK(error == c.expected);
    CHECK(r.hdcp.state() == State::Failed && r.ctrl() == 0 && r.hdcp.failures() == 1 && strncmp(r.hdcp.status(), "hdcp: ", 6) == 0);
  }
  // The output not enabled: nothing touched.
  Rig r(Port::HdmiBlock);
  r.link.enabled = false;
  CHECK(r.hdcp.enable() == E::kEinval && r.tx.history.empty() && !r.hdcp.requested());
  // R0 is tried three times before it fails.
  Rig t(Port::HdmiBlock);
  t.tx.ri_override = 0;   // 0 never matches, even against a receiver that answers 0
  CHECK(t.hdcp.enable() == E::kEio);
}

void test_retry_and_recheck() {
  Rig r(Port::HdmiBlock);
  r.rx.nack = true;
  CHECK(r.hdcp.enable() == E::kEio && r.hdcp.authentications() == 1);
  r.rx.nack = false;
  r.time.advance(999'000);
  r.hdcp.poll();
  CHECK(r.hdcp.authentications() == 1 && r.hdcp.state() == State::Failed);   // not before 1 s
  r.time.advance(1'000);
  r.hdcp.poll();
  CHECK(r.hdcp.authentications() == 2 && r.hdcp.state() == State::Authenticated);
  // The Ri re-check every 1.5 s.
  r.time.advance(1'499'000);
  r.hdcp.poll();
  CHECK(r.hdcp.link_checks() == 0);
  r.time.advance(1'000);
  r.hdcp.poll();
  CHECK(r.hdcp.link_checks() == 1 && r.hdcp.state() == State::Authenticated);
  // Ri changes on the transmitter only: the next check fails, the cipher stops, a new authentication 1 s later.
  r.tx.ri_override = 0x7777;
  r.time.advance(1'500'000);
  r.hdcp.poll();
  CHECK(r.hdcp.state() == State::Failed && r.ctrl() == 0 && r.hdcp.failures() == 2 && strstr(r.hdcp.status(), "Ri") != nullptr);
  r.tx.ri_override = -1;
  r.time.advance(1'000'000);
  r.hdcp.poll();
  CHECK(r.hdcp.state() == State::Authenticated && r.hdcp.authentications() == 3 && (r.ctrl() & 3) == 3);
  // The output goes away: no register access, state Off; back: authenticated again.
  r.link.enabled = false;
  const size_t writes = r.tx.history.size();
  r.time.advance(2'000'000);
  r.hdcp.poll();
  CHECK(r.hdcp.state() == State::Off && r.tx.history.size() == writes);
  r.link.enabled = true;
  r.hdcp.poll();
  CHECK(r.hdcp.state() == State::Authenticated && r.hdcp.authentications() == 4);
}

void make_repeater(Rig& r) {
  r.rx.bcaps = 0x40;
  r.rx.bstatus = 0x0102;   // two devices, depth 1
  r.rx.fifo.assign(kKsvList, kKsvList + 10);
  memcpy(r.rx.vprime, kVprime, 20);
  r.rx.ready_after_us = 300'000;
  r.tx.m0 = 0x1122334455667788ull;
}

void test_repeater() {
  {
    Rig r(Port::HdmiBlock);
    make_repeater(r);
    CHECK(r.hdcp.enable() == 0);
    CHECK(r.hdcp.repeater() && r.tx.repeater_bit && r.hdcp.device_count() == 2 && r.hdcp.depth() == 1);
    CHECK(r.hdcp.downstream_ksv(0) == 0x0f0f0f0f0full && r.hdcp.downstream_ksv(1) == 0x3333333333ull && r.hdcp.downstream_ksv(2) == 0);
    CHECK(r.tx.last_write(0x11) == 0x12 && r.tx.last_write(0x0d) == 0 && r.tx.last_write(0x0c) == 0);   // CMODE TMDS0_LINK0 | READ_M, Cksv 0
    CHECK(strcmp(r.hdcp.status(), "encrypted (repeater)") == 0 && r.rx.bcaps_reads > 2);
  }
  {
    // Zero downstream devices: the list is empty, V' is SHA-1 of BSTATUS and M0 only.
    Rig r(Port::HdmiBlock);
    make_repeater(r);
    r.rx.bstatus = 0;
    r.rx.fifo.clear();
    CHECK(r.hdcp.enable() == E::kEio);   // the known V' was for two devices
  }
  struct Case {
    const char* what;
    int expected;
    void (*setup)(Rig&);
  };
  const Case cases[] = {
      {"V' flipped", E::kEio, [](Rig& r) { r.rx.vprime[7] ^= 0x10; }},
      {"M0 differs", E::kEio, [](Rig& r) { r.tx.m0 ^= 1; }},
      {"never ready", E::kEtimedout, [](Rig& r) { r.rx.ready_after_us = 10'000'000; }},
      {"too many devices", E::kEio, [](Rig& r) { r.rx.bstatus = 0x0182; }},
      {"too deep", E::kEio, [](Rig& r) { r.rx.bstatus = 0x0902; }},
      {"downstream revoked", E::kEperm, [](Rig& r) { const uint64_t list[1] = {0x0f0f0f0f0full}; CHECK(r.hdcp.set_revocation_list(ArrayView<const uint64_t>(list, 1)) == 0); }},
      {"downstream invalid", E::kEio, [](Rig& r) { r.rx.fifo[9] = 0x32; }},
  };
  for (const Case& c : cases) {
    Rig r(Port::HdmiBlock);
    make_repeater(r);
    c.setup(r);
    const int error = r.hdcp.enable();
    if (error != c.expected) printf("repeater case %s: %d\n", c.what, error);
    CHECK(error == c.expected && r.ctrl() == 0 && r.hdcp.state() == State::Failed);
  }
  {
    // The 5 s limit of the ready wait.
    Rig r(Port::HdmiBlock);
    make_repeater(r);
    r.rx.ready_after_us = 10'000'000;
    const uint64_t start = r.time.now_us();
    CHECK(r.hdcp.enable() == E::kEtimedout);
    CHECK(r.time.now_us() - start >= 5'000'000 && r.time.now_us() - start < 5'400'000);
  }
}

void test_sor_tmds() {
  Rig r(Port::SorTmds);
  CHECK(r.hdcp.enable() == 0 && r.hdcp.port() == Port::SorTmds);
  CHECK((r.tx.reg(0x8c) & 3) == 3 && r.tx.write_count(0x10) == 0 && r.tx.write_count(0x7b) == 0);
  CHECK(r.tx.loaded == r.tx.expected_keys && r.tx.last_write(0xf3) == 0 && r.tx.write_count(0x9a) == 0);
  CHECK(r.tx.last_write(0x87) == static_cast<int64_t>(r.rx.bksv & 0xffffffff) && r.tx.last_write(0x86) == static_cast<int64_t>(r.rx.bksv >> 32));
}

void test_sor_dp() {
  {
    Rig r(Port::SorDp);
    CHECK(r.hdcp.enable() == 0 && r.hdcp.port() == Port::SorDp && !r.hdcp.hdcp11());
    CHECK((r.tx.reg(0x7b) & 0xb) == 0x3 && r.tx.write_count(0x8c) == 0);   // no 1.1 mode on DP
    CHECK(r.tx.loaded == r.tx.expected_keys && r.tx.last_write(0xea) >= 0);   // the key load through the SOR's key words
    CHECK(r.rx.aksv_seen == r.tx.aksv && r.rx.an_seen == r.tx.an && r.tx.bksv_written == r.rx.bksv);
    // The link check reads Bstatus: a re-authentication request fails it.
    r.time.advance(1'500'000);
    r.hdcp.poll();
    CHECK(r.hdcp.state() == State::Authenticated && r.hdcp.link_checks() == 1);
    r.rx.dp_bstatus = 0x08;
    r.time.advance(1'500'000);
    r.hdcp.poll();
    CHECK(r.hdcp.state() == State::Failed && r.tx.reg(0x7b) == 0 && strstr(r.hdcp.status(), "link integrity") != nullptr);
    r.rx.dp_bstatus = 0;
    r.time.advance(1'000'000);
    r.hdcp.poll();
    CHECK(r.hdcp.state() == State::Authenticated);
    NvTegraHdcpSprime s;
    CHECK(r.hdcp.read_sprime(1, 2, &s) == E::kEopnotsupp);
  }
  {
    Rig r(Port::SorDp);
    r.rx.dp_bcaps = 0;
    CHECK(r.hdcp.enable() == E::kEopnotsupp && r.tx.loaded.empty());
  }
  {
    Rig r(Port::SorDp);
    r.rx.dp_bcaps = 0x03;   // a repeater
    CHECK(r.hdcp.enable() == E::kEopnotsupp && r.tx.loaded.empty() && r.tx.reg(0x7b) == 0);
  }
  {
    Rig r(Port::SorDp);
    r.rx.dp_bstatus = 0x04;   // link integrity failure right after encryption
    CHECK(r.hdcp.enable() == E::kEio && r.tx.reg(0x7b) == 0);
  }
  {
    Rig r(Port::SorDp);
    r.rx.ri_wrong = true;
    CHECK(r.hdcp.enable() == E::kEio);
  }
}

void test_sprime_and_lists() {
  Rig r(Port::HdmiBlock);
  NvTegraHdcpSprime s;
  CHECK(r.hdcp.read_sprime(1, 2, &s) == E::kEinval);   // not authenticated
  CHECK(r.hdcp.enable() == 0);
  CHECK(r.hdcp.read_sprime(0x1122334455667788ull, 0x0f0f0f0f0full, &s) == 0);
  CHECK(r.tx.last_write(0x07) == 0x55667788 && r.tx.last_write(0x06) == 0x11223344 && r.tx.last_write(0x11) == 0x11);
  CHECK(r.tx.last_write(0x0d) == 0x0f0f0f0f && r.tx.last_write(0x0c) == 0x0f);
  CHECK(s.status == 0x40ab && s.kprime == ((0x123456ull << 32) | 0x9abcdef0ull) && s.has_cs && s.cs == 0x5555 && s.dksv == 0x0f0f0f0f0full);
  r.tx.sprime_msb = 0;   // no connection state
  CHECK(r.hdcp.read_sprime(0, 0, &s) == 0 && !s.has_cs);
  r.tx.dksv = 0x1;
  CHECK(r.hdcp.read_sprime(0, 0, &s) == E::kEio);
  CHECK(r.hdcp.read_sprime(0, 0, nullptr) == E::kEinval);
  // Revocation lists.
  std::vector<uint64_t> big(kHdcpMaxRevoked + 1, 1);
  CHECK(r.hdcp.set_revocation_list(ArrayView<const uint64_t>(big.data(), big.size())) == E::kEnospc);
  const uint64_t wide[1] = {uint64_t{1} << 40};
  CHECK(r.hdcp.set_revocation_list(ArrayView<const uint64_t>(wide, 1)) == E::kEinval);
  CHECK(r.hdcp.set_revocation_list(ArrayView<const uint64_t>(big.data(), kHdcpMaxRevoked)) == 0);
}

void test_initialize() {
  Rig r(Port::HdmiBlock, false);
  NvTegraHdcp::Config c = r.config;
  NvTegraHdcp a;
  c.kfuse = nullptr;
  CHECK(!a.initialize(c));
  c = r.config;
  c.link = nullptr;
  CHECK(!a.initialize(c));
  c = r.config;
  c.ddc = nullptr;
  CHECK(!a.initialize(c));   // the HDMI block needs DDC
  r.link.capable = false;
  CHECK(!a.initialize(r.config));
  r.link.capable = true;
  FakeHdcpTransmitter small({FakeHdcpTransmitter::hdmi_column()}, FakeHdcpTransmitter::hdmi_keys(), 0xa3 * 4);
  c = r.config;
  c.registers = &small;
  CHECK(!a.initialize(c));   // KEY_SKEY_INDEX (0xa3) must be inside
  CHECK(a.initialize(r.config) && !a.initialize(r.config));
  NvTegraHdcp b;
  CHECK(b.enable() == E::kEnodev);
  b.disable();
  b.poll();
  // A SOR link with neither DDC nor AUX.
  Rig s(Port::SorTmds, false);
  c = s.config;
  c.ddc = nullptr;
  NvTegraHdcp d;
  CHECK(!d.initialize(c));
}

// The adapters on real output objects (initialized, not enabled).
void test_links() {
  EventLog log;
  FakeDriverTime time{&log};
  FakeHdcpTransmitter regs({FakeHdcpTransmitter::hdmi_column()}, FakeHdcpTransmitter::hdmi_keys(), 0x40000);
  driver::PlatformDevice node = FakePlatformBus::make("sor@54540000", "nvidia,tegra210-sor1");
  struct Row {
    NvTegraSoc soc;
    bool sor1;
    bool capable;
  };
  for (const Row row : {Row{NvTegraSoc::Tegra210, true, true}, Row{NvTegraSoc::Tegra210, false, false}, Row{NvTegraSoc::Tegra124, false, false},
                        Row{NvTegraSoc::Tegra186, false, false}}) {
    NvTegraSor sor;
    NvTegraSorHdcpLink link(sor);
    CHECK(!link.hdcp_capable());   // not initialized
    NvTegraSor::Config c;
    c.device = &node;
    c.soc = soc_info(row.soc);
    c.sor1 = row.sor1;
    if (row.soc == NvTegraSoc::Tegra186) c.index = 0u;
    c.registers = &regs;
    c.time = &time;
    CHECK(sor.initialize(c));
    CHECK(link.hdcp_capable() == row.capable && !link.link_enabled() && link.hdcp_port() == Port::SorDp);
  }
  NvTegraHdmi hdmi;
  NvTegraHdmiHdcpLink hlink(hdmi);
  CHECK(!hlink.hdcp_capable());
  NvTegraHdmi::Config hc;
  hc.device = &node;
  hc.soc = soc_info(NvTegraSoc::Tegra124);
  hc.registers = &regs;
  hc.time = &time;
  CHECK(hdmi.initialize(hc));
  CHECK(hlink.hdcp_capable() && !hlink.link_enabled() && hlink.hdcp_port() == Port::HdmiBlock);
}

}  // namespace

int main() {
  test_tables();
  test_ksv_and_vprime();
  test_kfuse();
  test_hdmi_block();
  test_failures();
  test_retry_and_recheck();
  test_repeater();
  test_sor_tmds();
  test_sor_dp();
  test_sprime_and_lists();
  test_initialize();
  test_links();
  if (g_failed) {
    printf("NvTegraHdcpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraHdcpTest: all checks passed\n");
  return 0;
}
