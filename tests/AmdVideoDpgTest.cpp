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

// Host test of the DPG part of the AMD video unit against docs/Hardware/AMD/VideoCodecs.md sections 6, 7.7, 15.3 and 15.4: internal
// offsets worked out by hand from the SOC address constants of each generation, the LMA window (VCN 2.0+ and the VCN 1.0 form with its
// mask register), the SRAM recorder and its overflow, the VCN 2.0 DPG start written through the LMA window and recorded into an SRAM image
// for the PSP (every write and record in order), a PSP that refuses the image, DPG pause and unpause with their handshakes, the decode
// write pointer in DPG, the DPG stop, and every timeout of those sequences.
#include <stdio.h>
#include <vector>
#include "FakeAmdVideoPsp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Navi 10's UVD bases: segment 0 at dword 0x7800, segment 1 at 0x7E00 (byte 0x1F800, the start of the always-on window).
constexpr uint32_t kBase0 = 0x7800, kBase1 = 0x7E00;
const uint32_t kBases[2] = {kBase0, kBase1};
constexpr uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }
// By hand: segment-1 dword d sits at byte 0x1F800 + 4d; below 0x1FA00 (d < 0x80) it is in the always-on window (IP 0x30000), above in the
// video window (IP 0).
constexpr uint32_t internal20(uint32_t d) { return d >= 0x80 ? d - 0x80 : 0xC000 + d; }

// ---- Internal offsets, LMA writes, the recorder

void test_internal_offsets() {
  DpgAddressMap m;
  CHECK(dpg_address_map(VcnModel::Vcn20, &m));
  CHECK_EQ(m.video, 0x1FA00);
  CHECK_EQ(m.aon, 0x1F800);
  CHECK_EQ(m.video1, 0x48200);
  CHECK_EQ(m.aon1, 0x48000);
  CHECK_EQ(dpg_internal_offset(m, S1(0x0004)), 0xC004);          // UVD_POWER_STATUS
  CHECK_EQ(dpg_internal_offset(m, S1(0x0258)), 0x01D8);          // UVD_VCPU_CNTL
  CHECK_EQ(dpg_internal_offset(m, 0x1FA00 + 0x25FC), 0x097F);    // last dword of the video window
  CHECK_EQ(dpg_internal_offset(m, 0x1FA00 + 0x2600), (0x1FA00 + 0x2600) >> 2);   // past it: the low 20 bits
  CHECK_EQ(dpg_internal_offset(m, 0x48200 + 0x40), 0x10);        // second instance's video window
  CHECK_EQ(dpg_internal_offset(m, 0x48000 + 0x40), 0xC010);      // and its always-on window
  CHECK_EQ(dpg_internal_offset(m, 0x1F7FC), 0x1F7FC >> 2);       // just below the always-on window
  CHECK_EQ(dpg_internal_offset(m, 0x10001FA04ull), 0x1);         // only the low 20 bits of the address count
  CHECK(dpg_address_map(VcnModel::Vcn30, &m) && m.video == 0x1FA00);
  CHECK(dpg_address_map(VcnModel::Vcn25, &m) && m.video1 == 0x48200);
  CHECK(dpg_address_map(VcnModel::Vcn40, &m) && m.video == 0x1FB00 && m.video1 == 0x48300 && m.aon == 0x1F800);
  CHECK_EQ(dpg_internal_offset(m, 0x1FB00 + 0x10), 0x4);
  CHECK_EQ(dpg_internal_offset(m, 0x1FA00), 0xC080);             // on 4.0 this byte is still always-on
  CHECK(dpg_address_map(VcnModel::Vcn405, &m) && m.video == 0x1FB00);
  CHECK(dpg_address_map(VcnModel::Vcn50, &m) && m.video == 0x1FC00 && m.aon == 0x1F800 && m.video1 == 0x48300 && m.aon1 == 0x48000);
  CHECK(!dpg_address_map(VcnModel::Vcn10, &m));
  CHECK(dpg_address_map(VcnModel::Vcn403, &m) && m.video == 0x1FB00);   // normalized first (AmdVideoVcn403Test)
  CHECK(dpg_address_map(VcnModel::Vcn501, &m) && m.video == 0x1FC00);
  CHECK(!dpg_address_map(VcnModel::None, &m));
}

void test_recorder() {
  uint32_t buffer[5] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA};
  DpgSramRecorder rec(ArrayView<uint32_t>(buffer, 5));
  CHECK(rec.empty() && rec.fits(2) && !rec.fits(3));
  rec.record(0x10, 0x1234);
  rec.record(0x20, 0x5678);
  CHECK_EQ(rec.records(), 2);
  CHECK_EQ(rec.bytes(), 16);
  CHECK(!rec.overflow());
  rec.record(0x30, 0x9);   // one dword left: no room for a pair
  CHECK(rec.overflow());
  CHECK_EQ(rec.records(), 2);
  CHECK_EQ(buffer[0], 0x10);
  CHECK_EQ(buffer[3], 0x5678);
  CHECK_EQ(buffer[4], 0xAA);
  rec.restart();
  CHECK(rec.empty() && !rec.overflow());
  DpgSramRecorder none;
  none.record(1, 2);
  CHECK(none.overflow());
}

void test_lma_writer() {
  RegisterModel mmio{"mmio", 0x40000};
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  {
    DpgWriter w(regs, VcnModel::Vcn20, nullptr);
    CHECK(w.valid() && !w.indirect());
    w.write(reg::vcn20::kUvdVcpuCntl, 0x0FF20200);
    CHECK(!w.fault());
    CHECK(mmio.wrote_exactly({{S1(0x0012), 0x0FF20200}, {S1(0x0011), 0x01D80001}}));   // DATA, then CTL = READ_WRITE | 0x1D8 << 16
  }
  {
    // VCN 1.0: DATA, MASK = all lanes, CTL = READ_WRITE | absolute dword << 16 (SRAM_SEL 0).
    mmio.clear_log();
    DpgWriter w(regs, VcnModel::Vcn10, nullptr);
    CHECK(w.valid());
    w.write(reg::vcn10::kUvdPowerStatus, 0x5);
    CHECK(mmio.wrote_exactly({{S1(0x00D2), 0x5}, {S1(0x00D3), 0xFFFFFFFF}, {S1(0x00D1), ((kBase1 + 0x00C4u) << 16) | 1}}));
    uint32_t sram[8];
    DpgSramRecorder rec(ArrayView<uint32_t>(sram, 8));
    DpgWriter none(regs, VcnModel::Vcn10, &rec);   // VCN 1.0 has no SRAM path
    CHECK(!none.valid());
    none.write(reg::vcn10::kUvdPowerStatus, 1);
    CHECK(none.fault());
    CHECK(rec.empty());
  }
  {
    // VCN 4.0.5: READ_WRITE_ADDR is bits 31:14; the internal offset of UVD_POWER_STATUS (0x0002 at 0x1F800 + 8) is 0xC002.
    mmio.clear_log();
    DpgWriter w(regs, VcnModel::Vcn405, nullptr);
    w.write(reg::vcn405::kUvdPowerStatus, 7);
    CHECK(mmio.wrote_exactly({{S1(0x0012), 7}, {S1(0x0011), (0xC002u << 14) | 1}}));
    uint32_t off = 0;
    CHECK(w.internal_offset(reg::vcn405::kUvdPowerStatus, &off) && off == 0xC002);
  }
  {
    // An offset wider than the 16-bit address field of VCN 2.0 and an unreachable register: fault, nothing written.
    mmio.clear_log();
    const uint32_t far_bases[2] = {kBase0, 0x20000};   // segment 1 at byte 0x80000: outside every window, low 20 bits / 4 = 0x20000
    RegisterModel big{"big", 0x100000};
    AmdVideoRegisters far_regs{big, ArrayView<const uint32_t>(far_bases, 2)};
    DpgWriter w(far_regs, VcnModel::Vcn20, nullptr);
    w.write(reg::vcn20::kUvdPowerStatus, 1);
    CHECK(w.fault());
    CHECK_EQ(big.write_count(), 0);
    const uint32_t one[1] = {kBase0};
    AmdVideoRegisters short_regs{mmio, ArrayView<const uint32_t>(one, 1)};
    DpgWriter s(short_regs, VcnModel::Vcn20, nullptr);
    s.write(reg::vcn20::kUvdPowerStatus, 1);
    CHECK(s.fault());
    CHECK_EQ(mmio.write_count(), 0);
    DpgWriter n(regs, VcnModel::None, nullptr);
    CHECK(!n.valid());
  }
  {
    // Recorded: the pair lands in the buffer and nothing is written; a full buffer faults.
    mmio.clear_log();
    uint32_t sram[2];
    DpgSramRecorder rec(ArrayView<uint32_t>(sram, 2));
    DpgWriter w(regs, VcnModel::Vcn30, &rec);
    CHECK(w.indirect());
    w.write(reg::vcn30::kUvdPowerStatus, 3);
    CHECK(!w.fault());
    CHECK_EQ(sram[0], 0xC004);
    CHECK_EQ(sram[1], 3);
    w.write(reg::vcn30::kUvdPowerStatus, 4);
    CHECK(w.fault());
    CHECK_EQ(mmio.write_count(), 0);
  }
}

// ---- VCN 2.0 DPG start, pause, stop

alignas(8) uint32_t g_shared[1024];
ByteView shared_view() { return ByteView(reinterpret_cast<uint8_t*>(g_shared), sizeof(g_shared)); }

// VCN 2.0 segment-1 dwords.
constexpr uint32_t kPgfsm = 0x0000, kPgfsmStatus = 0x0001, kPower = 0x0004, kLmaCtl = 0x0011, kLmaData = 0x0012, kPause = 0x0014,
                   kScratch2 = 0x0016, kStatus = 0x026F, kRbCntl = 0x0269, kRbRptr = 0x0264, kRbWptr = 0x0265, kRbBarLo = 0x0629,
                   kRbBarHi = 0x0628, kWptrCntl = 0x0266, kRptrAddr = 0x026A;
constexpr uint32_t kEncRptr[2] = {0x05E9, 0x05E4}, kEncWptr[2] = {0x05EA, 0x05E5}, kEncLo[2] = {0x05E6, 0x05E1}, kEncHi[2] = {0x05E7, 0x05E2},
                   kEncSize[2] = {0x05E8, 0x05E3};
constexpr uint32_t kStall = 0x80000000u;

using FakePsp = drivertest::FakeAmdVideoPsp;

struct DpgBench {
  RegisterModel mmio{"mmio", 0x40000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs{mmio, ArrayView<const uint32_t>(kBases, 2)};
  AmdVideoVcn vcn{regs, time};
  FwShared shared;
  bool ack_pause = true, power_up_after_stall = true;
  // fw_shared queue modes seen when the ring registers were written.
  uint8_t decode_mode_at_wptr = 0xFF, general_mode_at_size = 0xFF, lowlatency_mode_at_size = 0xFF;
  bool stalled_at_wptr = false;

  DpgBench() {
    for (uint32_t& w : g_shared) w = 0;
    if (!FwShared::bind(shared_view(), FwSharedKind::Vcn1To3, &shared)) printf("bind failed\n");
    mmio.define(S1(kPgfsm)).on_write([this](uint64_t v) {
      uint64_t s = 0;
      for (uint32_t shift = 0; shift < 32; shift += 2) {
        if (((v >> shift) & 3) == 2) s |= uint64_t{2} << shift;
      }
      mmio.poke(S1(kPgfsmStatus), s);
    });
    // The firmware acknowledges a pause request at once (or never).
    mmio.define(S1(kPause)).on_write([this](uint64_t v) {
      if (ack_pause) mmio.poke(S1(kPause), (v & 4) ? (v | 8) : (v & ~uint64_t{8}));
    });
    // Leaving the stall while paused powers the engine up (state 2).
    mmio.define(S1(kPower)).on_write([this](uint64_t v) {
      if (power_up_after_stall && (v & kStall) == 0 && (mmio.peek(S1(kPause)) & 4) != 0) mmio.poke(S1(kPower), (v & ~uint64_t{3}) | 2);
    });
    mmio.define(S1(kRbWptr)).on_write([this](uint64_t) {
      uint8_t m = 0;
      decode_mode_at_wptr = shared.queue_mode(SharedQueue::Decode, &m) ? m : 0xEE;
      stalled_at_wptr = (mmio.peek(S1(kPower)) & kStall) != 0;
    });
    mmio.define(S1(kEncSize[0])).on_write([this](uint64_t) {
      uint8_t m = 0;
      general_mode_at_size = shared.queue_mode(SharedQueue::EncodeGeneral, &m) ? m : 0xEE;
    });
    mmio.define(S1(kEncSize[1])).on_write([this](uint64_t) {
      uint8_t m = 0;
      lowlatency_mode_at_size = shared.queue_mode(SharedQueue::EncodeLowLatency, &m) ? m : 0xEE;
    });
  }
  std::vector<W> lma(uint32_t dword, uint32_t value) const {
    return {{S1(kLmaData), value}, {S1(kLmaCtl), (internal20(dword) << 16) | 1}};
  }
};

constexpr uint64_t kBuffer = 0x8000100000ull, kRing = 0x8000400000ull, kEnc0 = 0x8000500000ull, kEnc1 = 0x8000501000ull;
constexpr uint64_t kSramAddress = 0x8000600000ull;

AmdVideoVcnConfig dpg_config(const FwShared* shared) {
  AmdVideoVcnConfig c;
  c.model = VcnModel::Vcn20;
  c.vcpu_buffer = kBuffer;
  if (!vcn_layout(VcnModel::Vcn20, 0x40000, false, 0, &c.layout)) printf("layout refused\n");
  c.shared = shared;
  c.gb_addr_config = 0x00000242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  c.encode[0] = {kEnc0, 4096, 0};
  c.encode[1] = {kEnc1, 2048, 0};
  return c;
}

// The (dword, value) pairs of 7.7 steps 3 to 12 for the configuration above (driver load). With `indirect` the firmware window's size and
// the stack window's address are 0: the PSP fills them.
std::vector<std::pair<uint32_t, uint32_t>> start_writes(bool indirect, bool mgcg) {
  const uint64_t stack = kBuffer + 0x41000, context = stack + 0x20000, shared = context + 0x80000;
  return {
      {0x01EC, mgcg ? 0x105u : 0x104u}, {0x01EA, 0}, {0x05A4, 1}, {0x05A6, 0},   // 3: CGC_CTRL timing only, gates off, SUVD gate 1
      {0x0258, 0x0FF20200},                                                     // 4: PRB_TIMEOUT_VAL 0xFF | CLK_EN | MIF_WR_LOW_THRESHOLD_BP
      {0x0200, 0},                                                              // 5
      {0x0226, 0x00307308},                                                     // 6
      {0x0237, 0x10}, {0x0239, 0x04030201}, {0x023B, 0x04030201}, {0x023D, 0x88},   // 7
      {0x061F, static_cast<uint32_t>(kBuffer)}, {0x061E, 0x80}, {0x0242, 32}, {0x0243, indirect ? 0u : 0x41000u},   // 8: firmware
      {0x05AC, indirect ? 0u : static_cast<uint32_t>(stack)}, {0x05AD, indirect ? 0u : 0x80u}, {0x0244, 0}, {0x0245, 0x20000},   // stack
      {0x05B0, static_cast<uint32_t>(context)}, {0x05B1, 0x80}, {0x0246, 0}, {0x0247, 0x80000},                       // context
      {0x0623, static_cast<uint32_t>(shared)}, {0x0622, 0x80}, {0x0254, 0}, {0x0255, 0x1000},                         // NC0
      {0x004A, 0x242},                                                          //    UVD_GFX10_ADDR_CONFIG (always-on window)
      {0x026C, 0x10}, {0x026B, 0x3},                                            // 9
      {0x0260, 0},                                                              // 10
      {0x01FD, 0x3E0000},                                                       // 11: RE_OFLD_MIF_WR_REQ_NUM = 0x1F
      {0x0200, 2},                                                              // 12: VCPU_EN (bit 1)
  };
}

// The direct writes of step 14 after a start from UVD_POWER_STATUS = `power` (PG_MODE | PG_EN set).
std::vector<W> ring_writes(uint32_t power) {
  return {
      {S1(kRbCntl), 0x1101010C}, {S1(kPower), power | kStall}, {S1(kWptrCntl), 0}, {S1(kRptrAddr), 0x20},
      {S1(kRbBarLo), static_cast<uint32_t>(kRing)}, {S1(kRbBarHi), 0x80}, {S1(kRbRptr), 0}, {S1(kScratch2), 0}, {S1(kRbWptr), 0},
      {S1(kPower), power},
  };
}

void test_start_lma() {
  DpgBench b;
  const AmdVideoVcnConfig c = dpg_config(&b.shared);
  CHECK(b.vcn.check_dpg(c, nullptr) == EngineStatus::Ok);
  CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
  std::vector<W> expected = {{S1(kPower), 0x1}, {S1(kPgfsm), 0xAAAAA}, {S1(kPower), 0x105}};   // 1: tiles off, then PG_MODE | PG_EN
  for (const auto& [dword, value] : start_writes(false, false)) {
    for (const W& w : b.lma(dword, value)) expected.push_back(w);
  }
  for (const W& w : ring_writes(0x105)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK(b.mmio.violations().empty());
  CHECK_EQ(expected.size(), 3 + 2 * kVcn20DpgRecords + 10);
  CHECK(b.vcn.dpg_active() && !b.vcn.dpg_paused());
  CHECK_EQ(b.vcn.dpg_sram_bytes(), 0);
  // The decode ring was set inside the stall and the ring-reset handshake; nothing is left set afterwards.
  CHECK_EQ(b.decode_mode_at_wptr, fwshared::kQueueRingReset);
  CHECK(b.stalled_at_wptr);
  uint8_t m = 0xFF;
  CHECK(b.shared.queue_mode(SharedQueue::Decode, &m) && m == 0);
  // No encode ring is programmed by the DPG start, and there is no boot poll.
  for (uint32_t i = 0; i < 2; ++i) CHECK(b.mmio.writes_to(S1(kEncSize[i])).empty());
  CHECK_EQ(b.time.total_delay_us(), 0);
}

void test_start_indirect() {
  DpgBench b;
  FakePsp psp;
  AmdVideoVcnConfig c = dpg_config(&b.shared);
  std::vector<uint32_t> sram(2 * kVcn20DpgRecords + 6, 0xCDCDCDCD);
  c.dpg_sram = ArrayView<uint32_t>(sram.data(), sram.size());
  c.dpg_sram_address = kSramAddress;
  c.mgcg = true;
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  // Only the power writes and the ring are written; every engine register went into the image, in order, at its internal offset.
  std::vector<W> expected = {{S1(kPower), 0x1}, {S1(kPgfsm), 0xAAAAA}, {S1(kPower), 0x105}};
  for (const W& w : ring_writes(0x105)) expected.push_back(w);
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  const auto records = start_writes(true, true);
  CHECK_EQ(records.size(), kVcn20DpgRecords);
  for (uint32_t i = 0; i < records.size(); ++i) {
    CHECK_EQ(sram[2 * i], internal20(records[i].first));
    CHECK_EQ(sram[2 * i + 1], records[i].second);
  }
  CHECK_EQ(sram[2 * kVcn20DpgRecords], 0xCDCDCDCD);   // nothing past the records
  CHECK_EQ(psp.calls, 1);
  CHECK_EQ(psp.instance, 0);
  CHECK_EQ(psp.address, kSramAddress);
  CHECK_EQ(psp.bytes, kVcn20DpgRecords * 8);
  CHECK_EQ(b.vcn.dpg_sram_bytes(), kVcn20DpgRecords * 8);
  // PSP load with the image: the firmware window's address is the PSP's too (recorded 0, offset 0).
  DpgBench p;
  AmdVideoVcnConfig pc = dpg_config(&p.shared);
  pc.psp_load = true;
  pc.psp_tmr = 0x00F0000000ull;
  CHECK(vcn_layout(VcnModel::Vcn20, 0x40000, true, 0, &pc.layout));
  std::vector<uint32_t> image(2 * kVcn20DpgRecords);
  pc.dpg_sram = ArrayView<uint32_t>(image.data(), image.size());
  pc.dpg_sram_address = kSramAddress;
  pc.instance = 1;
  CHECK(p.vcn.start_dpg(pc, &psp) == EngineStatus::Ok);
  CHECK_EQ(image[2 * 11], internal20(0x061F));
  CHECK_EQ(image[2 * 11 + 1], 0);
  CHECK_EQ(image[2 * 12 + 1], 0);
  CHECK_EQ(image[2 * 13 + 1], 0);   // OFFSET0
  CHECK_EQ(image[2 * 15 + 1], 0);   // stack BAR low
  CHECK_EQ(image[2 * 19], internal20(0x05B0));
  CHECK_EQ(image[2 * 19 + 1], static_cast<uint32_t>(kBuffer + 0x20000));   // PSP load: the stack opens the buffer, the context follows it
  CHECK_EQ(psp.instance, 1);
  // The same PSP-loaded start through the LMA window programs the TMR address.
  DpgBench q;
  AmdVideoVcnConfig qc = pc;
  qc.shared = &q.shared;
  qc.dpg_sram = {};
  CHECK(q.vcn.start_dpg(qc, nullptr) == EngineStatus::Ok);
  CHECK(q.mmio.wrote_in_order({{S1(kLmaData), 0xF0000000u}, {S1(kLmaCtl), (internal20(0x061F) << 16) | 1}, {S1(kLmaData), 0},
                               {S1(kLmaCtl), (internal20(0x061E) << 16) | 1}, {S1(kLmaData), 0}, {S1(kLmaCtl), (internal20(0x0242) << 16) | 1},
                               {S1(kLmaData), 0x41000}}));
}

void test_start_refused() {
  {
    // The PSP refuses the image: dynamic mode is left again, no ring is programmed, the engine is not in DPG.
    DpgBench b;
    FakePsp psp;
    psp.accept = false;
    AmdVideoVcnConfig c = dpg_config(&b.shared);
    std::vector<uint32_t> sram(2 * kVcn20DpgRecords);
    c.dpg_sram = ArrayView<uint32_t>(sram.data(), sram.size());
    c.dpg_sram_address = kSramAddress;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::LoadFailed);
    CHECK(b.mmio.wrote_exactly({{S1(kPower), 0x1}, {S1(kPgfsm), 0xAAAAA}, {S1(kPower), 0x105}, {S1(kPower), 0x101}}));
    CHECK(!b.vcn.dpg_active());
    CHECK_EQ(b.vcn.dpg_sram_bytes(), 0);
  }
  {
    DpgBench b;
    FakePsp psp;
    const AmdVideoVcnConfig good = dpg_config(&b.shared);
    std::vector<uint32_t> sram(2 * kVcn20DpgRecords);
    AmdVideoVcnConfig c = good;
    c.dpg_sram = ArrayView<uint32_t>(sram.data(), sram.size() - 1);   // one dword short
    c.dpg_sram_address = kSramAddress;
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram = ArrayView<uint32_t>(sram.data(), sram.size());
    CHECK(b.vcn.check_dpg(c, nullptr) == EngineStatus::BadConfig);   // an image needs a PSP
    c.dpg_sram_address = kSramAddress + 2;
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram_address = 0;
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram_address = kSramAddress;
    c.instance = 2;
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
    c = good;
    c.model = VcnModel::Vcn10;
    CHECK(b.vcn.check_dpg(c, nullptr) == EngineStatus::Unsupported);   // VCN 1.0's DPG start is not in the document
    c.model = VcnModel::Vcn30;
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Unsupported);
    c = good;
    c.ring_bytes = 100;
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::BadConfig);
    CHECK_EQ(b.mmio.write_count(), 0);
    CHECK(b.vcn.pause_dpg(good, true) == EngineStatus::BadConfig);   // not in DPG
    CHECK_EQ(b.mmio.write_count(), 0);
  }
  {
    // A register space without segment 1's registers: the tiles cannot be gated, RegisterFault.
    RegisterModel small{"small", (uint64_t{kBase1} + 0x2) * 4};
    drivertest::FakeDriverTime time;
    AmdVideoRegisters regs{small, ArrayView<const uint32_t>(kBases, 2)};
    AmdVideoVcn vcn{regs, time};
    FwShared shared;
    for (uint32_t& w : g_shared) w = 0;
    CHECK(FwShared::bind(shared_view(), FwSharedKind::Vcn1To3, &shared));
    CHECK(vcn.start_dpg(dpg_config(&shared), nullptr) == EngineStatus::RegisterFault);
    CHECK(!vcn.dpg_active());
  }
  {
    // The tiles never gate: PowerTimeout, nothing past the PGFSM write.
    DpgBench b;
    b.mmio.define(S1(kPgfsmStatus)).on_read([](uint64_t) { return uint64_t{0}; });
    CHECK(b.vcn.start_dpg(dpg_config(&b.shared), nullptr) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{S1(kPower), 0x1}, {S1(kPgfsm), 0xAAAAA}}));
  }
}

// A started bench with the firmware having gated the engine (state 1).
void started(DpgBench& b, const AmdVideoVcnConfig& c) {
  if (b.vcn.start_dpg(c, nullptr) != EngineStatus::Ok) printf("start failed\n");
  b.mmio.poke(S1(kPower), 0x105);
  b.mmio.clear_log();
}

void test_pause() {
  DpgBench b;
  const AmdVideoVcnConfig c = dpg_config(&b.shared);
  started(b, c);
  b.mmio.poke(S1(kScratch2), 0x80000040);   // the firmware's copy of the decode write pointer
  b.mmio.poke(S1(kPause), 0x1);             // the JPEG request bit is kept
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  const std::vector<W> expected = {
      {S1(kPause), 0x5},                                                             // 2: NJ_PAUSE_DPG_REQ
      {S1(kPower), 0x105 | kStall},                                                  // 3
      {S1(kEncLo[0]), static_cast<uint32_t>(kEnc0)}, {S1(kEncHi[0]), 0x80}, {S1(kEncSize[0]), 1024}, {S1(kEncRptr[0]), 0}, {S1(kEncWptr[0]), 0},
      {S1(kEncLo[1]), static_cast<uint32_t>(kEnc1)}, {S1(kEncHi[1]), 0x80}, {S1(kEncSize[1]), 512}, {S1(kEncRptr[1]), 0}, {S1(kEncWptr[1]), 0},
      {S1(kRbWptr), 0x40},                                                           // 4: decode from UVD_SCRATCH2 & 0x7FFFFFFF
      {S1(kPower), 0x105},                                                           // 5: unstalled
  };
  CHECK(b.mmio.wrote_exactly(expected));
  if (!b.mmio.wrote_exactly(expected)) b.mmio.dump_writes();
  CHECK_EQ(b.mmio.peek(S1(kPower)) & 3, 2);
  CHECK(b.vcn.dpg_paused());
  CHECK_EQ(b.general_mode_at_size, fwshared::kQueueRingReset);
  CHECK_EQ(b.lowlatency_mode_at_size, fwshared::kQueueRingReset);
  CHECK_EQ(b.decode_mode_at_wptr, fwshared::kQueueRingReset);
  for (SharedQueue q : {SharedQueue::Decode, SharedQueue::EncodeGeneral, SharedQueue::EncodeLowLatency}) {
    uint8_t m = 0xFF;
    CHECK(b.shared.queue_mode(q, &m) && m == 0);
  }
  // Paused again: nothing written.
  b.mmio.clear_log();
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.write_count(), 0);
  // Unpause withdraws the request (the ACK bit read back is not written), with no wait.
  CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{S1(kPause), 0x1}}));
  CHECK(!b.vcn.dpg_paused());
  CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.write_count(), 1);
}

void test_pause_timeouts() {
  {
    // The engine never reaches state 1: nothing written, PowerTimeout after the full poll.
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.mmio.poke(S1(kPower), 0x106);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.write_count(), 0);
    CHECK_EQ(b.time.total_delay_us(), 99999);
    CHECK(!b.vcn.dpg_paused());
  }
  {
    // The firmware never acknowledges: the request is withdrawn again, no ring touched.
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.ack_pause = false;
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{S1(kPause), 0x4}, {S1(kPause), 0x0}}));
    CHECK(!b.vcn.dpg_paused());
  }
  {
    // The engine never powers up after the stall: the rings are programmed and the pause stands (unpause undoes it).
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.power_up_after_stall = false;
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK(b.vcn.dpg_paused());
    CHECK_EQ(b.mmio.writes_to(S1(kEncSize[1])).size(), 1);
    CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
  }
  {
    // A dead device.
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.mmio.set_dead(true);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
  }
}

void test_decode_wptr() {
  DpgBench b;
  const AmdVideoVcnConfig c = dpg_config(&b.shared);
  CHECK(b.vcn.set_decode_wptr(VcnModel::Vcn20, 0x30) == EngineStatus::Ok);   // not in DPG: the pointer alone
  CHECK(b.mmio.wrote_exactly({{S1(kRbWptr), 0x30}}));
  started(b, c);
  CHECK(b.vcn.set_decode_wptr(VcnModel::Vcn20, 0x48) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{S1(kScratch2), 0x80000048}, {S1(kRbWptr), 0x48}}));
  CHECK(b.vcn.set_decode_wptr(VcnModel::Vcn40, 1) == EngineStatus::Unsupported);
}

void test_stop() {
  {
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
    // Work done: every ring's read pointer equals its write pointer; the firmware gated the engine again.
    b.mmio.poke(S1(kEncWptr[0]), 0x20);
    b.mmio.poke(S1(kEncRptr[0]), 0x20);
    b.mmio.poke(S1(kRbWptr), 0x80000010);
    b.mmio.poke(S1(kRbRptr), 0x10);
    b.mmio.poke(S1(kPower), 0x105);
    b.mmio.clear_log();
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_exactly({{S1(kPause), 0x0}, {S1(kPower), 0x101}}));   // unpause, then PG_MODE off; nothing else
    CHECK(!b.vcn.dpg_active() && !b.vcn.dpg_paused());
    CHECK_EQ(b.mmio.read_count(S1(kRbRptr)), 1);
    // A second stop is the non-DPG one.
    b.mmio.clear_log();
    b.mmio.poke(S1(kStatus), 1);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
  }
  {
    // A ring that never drains refuses the stop with Busy and leaves DPG on.
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.mmio.poke(S1(kEncWptr[1]), 0x8);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.vcn.dpg_active());
    CHECK_EQ(b.mmio.write_count(), 0);   // not paused: no unpause write; PG_MODE stays
    CHECK_EQ(b.mmio.read_count(S1(kEncRptr[1])), 100000);
  }
  {
    // Never gated by the firmware.
    DpgBench b;
    const AmdVideoVcnConfig c = dpg_config(&b.shared);
    started(b, c);
    b.mmio.poke(S1(kPower), 0x106);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.vcn.dpg_active());
  }
}

}  // namespace

int main() {
  test_internal_offsets();
  test_recorder();
  test_lma_writer();
  test_start_lma();
  test_start_indirect();
  test_start_refused();
  test_pause();
  test_pause_timeouts();
  test_decode_wptr();
  test_stop();
  if (g_failed != 0) {
    printf("AmdVideoDpgTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoDpgTest: all passed\n");
  return 0;
}
