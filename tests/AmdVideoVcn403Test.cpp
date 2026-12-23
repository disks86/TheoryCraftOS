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

// Host test of the VCN 4.0.3 / 5.0.1 / 5.0.2 bring-up (AmdVideoVcn403) and the AID normalization of AmdVideoDpg against
// docs/Hardware/AMD/VideoCodecs.md sections 4.1, 7.7, 7.8, 15.3, 15.4 and VideoCodecs.Sequences.md sections 5.1 and 5.2: the exact SRAM
// records of a 4.0.3 DPG start on AID 1 (marker, clock gating, MPC, windows with the PSP's fields as 0, both address configurations, RAS),
// worked out by hand from the register tables; the direct writes around them (power state, pause, the ring with RB_EN and the ring-reset
// handshake); the 5.0.1 LMA start (the read pointer copied, the doorbell last) and the 5.0.2 marker; the pause forms and a refused pause;
// the DPG stop; the start without DPG with its boot poll delays and the stop; RRMT; refused configurations and PSP refusals.
#include <stdio.h>
#include <vector>
#include "FakeAmdVideoPsp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn403.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Segment 1 (VCN) of AID 0 at dword 0x7E00 (byte 0x1F800); an instance on AID 1 sits 0x20000 dwords higher (AID-local offsets are 17 bits).
constexpr uint32_t kAid0 = 0x7E00, kAid1 = 0x7E00 + 0x20000;

// DPG internal offsets by hand after normalization: always-on window from byte 0x1F800 (dword 0xC000), video window from 0x1FB00 on 4.0.3
// (segment dword 0xC0) and from 0x1FC00 on 5.0.x (dword 0x100).
constexpr uint32_t i40(uint32_t d) { return d >= 0xC0 ? d - 0xC0 : 0xC000 + d; }
constexpr uint32_t i50(uint32_t d) { return d >= 0x100 ? d - 0x100 : 0xC000 + d; }

struct Offsets {
  uint32_t status, vcpu_cntl, mastint, lmi_ctrl, lmi_ctrl2, lmi_status, soft_reset, rb_arb, rb_lo;
  uint32_t bar, bar1, bar2, nc, win, ncwin;
};
constexpr Offsets k403{0x0143, 0x0196, 0x00E1, 0x02B0, 0x02AE, 0x02B1, 0x0147, 0x0106, 0x00EA, 0x0244, 0x0270, 0x0274, 0x0240, 0x0180, 0x0192};
constexpr Offsets k50{0x0183, 0x01D6, 0x0121, 0x0330, 0x032E, 0x0331, 0x0187, 0x0146, 0x012A, 0x02CF, 0x02FB, 0x02FF, 0x02CB, 0x01C0, 0x01D2};
constexpr uint32_t kPower = 0x0002, kPause = 0x0014, kDb = 0x0072, kRbEnable = 0x0085, kRptr = 0x00AC, kWptr = 0x00AD;

alignas(8) uint32_t g_shared[1024];
ByteView shared_view() { return ByteView(reinterpret_cast<uint8_t*>(g_shared), sizeof(g_shared)); }

constexpr uint32_t kBlkRst = 1u << 28, kClkEn = 1u << 9, kVcpuDis = 1u << 3;

struct Bench {
  const Offsets& o;
  uint32_t base1;
  uint32_t bases[2];
  RegisterModel mmio{"mmio", 0x100000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs;
  AmdVideoVcn403 vcn{regs, time};
  FwShared shared;
  uint32_t releases = 0, boots_after = 0;
  bool never_boots = false, vcpu_reset = true;
  uint8_t mode_at_wptr = 0xFF, mode_at_base = 0xFF;
  bool paused_at_base = false;

  uint64_t S1(uint32_t dword) const { return (uint64_t{base1} + dword) * 4; }

  Bench(const Offsets& offsets, FwSharedKind kind, uint32_t segment1 = kAid0)
      : o(offsets), base1(segment1), bases{0, segment1}, regs(mmio, ArrayView<const uint32_t>(bases, 2)) {
    for (uint32_t& w : g_shared) w = 0;
    if (!FwShared::bind(shared_view(), kind, &shared)) printf("bind failed\n");
    mmio.define(S1(o.vcpu_cntl)).on_write([this](uint64_t v) {
      const bool reset = (v & kBlkRst) != 0;
      if (vcpu_reset && !reset) ++releases;
      vcpu_reset = reset;
    });
    mmio.define(S1(o.status)).on_read([this](uint64_t v) {
      const bool running = !never_boots && !vcpu_reset && (mmio.peek(S1(o.vcpu_cntl)) & kClkEn) != 0 &&
                           (mmio.peek(S1(o.rb_arb)) & kVcpuDis) == 0 && releases > boots_after;
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    mmio.define(S1(kWptr)).on_write([this](uint64_t) {
      uint8_t m = 0;
      mode_at_wptr = shared.queue_mode(SharedQueue::Unified, &m) ? m : 0xEE;
    });
    mmio.define(S1(o.rb_lo)).on_write([this](uint64_t) {
      uint8_t m = 0;
      mode_at_base = shared.queue_mode(SharedQueue::Unified, &m) ? m : 0xEE;
      paused_at_base = (mmio.peek(S1(kPause)) & 8) != 0;
    });
    mmio.poke(S1(o.vcpu_cntl), kBlkRst);
    mmio.poke(S1(o.rb_arb), kVcpuDis);
    mmio.poke(S1(o.soft_reset), 0x2004);
    mmio.poke(S1(o.lmi_ctrl2), 0x100);
    mmio.poke(S1(o.mastint), 0x7);
    mmio.poke(S1(kPower), 0x1);
    mmio.poke(S1(o.lmi_status), 0x24F);
    if (&o == &k403) {
      mmio.poke(S1(0x00C2), 0xFFFFF801);
      mmio.poke(S1(0x00C1), 0x17FFFF);
      mmio.poke(S1(0x00C6), 0x7FF);
    }
  }

  // The firmware acknowledges a pause request at once; while paused the power state reads 2 (4.0.3) or 0 (5.0.x, one bit), else 1.
  void model_pause(uint32_t state_mask) {
    mmio.define(S1(kPause)).on_write([this, state_mask](uint64_t v) {
      const bool req = (v & 4) != 0;
      mmio.poke(S1(kPause), req ? (v | 8) : (v & ~uint64_t{8}));
      const uint64_t p = mmio.peek(S1(kPower));
      mmio.poke(S1(kPower), (p & ~uint64_t{state_mask}) | (req ? 2u & state_mask : 1u));
    });
  }
};

constexpr uint64_t kBuffer = 0x8000100000ull, kRing = 0x8000400000ull, kSram = 0x8000600000ull, kTmr = 0x8000800000ull;
constexpr uint32_t kDoorbell = 0x19;   // 9 x instance 1 + 0x10

AmdVideoVcn403Config config(IpVersion version, const FwShared* shared) {
  AmdVideoVcn403Config c;
  c.version = version;
  c.vcpu_buffer = kBuffer;
  c.psp_load = true;
  c.psp_tmr = kTmr;
  if (!vcn_layout(vcn_model(version), 0x40000, true, 0, &c.layout)) printf("layout refused\n");
  c.shared = shared;
  c.gb_addr_config = 0x00000242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  c.doorbell = kDoorbell;
  return c;
}

// ---- AID normalization and RRMT

void test_normalization() {
  CHECK(vcn_normalizes_offsets(VcnModel::Vcn403) && vcn_normalizes_offsets(VcnModel::Vcn501) && vcn_normalizes_offsets(VcnModel::Vcn502));
  CHECK(!vcn_normalizes_offsets(VcnModel::Vcn40) && !vcn_normalizes_offsets(VcnModel::Vcn50));
  CHECK_EQ(vcn_ring_register(VcnModel::Vcn403, kAid1 + 0x0196, false), kAid0 + 0x0196);
  CHECK_EQ(vcn_ring_register(VcnModel::Vcn501, 0x3FFFF, false), 0x1FFFF);
  CHECK_EQ(vcn_ring_register(VcnModel::Vcn403, kAid1 + 0x0196, true), kAid1 + 0x0196);   // RRMT on: absolute
  CHECK_EQ(vcn_ring_register(VcnModel::Vcn40, kAid1 + 0x0196, false), kAid1 + 0x0196);   // not a normalizing version
  {
    Bench b(k403, FwSharedKind::Vcn4);
    bool on = true;
    CHECK(vcn_rrmt_enabled(b.regs, VcnModel::Vcn403, &on) && !on);
    b.mmio.poke(b.S1(0x0940), 0x100);
    CHECK(vcn_rrmt_enabled(b.regs, VcnModel::Vcn502, &on) && on);
    CHECK(!vcn_rrmt_enabled(b.regs, VcnModel::Vcn40, &on));
    b.mmio.set_dead(true);
    CHECK(!vcn_rrmt_enabled(b.regs, VcnModel::Vcn403, &on));   // all-ones is no answer
  }
  {
    // The DPG maps of the normalizing versions.
    DpgAddressMap m;
    CHECK(dpg_address_map(VcnModel::Vcn403, &m) && m.video == 0x1FB00 && m.aon == 0x1F800 && m.video1 == 0x48300);
    CHECK(dpg_address_map(VcnModel::Vcn501, &m) && m.video == 0x1FC00 && m.aon == 0x1F800);
    CHECK(dpg_address_map(VcnModel::Vcn502, &m) && m.video == 0x1FC00);
  }
  {
    // An LMA write on AID 1: the LMA registers of the instance itself, the offset of AID 0's copy (UVD_VCPU_CNTL 0x196 -> 0xD6), 31:16.
    Bench b(k403, FwSharedKind::Vcn4, kAid1);
    DpgWriter w(b.regs, VcnModel::Vcn403, nullptr);
    CHECK(w.valid());
    w.write(reg::vcn403::kUvdVcpuCntl, 0x0FF00200);
    CHECK(!w.fault());
    CHECK(b.mmio.wrote_exactly({{b.S1(0x0012), 0x0FF00200}, {b.S1(0x0011), (uint32_t{i40(0x0196)} << 16) | 1}}));
    uint32_t out = 0;
    CHECK(w.internal_offset(reg::vcn403::kUvdPowerStatus, &out) && out == 0xC002);
    // RRMT on: no normalization; AID 1's absolute byte address lies in no window and its dword does not fit READ_WRITE_ADDR.
    DpgWriter remapped(b.regs, VcnModel::Vcn403, nullptr, true);
    CHECK(!remapped.internal_offset(reg::vcn403::kUvdVcpuCntl, &out));
    remapped.write(reg::vcn403::kUvdVcpuCntl, 1);
    CHECK(remapped.fault());
    // RRMT on, AID 0: the same offset as normalized.
    Bench b0(k403, FwSharedKind::Vcn4);
    DpgWriter aid0(b0.regs, VcnModel::Vcn403, nullptr, true);
    CHECK(aid0.internal_offset(reg::vcn403::kUvdVcpuCntl, &out) && out == i40(0x0196));
  }
  {
    // 5.0.1 on AID 1: the VCN 5.0 windows and READ_WRITE_ADDR 31:14.
    Bench b(k50, FwSharedKind::Vcn5, kAid1);
    DpgWriter w(b.regs, VcnModel::Vcn501, nullptr);
    w.write(reg::vcn50::kUvdVcpuCntl, 7);
    CHECK(b.mmio.wrote_exactly({{b.S1(0x0012), 7}, {b.S1(0x0011), (uint32_t{i50(0x01D6)} << 14) | 1}}));
  }
}

// ---- 4.0.3 DPG start with the SRAM image on AID 1

void test_403_dpg_sram() {
  Bench b(k403, FwSharedKind::Vcn4, kAid1);
  b.model_pause(3);
  drivertest::FakeAmdVideoPsp psp;
  static uint32_t sram[2 * kVcn403DpgRecords];
  for (uint32_t& w : sram) w = 0x55555555;
  AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
  c.aid = 1;
  c.physical_instance = 3;
  c.ras = true;
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn403DpgRecords);
  c.dpg_sram_address = kSram;
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  CHECK_EQ(l.firmware_part, 0);
  const uint64_t context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const std::vector<uint32_t> records = {
      0xDEADBEEF, 1,                                                                  // AID marker
      i40(0x00C2), 0x104, i40(0x00C1), 0, i40(0x00C4), 1, i40(0x00C6), 0,            // DPG clock gating (no MGCG)
      i40(0x0196), 0x1FF00200, i40(0x00E1), 0, i40(0x02B0), 0x00307308,               // VCPU (BLK_RST), MASTINT, LMI_CTRL
      i40(0x01D4), 0x10, i40(0x01D6), 0x04030201, i40(0x01D8), 0x04030201, i40(0x01DA), 0x88,
      i40(0x0244), 0, i40(0x0245), 0, i40(0x0180), 0, i40(0x0181), 0,                 // firmware window: the PSP's
      i40(0x0270), 0, i40(0x0271), 0, i40(0x0182), 0, i40(0x0183), l.stack.size_register,
      i40(0x0274), static_cast<uint32_t>(context), i40(0x0275), 0x80, i40(0x0184), 0, i40(0x0185), l.context.size_register,
      i40(0x0240), static_cast<uint32_t>(shared), i40(0x0241), 0x80, i40(0x0192), 0, i40(0x0193), l.shared.size_register,
      0xC041, 0x242, 0xC042, 0x242,                                                   // GFX8 and GFX10 address configuration
      i40(0x0196), 0x0FF00200, i40(0x02AE), 0x3E0000,                                // BLK_RST released, LMI_CTRL2
      i40(0x02DF), 0x1111, i40(0x013D), 0x2, i40(0x00E2), 0x04000000,                // RAS
      i40(0x00E1), 2,                                                                 // VCPU_EN
  };
  CHECK_EQ(records.size(), 2 * kVcn403DpgRecords);
  CHECK_EQ(psp.calls, 1);
  CHECK_EQ(psp.instance, 0);   // VCN0_RAM for every instance
  CHECK_EQ(psp.address, kSram);
  CHECK_EQ(psp.bytes, records.size() * 4);
  CHECK_EQ(b.vcn.dpg_sram_bytes(), records.size() * 4);
  for (size_t i = 0; i < records.size(); ++i) {
    if (sram[i] != records[i]) printf("record dword %zu: 0x%x, expected 0x%x\n", i, sram[i], records[i]);
    CHECK_EQ(sram[i], records[i]);
  }
  // Direct writes: state 1, PG_MODE | PG_EN, the pause request, then the ring with RB_EN and no doorbell (hardware init writes it).
  const std::vector<W> direct = {
      {b.S1(kPower), 0x1}, {b.S1(kPower), 0x105},
      {b.S1(kPause), 4},
      {b.S1(0x00EA), static_cast<uint32_t>(kRing)}, {b.S1(0x00EB), 0x80}, {b.S1(0x00EC), 1024},
      {b.S1(kRbEnable), 0}, {b.S1(kRptr), 0}, {b.S1(kWptr), 0}, {b.S1(kRbEnable), 1},
  };
  CHECK(b.mmio.wrote_exactly(direct));
  if (!b.mmio.wrote_exactly(direct)) b.mmio.dump_writes();
  CHECK(b.paused_at_base);
  CHECK_EQ(b.mode_at_base, 0);                           // 4.0.3 sets RING_RESET after disabling the ring
  CHECK_EQ(b.mode_at_wptr, fwshared::kQueueRingReset);
  uint8_t m = 0xFF;
  CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == 0);
  CHECK(b.vcn.dpg_active() && b.vcn.dpg_paused());
  CHECK(b.mmio.writes_to(b.S1(kDb)).empty());

  // Hardware init's doorbell.
  CHECK(b.vcn.program_doorbell(c) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.peek(b.S1(kDb)), (kDoorbell << 2) | (1u << 30));

  // DPG stop: unpause (no wait), state 1, the ring drained, PG_MODE cleared, hold-off set.
  b.mmio.poke(b.S1(kWptr), 0x40);
  b.mmio.poke(b.S1(kRptr), 0x40);
  const uint64_t from = b.mmio.write_count();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kPause), 0}, {b.S1(kPower), 0x101}}, from));
  CHECK(!b.vcn.dpg_active() && !b.vcn.dpg_paused());
  CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == fwshared::kQueueDpgHoldOff);
}

// ---- 5.0.1 / 5.0.2 DPG starts

void test_501_dpg_lma() {
  Bench b(k50, FwSharedKind::Vcn5, kAid1);
  b.model_pause(1);
  b.mmio.define(b.S1(kRptr)).on_read([](uint64_t) { return uint64_t{0x30}; });   // the firmware's read pointer after the reset
  AmdVideoVcn403Config c = config({5, 0, 1}, &b.shared);
  c.ras = true;    // ignored on 5.0.x
  c.mgcg = true;   // likewise
  CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
  const std::vector<uint64_t> ctl = b.mmio.writes_to(b.S1(0x0011));
  const std::vector<uint64_t> data = b.mmio.writes_to(b.S1(0x0012));
  CHECK_EQ(ctl.size(), 3 + 16 + 1 + 3);   // VCPU, MASTINT, LMI_CTRL; windows; GFX10; VCPU, LMI_CTRL2, MASTINT
  CHECK_EQ(data.size(), ctl.size());
  CHECK_EQ(ctl.at(0), (uint64_t{i50(0x01D6)} << 14) | 1);
  CHECK_EQ(data.at(0), 0x1FF00200);
  CHECK_EQ(ctl.at(3), (uint64_t{i50(0x02CF)} << 14) | 1);   // firmware window through LMA: the PSP TMR
  CHECK_EQ(data.at(3), static_cast<uint32_t>(kTmr));
  CHECK_EQ(ctl.at(19), (uint64_t{0xC042} << 14) | 1);
  CHECK_EQ(ctl.back(), (uint64_t{i50(0x0121)} << 14) | 1);
  CHECK_EQ(data.back(), 2);
  CHECK_EQ(b.vcn.dpg_sram_bytes(), 0);
  // Direct writes besides the LMA window: state 1 then PG_MODE alone (no PG_EN on 5.0.x), the pause without a power wait, the ring with
  // RB1_EN, the read pointer copied into the write pointer, then the doorbell.
  std::vector<W> direct;
  for (const W& w : b.mmio.writes()) {
    if (w.offset != b.S1(0x0011) && w.offset != b.S1(0x0012)) direct.push_back(w);
  }
  const std::vector<W> expected = {
      {b.S1(kPower), 0x1}, {b.S1(kPower), 0x5},
      {b.S1(kPause), 4},
      {b.S1(0x012A), static_cast<uint32_t>(kRing)}, {b.S1(0x012B), 0x80}, {b.S1(0x012C), 1024},
      {b.S1(kRbEnable), 0}, {b.S1(kRptr), 0}, {b.S1(kWptr), 0}, {b.S1(kWptr), 0x30}, {b.S1(kRbEnable), 4},
      {b.S1(kDb), (kDoorbell << 2) | (1u << 30)},
  };
  CHECK(direct.size() == expected.size());
  for (size_t i = 0; i < expected.size() && i < direct.size(); ++i) {
    CHECK_EQ(direct[i].offset, expected[i].offset);
    CHECK_EQ(direct[i].value, expected[i].value);
  }
  CHECK_EQ(b.mmio.read_count(b.S1(kPower)), 2);   // the two updates of step 1; no wait before the pause request
  CHECK_EQ(b.mode_at_base, fwshared::kQueueRingReset);   // 5.0.x set it before the pause (step 14)
  CHECK_EQ(b.vcn.ring_wptr(), 0x30);
  CHECK(b.vcn.program_doorbell(c) == EngineStatus::BadConfig);   // 5.0.x write it in the start
}

void test_502_marker_and_wptr() {
  Bench b(k50, FwSharedKind::Vcn5);
  b.model_pause(1);
  drivertest::FakeAmdVideoPsp psp;
  static uint32_t sram[2 * kVcn403DpgRecords];
  b.mmio.define(b.S1(kRptr)).on_read([](uint64_t) { return uint64_t{0x30}; });
  b.mmio.define(b.S1(kWptr)).on_read([](uint64_t) { return uint64_t{0x18}; });
  AmdVideoVcn403Config c = config({5, 0, 2}, &b.shared);
  c.aid = 1;
  c.physical_instance = 5;
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn403DpgRecords);
  c.dpg_sram_address = kSram;
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  CHECK_EQ(sram[0], 0xDEADBEEF);
  CHECK_EQ(sram[1], 5);                        // 5.0.2: the physical instance
  CHECK_EQ(sram[2], i50(0x01D6));              // then the VCPU, no clock gating
  CHECK_EQ(sram[3], 0x1FF00200);
  CHECK_EQ(psp.bytes, (1 + 3 + 16 + 1 + 3) * 8);   // marker, 3, windows, GFX10, 3
  CHECK_EQ(b.mmio.writes_to(b.S1(kWptr)).size(), 1);   // the write pointer is only read back
  CHECK_EQ(b.vcn.ring_wptr(), 0x18);
  CHECK_EQ(psp.instance, 0);
  // 5.0.1 records the AID.
  Bench b1(k50, FwSharedKind::Vcn5);
  b1.model_pause(1);
  c.version = {5, 0, 1};
  c.shared = &b1.shared;
  CHECK(b1.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  CHECK_EQ(sram[1], 1);
}

// ---- Pause forms, failures, stops

void test_pause_and_failures() {
  {
    // 4.0.3: the pause waits for state 1 first; unpause and pause again from outside.
    Bench b(k403, FwSharedKind::Vcn4);
    b.model_pause(3);
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::BadConfig);   // not in DPG
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    CHECK(b.vcn.dpg_paused());
    const uint64_t writes = b.mmio.write_count();
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);   // already paused: nothing written
    CHECK_EQ(b.mmio.write_count(), writes);
    CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{b.S1(kPause), 0}}, writes));
    CHECK(!b.vcn.dpg_paused());
    const uint64_t reads = b.mmio.read_count(b.S1(kPower));
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.read_count(b.S1(kPower)), reads + 1);   // one read of the state-1 wait
    CHECK(b.vcn.dpg_paused());
  }
  {
    // 4.0.3: a power state that never reaches 1 refuses the pause before any request; the start leaves the ring alone.
    Bench b(k403, FwSharedKind::Vcn4);
    b.mmio.define(b.S1(kPower)).on_read([](uint64_t v) { return (v & ~uint64_t{3}) | 2; });
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.writes_to(b.S1(kPause)).empty());
    CHECK(b.mmio.writes_to(b.S1(0x00EA)).empty());
    CHECK(b.vcn.dpg_active() && !b.vcn.dpg_paused());
  }
  {
    // 5.0.1: a firmware that never acknowledges: the request is withdrawn, the ring not started.
    Bench b(k50, FwSharedKind::Vcn5);
    const AmdVideoVcn403Config c = config({5, 0, 1}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.writes_to(b.S1(kPause)) == std::vector<uint64_t>({4, 0}));
    CHECK_EQ(b.mmio.read_count(b.S1(kPause)), 1 + 100000);
    CHECK(b.mmio.writes_to(b.S1(0x012A)).empty());
    CHECK(!b.vcn.dpg_paused());
    // The stop then takes the DPG path: no pause to withdraw, state 1, the (never started) ring is empty, PG_MODE cleared.
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.peek(b.S1(kPower)) & 4, 0);
  }
  {
    // The PSP refuses the image: dynamic mode cleared again, no pause, no ring.
    Bench b(k403, FwSharedKind::Vcn4);
    drivertest::FakeAmdVideoPsp psp;
    psp.accept = false;
    static uint32_t sram[2 * kVcn403DpgRecords];
    AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn403DpgRecords);
    c.dpg_sram_address = kSram;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::LoadFailed);
    CHECK_EQ(b.mmio.peek(b.S1(kPower)) & 4, 0);
    CHECK(b.mmio.writes_to(b.S1(kPause)).empty());
    CHECK(!b.vcn.dpg_active());
  }
  {
    // A register space too short for the LMA window: RegisterFault, PG_MODE cleared again (the power register is reachable).
    RegisterModel mmio{"short", (uint64_t{kAid0} + 0x0011) * 4};
    drivertest::FakeDriverTime time;
    const uint32_t bases[2] = {0, kAid0};
    AmdVideoRegisters regs(mmio, ArrayView<const uint32_t>(bases, 2));
    AmdVideoVcn403 vcn(regs, time);
    alignas(8) static uint32_t mem[256];
    FwShared shared;
    CHECK(FwShared::bind(ByteView(reinterpret_cast<uint8_t*>(mem), sizeof(mem)), FwSharedKind::Vcn4, &shared));
    const AmdVideoVcn403Config c = config({4, 0, 3}, &shared);
    CHECK(vcn.start_dpg(c, nullptr) == EngineStatus::RegisterFault);
    CHECK_EQ(mmio.peek((uint64_t{kAid0} + kPower) * 4) & 4, 0);
    CHECK(!vcn.dpg_active());
  }
  {
    // DPG stop with a ring that never drains: Busy, DPG stays on.
    Bench b(k403, FwSharedKind::Vcn4);
    b.model_pause(3);
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    b.mmio.poke(b.S1(kWptr), 0x40);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.vcn.dpg_active());
    CHECK((b.mmio.peek(b.S1(kPower)) & 4) != 0);
  }
}

// ---- Without DPG

void test_403_start_and_stop() {
  Bench b(k403, FwSharedKind::Vcn4);
  const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  CHECK(b.vcn.start(c) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  const uint64_t stack = kBuffer + l.stack.offset, context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const std::vector<W> expected = {
      {b.S1(0x0143), 4},                                                   // UVD_BUSY
      {b.S1(0x00C2), 0xFFFFF904}, {b.S1(0x00C1), 0}, {b.S1(0x00C2), 0x40000104}, {b.S1(0x00C4), 0x1FEFFFF}, {b.S1(0x00C6), 0x400},
      {b.S1(0x0196), kBlkRst | kClkEn}, {b.S1(0x00E1), 0x5}, {b.S1(0x02AE), 0}, {b.S1(0x0147), 0}, {b.S1(0x02B0), 0x203100},
      {b.S1(0x01D4), 0x10}, {b.S1(0x01D6), 0x04030201}, {b.S1(0x01D8), 0x04030201}, {b.S1(0x01DA), 0x88},
      {b.S1(0x0244), static_cast<uint32_t>(kTmr)}, {b.S1(0x0245), 0x80}, {b.S1(0x0180), l.firmware.offset_register},
      {b.S1(0x0181), l.firmware.size_register},
      {b.S1(0x0270), static_cast<uint32_t>(stack)}, {b.S1(0x0271), 0x80}, {b.S1(0x0182), 0}, {b.S1(0x0183), l.stack.size_register},
      {b.S1(0x0274), static_cast<uint32_t>(context)}, {b.S1(0x0275), 0x80}, {b.S1(0x0184), 0}, {b.S1(0x0185), l.context.size_register},
      {b.S1(0x0240), static_cast<uint32_t>(shared)}, {b.S1(0x0241), 0x80}, {b.S1(0x0192), 0}, {b.S1(0x0193), l.shared.size_register},
      {b.S1(0x0041), 0x242}, {b.S1(0x0042), 0x242},                        // GFX8 and GFX10 on 4.0.3
      {b.S1(0x0106), 0}, {b.S1(0x0196), kClkEn},                           // VCPU unblocked and out of BLK_RST: it boots
      {b.S1(0x00E1), 0x7}, {b.S1(0x0143), 2},
      {b.S1(0x00EA), static_cast<uint32_t>(kRing)}, {b.S1(0x00EB), 0x80}, {b.S1(0x00EC), 1024},
      {b.S1(kRbEnable), 0}, {b.S1(kRptr), 0}, {b.S1(kWptr), 0}, {b.S1(kRbEnable), 1},
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(l.firmware.offset_register, 0);   // PSP load: offset 0
  CHECK_EQ(b.mode_at_wptr, fwshared::kQueueRingReset);
  CHECK(!b.vcn.dpg_active());

  const uint64_t from = b.mmio.write_count();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  const std::vector<W> stop = {
      {b.S1(0x02AE), 0x100}, {b.S1(0x0106), kVcpuDis}, {b.S1(0x0196), kBlkRst | kClkEn}, {b.S1(0x0196), kBlkRst},
      {b.S1(0x0147), 0x2000}, {b.S1(0x0147), 0x2004}, {b.S1(0x0143), 0},
      {b.S1(0x00C2), 0x40000104}, {b.S1(0x00C2), 0xFFFFF904}, {b.S1(0x00C6), 0x7FF},   // clock gating on; no tile gating (SMU)
  };
  CHECK(b.mmio.wrote_exactly(stop, from));
  if (!b.mmio.wrote_exactly(stop, from)) b.mmio.dump_writes();
  uint8_t m = 0;
  CHECK(b.shared.queue_mode(SharedQueue::Unified, &m) && m == fwshared::kQueueDpgHoldOff);
}

void test_501_start_and_boot_delays() {
  {
    // 5.0.1 without DPG: no clock gating, MPC or GFX8; RING_RESET before the ring; the doorbell last; then a stop without clock gating.
    Bench b(k50, FwSharedKind::Vcn5);
    AmdVideoVcn403Config c = config({5, 0, 1}, &b.shared);
    c.mgcg = false;
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(b.S1(0x0041)).empty());
    CHECK_EQ(b.mmio.writes_to(b.S1(0x0042)).size(), 1);
    CHECK_EQ(b.mode_at_base, fwshared::kQueueRingReset);
    CHECK_EQ(b.mmio.peek(b.S1(kRbEnable)), 4);
    CHECK_EQ(b.mmio.peek(b.S1(kDb)), (kDoorbell << 2) | (1u << 30));
    const std::vector<W> writes = b.mmio.writes();
    CHECK(!writes.empty() && writes.back().offset == b.S1(kDb));
    const uint64_t from = b.mmio.write_count();
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK_EQ(b.mmio.write_count() - from, 7);
  }
  // Boot poll delays: two failed attempts of 100 polls, each followed by the 10 ms + 10 ms BLK_RST pulse.
  const struct {
    IpVersion version;
    const Offsets* o;
    FwSharedKind kind;
    uint64_t poll;
  } cases[] = {{{4, 0, 3}, &k403, FwSharedKind::Vcn4, 10'000}, {{5, 0, 1}, &k50, FwSharedKind::Vcn5, 100'000},
               {{5, 0, 2}, &k50, FwSharedKind::Vcn5, 1'000'000}};
  for (const auto& t : cases) {
    Bench b(*t.o, t.kind);
    b.boots_after = 2;
    AmdVideoVcn403Config c = config(t.version, &b.shared);
    c.mgcg = true;   // 4.0.3: no clock-gating wait in the timing
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    CHECK_EQ(b.releases, 3);
    CHECK_EQ(b.time.total_delay_us(), 2 * (99 * t.poll + 20'000));
    CHECK_EQ(vcn403_boot_poll_us(vcn_model(t.version)), t.poll);
  }
  CHECK_EQ(vcn403_boot_poll_us(VcnModel::Vcn40), 0);
  {
    // Never boots: ten attempts, the VCPU blocked and held in reset with its clock off, status 0, no ring, no doorbell.
    Bench b(k50, FwSharedKind::Vcn5);
    b.never_boots = true;
    const AmdVideoVcn403Config c = config({5, 0, 2}, &b.shared);
    CHECK(b.vcn.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.releases, 11);
    CHECK_EQ(b.mmio.read_count(b.S1(0x0183)), 1 + 1000);
    CHECK((b.mmio.peek(b.S1(0x01D6)) & (kBlkRst | kClkEn)) == kBlkRst);
    CHECK((b.mmio.peek(b.S1(0x0146)) & kVcpuDis) != 0);
    CHECK_EQ(b.mmio.peek(b.S1(0x0183)), 0);
    CHECK(b.mmio.writes_to(b.S1(0x012A)).empty());
    CHECK(b.mmio.writes_to(b.S1(kDb)).empty());
  }
  {
    // 4.0.3 clock gating that never releases: PowerTimeout, busy mark cleared, nothing booted.
    Bench b(k403, FwSharedKind::Vcn4);
    b.mmio.define(b.S1(0x00C1)).on_read([](uint64_t) { return uint64_t{1}; });
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    CHECK(b.vcn.start(c) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.peek(b.S1(0x0143)), 0);
    CHECK_EQ(b.releases, 0);
  }
}

void test_stop_refusals_and_config() {
  {
    Bench b(k403, FwSharedKind::Vcn4);
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    b.mmio.define(b.S1(0x0143)).on_read([](uint64_t) { return uint64_t{6}; });
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK_EQ(b.mmio.write_count(), 0);
  }
  {
    Bench b(k403, FwSharedKind::Vcn4);
    b.mmio.set_dead(true);
    const AmdVideoVcn403Config c = config({4, 0, 3}, &b.shared);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
  }
  Bench b(k403, FwSharedKind::Vcn4);
  drivertest::FakeAmdVideoPsp psp;
  static uint32_t sram[2 * kVcn403DpgRecords];
  const AmdVideoVcn403Config good = config({4, 0, 3}, &b.shared);
  CHECK(b.vcn.check(good) == EngineStatus::Ok);
  AmdVideoVcn403Config c = good;
  c.version = {4, 0, 0};
  CHECK(b.vcn.check(c) == EngineStatus::Unsupported);   // AmdVideoVcn4's
  CHECK(b.vcn.stop(c) == EngineStatus::Unsupported);
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Unsupported);
  CHECK(b.vcn.program_doorbell(c) == EngineStatus::Unsupported);
  c = good;
  c.version = {5, 0, 1};   // a VCN 4 fw_shared on 5.0.1
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.ring = kRing + 32;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.ring_bytes = 100;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.doorbell = 1u << 26;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  CHECK(b.vcn.program_doorbell(c) == EngineStatus::BadConfig);
  c = good;
  c.psp_tmr = 0;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.psp_load = false;   // the layout was made for PSP load
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.vcpu_buffer = kBuffer + 0x800;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  c = good;
  c.shared = nullptr;
  CHECK(b.vcn.check(c) == EngineStatus::BadConfig);
  CHECK(b.vcn.stop(c) == EngineStatus::BadConfig);
  // SRAM refusals: too small, unaligned address, no PSP, driver-loaded firmware.
  c = good;
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn403DpgRecords - 2);
  c.dpg_sram_address = kSram;
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn403DpgRecords);
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);
  CHECK(b.vcn.check_dpg(c, nullptr) == EngineStatus::BadConfig);
  c.dpg_sram_address = kSram + 2;
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
  c.dpg_sram_address = kSram;
  if (!vcn_layout(VcnModel::Vcn403, 0x40000, false, 0, &c.layout)) printf("layout refused\n");
  c.psp_load = false;
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::BadConfig);
  CHECK_EQ(b.mmio.write_count(), 0);
  CHECK_EQ(psp.calls, 0);
}

}  // namespace

int main() {
  test_normalization();
  test_403_dpg_sram();
  test_501_dpg_lma();
  test_502_marker_and_wptr();
  test_pause_and_failures();
  test_403_start_and_stop();
  test_501_start_and_boot_delays();
  test_stop_refusals_and_config();
  if (g_failed != 0) {
    printf("AmdVideoVcn403Test: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcn403Test: all passed\n");
  return 0;
}
