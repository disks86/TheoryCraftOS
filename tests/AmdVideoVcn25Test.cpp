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

// Host test of the VCN 2.5 / 2.6 / 3.0 bring-up (AmdVideoVcn25) against docs/Hardware/AMD/VideoCodecs.md sections 7.6 to 7.8, 9.2,
// 15.1 to 15.4 and the facts the status file records: the exact writes of a 2.5 start without DPG (anti-hang, clock gating, LMI_CTRL,
// MPC, windows with GFX8 twice, VCPU release, rings in their handshakes) and of its stop; the 3.0 differences (PGFSM, LMI soft resets,
// GFX10, SCRATCH2, fw_shared rb, no encode ring on 3.0.33); the exact SRAM records of a 2.6 DPG start with RAS and the direct writes
// around them; a 3.0 DPG start through the LMA window; both pause forms; both DPG stops; boot timeouts, refused waits, PSP refusals
// and refused configurations.
#include <stdio.h>
#include <vector>
#include "FakeAmdVideoPsp.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcn25.hpp"

using namespace hardware;
using namespace hardware::amd_video;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Segment 1 (VCN) at dword 0x7E00 (byte 0x1F800), as IP discovery reports it for instance 0.
constexpr uint32_t kBase1 = 0x7E00;
// DPG internal offsets by hand: video window from byte 0x1FA00 (segment dword 0x80), always-on window from 0x1F800 at IP 0x30000.
constexpr uint32_t i25(uint32_t d) { return d >= 0x80 ? d - 0x80 : 0xC000 + d; }

// Register dwords of segment 1 (the same on the 2.5 and 3.0 headers).
constexpr uint32_t kPgfsmConfig = 0x0000, kPgfsmStatus = 0x0001, kPower = 0x0004, kPause = 0x0014, kScratch2 = 0x0016,
                   kGfx8 = 0x0049, kGfx10 = 0x004A, kStatus = 0x0080, kSoftReset = 0x0084, kCgcGate = 0x0088, kCgcCtrl = 0x008A,
                   kSuvdGate = 0x008C, kSuvdCtrl = 0x008E, kVcpuIntEn = 0x0095, kMastint = 0x00A1, kSysIntEn = 0x00A2, kEncBaseLo = 0x00AA,
                   kEncBaseHi = 0x00AB, kEncSize = 0x00AC, kEncRptr = 0x00AD, kEncWptr = 0x00AE, kEnc2BaseLo = 0x00AF,
                   kEnc2BaseHi = 0x00B0, kEnc2Size = 0x00B1, kEnc2Rptr = 0x00B2, kEnc2Wptr = 0x00B3, kRbArb = 0x00C6, kSuvdGate2 = 0x00FF,
                   kOffset0 = 0x0140, kSize0 = 0x0141, kOffset1 = 0x0142, kSize1 = 0x0143, kOffset2 = 0x0144, kSize2 = 0x0145,
                   kNcOffset0 = 0x0152, kNcSize0 = 0x0153, kVcpuCntl = 0x0156, kIbCheck = 0x026B, kXxMask = 0x026C, kMpc = 0x02CC,
                   kMuxA0 = 0x02CE, kMuxB0 = 0x02D0, kMux = 0x02D2, kRbCntl = 0x02DE, kRbRptrAddr = 0x02DF, kRbRptr = 0x02E0,
                   kRbWptr = 0x02E1, kRbWptrCntl = 0x02E6, kRbBarLo = 0x0432, kRbBarHi = 0x0433, kNc0Lo = 0x0438, kNc0Hi = 0x0439,
                   kCacheLo = 0x043C, kCacheHi = 0x043D, kCache1Lo = 0x0468, kCache1Hi = 0x0469, kCache2Lo = 0x046C, kCache2Hi = 0x046D,
                   kLmiCtrl2 = 0x04A6, kLmiCtrl = 0x04A8, kLmiStatus = 0x04A9, kVmid = 0x04B0, kRasCntl = 0x04B9, kLmaData = 0x0012;

constexpr uint32_t kBlkRst = 1u << 28, kClkEn = 1u << 9, kVcpuDis = 1u << 3;

alignas(8) uint32_t g_shared[1024];
ByteView shared_view() { return ByteView(reinterpret_cast<uint8_t*>(g_shared), sizeof(g_shared)); }

constexpr uint64_t kBuffer = 0x8000100000ull, kRing = 0x8000400000ull, kEnc0 = 0x8000500000ull, kEnc1 = 0x8000502000ull,
                   kSram = 0x8000600000ull, kTmr = 0x8000800000ull;

struct Bench {
  uint32_t bases[2] = {0, kBase1};
  RegisterModel mmio{"mmio", 0x100000};
  drivertest::FakeDriverTime time;
  AmdVideoRegisters regs;
  AmdVideoVcn25 vcn{regs, time};
  FwShared shared;
  bool never_boots = false, never_idle = false;
  uint8_t mode_at_rptr = 0xFF, mode_at_enc = 0xFF;

  static uint64_t S1(uint32_t dword) { return (uint64_t{kBase1} + dword) * 4; }

  Bench() : regs(mmio, ArrayView<const uint32_t>(bases, 2)) {
    for (uint32_t& w : g_shared) w = 0;
    if (!FwShared::bind(shared_view(), FwSharedKind::Vcn1To3, &shared)) printf("bind failed\n");
    mmio.define(S1(kStatus)).on_read([this](uint64_t v) {
      const uint64_t cntl = mmio.peek(S1(kVcpuCntl));
      const bool running = !never_boots && (cntl & kClkEn) != 0 && (cntl & kBlkRst) == 0 && (mmio.peek(S1(kRbArb)) & kVcpuDis) == 0;
      if (never_idle) return v & ~uint64_t{2};
      return running ? (v | 2) : (v & ~uint64_t{2});
    });
    mmio.define(S1(kRbRptr)).on_write([this](uint64_t) {
      uint8_t m = 0;
      mode_at_rptr = shared.queue_mode(SharedQueue::Decode, &m) ? m : 0xEE;
    });
    mmio.define(S1(kEncBaseLo)).on_write([this](uint64_t) {
      uint8_t m = 0;
      mode_at_enc = shared.queue_mode(SharedQueue::EncodeGeneral, &m) ? m : 0xEE;
    });
    mmio.poke(S1(kPower), 0x3);
    mmio.poke(S1(kCgcCtrl), 0xBFFFF801);
    mmio.poke(S1(kCgcGate), 0x17FFFF);
    mmio.poke(S1(kSuvdCtrl), 0x3FF);
    mmio.poke(S1(kVcpuCntl), kBlkRst);
    mmio.poke(S1(kMastint), 0x7);
    mmio.poke(S1(kLmiCtrl), 0x2040);
    mmio.poke(S1(kLmiCtrl2), 0x100);
    mmio.poke(S1(kRbArb), kVcpuDis);
    mmio.poke(S1(kSoftReset), 0x2004);
    mmio.poke(S1(kLmiStatus), 0x24F);
  }

  // The firmware acknowledges a pause request at once; while paused the power state reads 2, else 1.
  void model_pause() {
    mmio.define(S1(kPause)).on_write([this](uint64_t v) {
      const bool req = (v & 4) != 0;
      mmio.poke(S1(kPause), req ? (v | 8) : (v & ~uint64_t{8}));
      const uint64_t p = mmio.peek(S1(kPower));
      mmio.poke(S1(kPower), (p & ~uint64_t{3}) | (req ? 2u : 1u));
    });
  }
};

AmdVideoVcn25Config config(IpVersion version, const FwShared* shared, bool psp) {
  AmdVideoVcn25Config c;
  c.version = version;
  c.power_gating = false;
  c.vcpu_buffer = kBuffer;
  c.psp_load = psp;
  c.psp_tmr = psp ? kTmr : 0;
  if (!vcn_layout(vcn_model(version), 0x40000, psp, 0, &c.layout)) printf("layout refused\n");
  c.shared = shared;
  c.gb_addr_config = 0x00000242;
  c.ring = kRing;
  c.ring_bytes = 4096;
  c.encode[0] = {kEnc0, 4096, 5};
  c.encode[1] = {kEnc1, 2048, 0};
  return c;
}

constexpr uint32_t kRbCntlValue = 12 | (1u << 8) | (1u << 16) | (1u << 24) | (1u << 28);
static_assert(kRbCntlValue == 0x1101010C);

uint32_t lo(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

// ---- 2.5 start without DPG, then its stop

void test_25_start_and_stop() {
  Bench b;
  const AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, false);
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  CHECK(b.vcn.start(c) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  const uint64_t stack = kBuffer + l.stack.offset, context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const std::vector<W> want = {
      {b.S1(kPower), 0x0}, {b.S1(kStatus), 0x4},                                       // anti-hang off, busy
      {b.S1(kCgcCtrl), 0xBFFFF904}, {b.S1(kCgcGate), 0}, {b.S1(kCgcCtrl), 0x104},      // clock gating off
      {b.S1(kSuvdGate), 0x1FEFFFF}, {b.S1(kSuvdCtrl), 0},
      {b.S1(kVcpuCntl), kBlkRst | kClkEn}, {b.S1(kMastint), 0x5}, {b.S1(kLmiCtrl), 0x203108},
      {b.S1(kMpc), 0x10}, {b.S1(kMuxA0), 0x04030201}, {b.S1(kMuxB0), 0x04030201}, {b.S1(kMux), 0x88},
      {b.S1(kCacheLo), lo(kBuffer)}, {b.S1(kCacheHi), hi(kBuffer)}, {b.S1(kOffset0), l.firmware.offset_register},
      {b.S1(kSize0), l.firmware.size_register},
      {b.S1(kCache1Lo), lo(stack)}, {b.S1(kCache1Hi), hi(stack)}, {b.S1(kOffset1), 0}, {b.S1(kSize1), l.stack.size_register},
      {b.S1(kCache2Lo), lo(context)}, {b.S1(kCache2Hi), hi(context)}, {b.S1(kOffset2), 0}, {b.S1(kSize2), l.context.size_register},
      {b.S1(kNc0Lo), lo(shared)}, {b.S1(kNc0Hi), hi(shared)}, {b.S1(kNcOffset0), 0}, {b.S1(kNcSize0), l.shared.size_register},
      {b.S1(kGfx8), 0x242}, {b.S1(kGfx8), 0x242},
      {b.S1(kLmiCtrl2), 0}, {b.S1(kRbArb), 0}, {b.S1(kVcpuCntl), kClkEn},             // VCPU released
      {b.S1(kMastint), 0x7}, {b.S1(kStatus), 0x2}, {b.S1(kVmid), 0},
      {b.S1(kRbCntl), kRbCntlValue}, {b.S1(kRbBarLo), lo(kRing)}, {b.S1(kRbBarHi), hi(kRing)}, {b.S1(kRbRptr), 0}, {b.S1(kRbWptr), 0},
      {b.S1(kEncRptr), 5}, {b.S1(kEncWptr), 5}, {b.S1(kEncBaseLo), lo(kEnc0)}, {b.S1(kEncBaseHi), hi(kEnc0)}, {b.S1(kEncSize), 1024},
      {b.S1(kEnc2Rptr), 0}, {b.S1(kEnc2Wptr), 0}, {b.S1(kEnc2BaseLo), lo(kEnc1)}, {b.S1(kEnc2BaseHi), hi(kEnc1)}, {b.S1(kEnc2Size), 512},
  };
  CHECK(b.mmio.wrote_exactly(want));
  if (!b.mmio.wrote_exactly(want)) b.mmio.dump_writes();
  CHECK_EQ(b.mode_at_rptr, fwshared::kQueueRingReset);
  CHECK_EQ(b.mode_at_enc, fwshared::kQueueRingReset);
  uint8_t m = 0xFF;
  CHECK(b.shared.queue_mode(SharedQueue::Decode, &m) && m == 0);
  CHECK(b.shared.queue_mode(SharedQueue::EncodeLowLatency, &m) && m == 0);
  CHECK_EQ(b.time.total_delay_us(), 0);   // booted on the first poll
  CHECK(!b.vcn.dpg_active());

  // Stop: no soft resets on 2.5; clock gating back on without MMSCH_MODE; anti-hang on.
  b.mmio.clear_log();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  const std::vector<W> stop = {
      {b.S1(kLmiCtrl2), 0x100}, {b.S1(kRbArb), kVcpuDis}, {b.S1(kVcpuCntl), kClkEn | kBlkRst}, {b.S1(kVcpuCntl), kBlkRst},
      {b.S1(kStatus), 0}, {b.S1(kCgcCtrl), 0x104}, {b.S1(kCgcCtrl), 0x3FFFF904}, {b.S1(kSuvdCtrl), 0x3FF}, {b.S1(kPower), 0x3},
  };
  CHECK(b.mmio.wrote_exactly(stop));
  if (!b.mmio.wrote_exactly(stop)) b.mmio.dump_writes();
  CHECK(b.mmio.writes_to(b.S1(kSoftReset)).empty());
}

// ---- 3.0 start without DPG: PGFSM, soft resets, GFX10, SCRATCH2, fw_shared rb; 3.0.33 without encode rings

void test_30_start_and_stop() {
  {
    Bench b;
    AmdVideoVcn25Config c = config({3, 0, 0}, &b.shared, true);
    c.mgcg = true;
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_in_order({{b.S1(kPgfsmConfig), b.mmio.writes_to(b.S1(kPgfsmConfig)).at(0)}, {b.S1(kStatus), 0x4},
                                 {b.S1(kCgcCtrl), 0xBFFFF905}, {b.S1(kVcpuCntl), kBlkRst | kClkEn}, {b.S1(kMastint), 0x5},
                                 {b.S1(kLmiCtrl2), 0}, {b.S1(kSoftReset), 0}, {b.S1(kLmiCtrl), 0x203140},
                                 {b.S1(kCacheLo), lo(kTmr)}, {b.S1(kOffset0), 0}, {b.S1(kGfx10), 0x242}, {b.S1(kRbArb), 0},
                                 {b.S1(kVcpuCntl), kClkEn}, {b.S1(kRbRptr), 0}, {b.S1(kScratch2), 0}, {b.S1(kRbWptr), 0},
                                 {b.S1(kEncRptr), 5}}));
    CHECK(b.mmio.writes_to(b.S1(kGfx8)).empty());
    CHECK_EQ(b.mmio.writes_to(b.S1(kGfx10)).size(), 1);
    CHECK(b.mmio.writes_to(b.S1(kSuvdGate2)) == std::vector<uint64_t>{0x1F});
    CHECK(b.mmio.writes_to(b.S1(kSuvdGate)) == std::vector<uint64_t>{0xFFFFBFFF});
    CHECK(b.mmio.writes_to(b.S1(kSuvdCtrl)) == std::vector<uint64_t>{0x40});   // UVD_SC_MODE is not the driver's
    uint32_t rptr = 1, wptr = 1;
    CHECK(b.shared.rb_pointers(&rptr, &wptr) && wptr == 0);
    // Stop: LMI_UMC then LMI soft reset; clock gating on with MMSCH_MODE and the 3.0 SUVD modes.
    b.mmio.clear_log();
    CHECK(b.vcn.stop(c) == EngineStatus::Ok);
    CHECK(b.mmio.wrote_in_order({{b.S1(kVcpuCntl), kBlkRst}, {b.S1(kSoftReset), 0x2000}, {b.S1(kSoftReset), 0x2004}, {b.S1(kStatus), 0},
                                 {b.S1(kCgcCtrl), 0x105}, {b.S1(kCgcCtrl), 0xBFFFF905}, {b.S1(kSuvdCtrl), 0x3003FFFF}}));
    CHECK(b.mmio.writes_to(b.S1(kPower)).empty());   // without power gating the gate writes nothing
  }
  {
    // 3.0.33: no encode ring is programmed (and none is checked).
    Bench b;
    AmdVideoVcn25Config c = config({3, 0, 33}, &b.shared, true);
    c.encode[0] = {};
    c.encode[1] = {};
    CHECK(b.vcn.check(c) == EngineStatus::Ok);
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    CHECK(b.mmio.writes_to(b.S1(kEncRptr)).empty() && b.mmio.writes_to(b.S1(kEnc2BaseLo)).empty());
    CHECK(b.mmio.writes_to(b.S1(kRbWptr)).size() == 1);
  }
  {
    // 3.0 with power gating: the PGFSM ungate waits for the tiles; a status that never comes refuses the start before any engine write.
    Bench b;
    AmdVideoVcn25Config c = config({3, 0, 0}, &b.shared, true);
    c.power_gating = true;
    b.mmio.poke(b.S1(kPgfsmStatus), 0);
    CHECK(b.vcn.start(c) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.writes_to(b.S1(kStatus)).empty());
  }
}

// ---- Failures without DPG

void test_failures() {
  {
    // A VCPU that never boots: ten attempts with 10 ms pulses, then blocked with its clock off.
    Bench b;
    b.never_boots = true;
    const AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, false);
    CHECK(b.vcn.start(c) == EngineStatus::BootTimeout);
    CHECK_EQ(b.time.total_delay_us(), 10ull * (99 * 10'000 + 2 * 10'000));
    CHECK((b.mmio.peek(b.S1(kVcpuCntl)) & (kBlkRst | kClkEn)) == kBlkRst);
    CHECK((b.mmio.peek(b.S1(kRbArb)) & kVcpuDis) != 0);
    CHECK_EQ(b.mmio.peek(b.S1(kStatus)), 0);
    CHECK(b.mmio.writes_to(b.S1(kRbCntl)).empty());
  }
  {
    // Clock gates that never release.
    Bench b;
    b.mmio.define(b.S1(kCgcGate)).on_read([](uint64_t) { return uint64_t{0x1}; });
    const AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, false);
    CHECK(b.vcn.start(c) == EngineStatus::PowerTimeout);
    CHECK_EQ(b.mmio.peek(b.S1(kStatus)), 0);
    CHECK(b.mmio.writes_to(b.S1(kVcpuCntl)).empty());
  }
  {
    // A stop whose engine never goes idle is refused with nothing written.
    Bench b;
    const AmdVideoVcn25Config c = config({3, 0, 0}, &b.shared, true);
    CHECK(b.vcn.start(c) == EngineStatus::Ok);
    b.never_idle = true;
    b.mmio.clear_log();
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.writes().empty());
    // UMC never drains after the stall: refused after the stall write only.
    b.never_idle = false;
    b.mmio.define(b.S1(kLmiStatus)).on_read([](uint64_t) { return uint64_t{0x00F}; });
    b.mmio.clear_log();
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.wrote_exactly({{b.S1(kLmiCtrl2), 0x100}}));
  }
  {
    // A dead device: every wait refuses all-ones.
    Bench b;
    const AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, false);
    b.mmio.set_dead(true);
    CHECK(b.vcn.start(c) != EngineStatus::Ok);
  }
}

// ---- 2.6 DPG start with the SRAM image (RAS), pause, unpause and the DPG stop

void test_26_dpg_sram() {
  Bench b;
  b.model_pause();
  drivertest::FakeAmdVideoPsp psp;
  static uint32_t sram[2 * kVcn25DpgRecords];
  for (uint32_t& w : sram) w = 0x55555555;
  AmdVideoVcn25Config c = config({2, 6, 0}, &b.shared, true);
  c.instance = 1;
  c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn25DpgRecords);
  c.dpg_sram_address = kSram;
  CHECK_EQ(vcn25_dpg_records({2, 6, 0}), 37);
  CHECK_EQ(vcn25_dpg_records({2, 5, 0}), 34);
  CHECK_EQ(vcn25_dpg_records({3, 0, 0}), 35);
  CHECK_EQ(vcn25_dpg_records({4, 0, 0}), 0);
  CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);
  CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::Ok);
  const VcnLayout& l = c.layout;
  const uint64_t context = kBuffer + l.context.offset, shared = kBuffer + l.shared.offset;
  const std::vector<uint32_t> records = {
      i25(kCgcCtrl), 0x104, i25(kCgcGate), 0, i25(kSuvdGate), 1, i25(kSuvdCtrl), 0,
      i25(kVcpuCntl), 0x1FF00200, i25(kMastint), 0, i25(kLmiCtrl), 0x00307308,
      i25(kMpc), 0x10, i25(kMuxA0), 0x04030201, i25(kMuxB0), 0x04030201, i25(kMux), 0x88,
      i25(kCacheLo), 0, i25(kCacheHi), 0, i25(kOffset0), 0, i25(kSize0), 0,
      i25(kCache1Lo), 0, i25(kCache1Hi), 0, i25(kOffset1), 0, i25(kSize1), l.stack.size_register,
      i25(kCache2Lo), lo(context), i25(kCache2Hi), hi(context), i25(kOffset2), 0, i25(kSize2), l.context.size_register,
      i25(kNc0Lo), lo(shared), i25(kNc0Hi), hi(shared), i25(kNcOffset0), 0, i25(kNcSize0), l.shared.size_register,
      0xC049, 0x242,                                                                   // GFX8 (always-on window), once
      i25(kXxMask), 0x10, i25(kIbCheck), 0x3, i25(kLmiCtrl2), 0,
      i25(kRasCntl), 0x1111, i25(kVcpuIntEn), 0x400000, i25(kSysIntEn), 0x04000000,
      i25(kRbArb), 0, i25(kVcpuCntl), 0x0FF00200, i25(kMastint), 2,
  };
  CHECK_EQ(records.size(), 2 * 37);
  CHECK_EQ(psp.calls, 1);
  CHECK_EQ(psp.instance, 1);   // VCN1_RAM
  CHECK_EQ(psp.address, kSram);
  CHECK_EQ(psp.bytes, records.size() * 4);
  CHECK_EQ(b.vcn.dpg_sram_bytes(), records.size() * 4);
  for (size_t i = 0; i < records.size(); ++i) {
    if (sram[i] != records[i]) printf("record dword %zu: 0x%x, expected 0x%x\n", i, sram[i], records[i]);
    CHECK_EQ(sram[i], records[i]);
  }
  const std::vector<W> direct = {
      {b.S1(kPower), 0x0}, {b.S1(kStatus), 0x4},                                       // the start's anti-hang write and busy mark
      {b.S1(kPower), 0x1}, {b.S1(kPower), 0x105},                                      // state 1, PG_MODE | PG_EN
      {b.S1(kRbCntl), kRbCntlValue}, {b.S1(kPower), 0x80000105},                       // RBC idle, DPG power-up stalled
      {b.S1(kRbWptrCntl), 0}, {b.S1(kRbRptrAddr), hi(kRing) >> 2}, {b.S1(kRbBarLo), lo(kRing)}, {b.S1(kRbBarHi), hi(kRing)},
      {b.S1(kRbRptr), 0}, {b.S1(kScratch2), 0}, {b.S1(kRbWptr), 0}, {b.S1(kPower), 0x105},
  };
  CHECK(b.mmio.wrote_exactly(direct));
  if (!b.mmio.wrote_exactly(direct)) b.mmio.dump_writes();
  CHECK_EQ(b.mode_at_rptr, fwshared::kQueueRingReset);
  CHECK(b.vcn.dpg_active() && !b.vcn.dpg_paused());

  // Pause: request, the encode rings at 0 in their handshakes, no decode restore on 2.5, power-up.
  b.mmio.clear_log();
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);   // already paused: nothing written
  const std::vector<W> pause = {
      {b.S1(kPause), 4}, {b.S1(kPower), 0x80000106},
      {b.S1(kEncBaseLo), lo(kEnc0)}, {b.S1(kEncBaseHi), hi(kEnc0)}, {b.S1(kEncSize), 1024}, {b.S1(kEncRptr), 0}, {b.S1(kEncWptr), 0},
      {b.S1(kEnc2BaseLo), lo(kEnc1)}, {b.S1(kEnc2BaseHi), hi(kEnc1)}, {b.S1(kEnc2Size), 512}, {b.S1(kEnc2Rptr), 0}, {b.S1(kEnc2Wptr), 0},
      {b.S1(kPower), 0x106},
  };
  CHECK(b.mmio.wrote_exactly(pause));
  if (!b.mmio.wrote_exactly(pause)) b.mmio.dump_writes();
  CHECK_EQ(b.mode_at_enc, fwshared::kQueueRingReset);
  CHECK(b.vcn.dpg_paused());
  // Unpause: the request withdrawn, then 2.5 waits for state 1.
  b.mmio.clear_log();
  CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kPause), 0}}));
  CHECK(b.mmio.read_count(b.S1(kPower)) >= 1);
  // The decode write pointer: 2.5 writes the register only.
  b.mmio.clear_log();
  CHECK(b.vcn.set_decode_wptr(c, 0x40) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kRbWptr), 0x40}}));
  b.mmio.poke(b.S1(kRbRptr), 0x40);
  // DPG stop on 2.5: no unpause, then dynamic mode off.
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  b.model_pause();
  b.mmio.poke(b.S1(kPower), 0x105);   // the firmware gated the engine again
  b.mmio.clear_log();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kPower), 0x101}}));
  CHECK(!b.vcn.dpg_active());
}

// ---- 3.0 DPG start through the LMA window, the pause with the decode restore and the DPG stop

void test_30_dpg_lma() {
  Bench b;
  b.model_pause();
  drivertest::FakeAmdVideoPsp psp;
  const AmdVideoVcn25Config c = config({3, 0, 0}, &b.shared, true);
  CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.writes_to(b.S1(kLmaData)).size(), 35);
  CHECK(b.mmio.writes_to(b.S1(kStatus)).empty());   // 3.0 sets no busy mark before the DPG start
  CHECK(b.mmio.wrote_in_order({{b.S1(kPower), 0x1}, {b.S1(kPower), 0x105}, {b.S1(kLmaData), 0x104}, {b.S1(kLmaData), 0x242},
                               {b.S1(kLmaData), 0x0FF00200}, {b.S1(kLmaData), 2}, {b.S1(kLmaData), 0x0FF00200},
                               {b.S1(kRbCntl), kRbCntlValue}}));
  CHECK_EQ(b.vcn.dpg_sram_bytes(), 0);
  CHECK_EQ(psp.calls, 0);
  // The decode write pointer in DPG: fw_shared rb.wptr and SCRATCH2 (without the valid bit), then the register.
  b.mmio.clear_log();
  CHECK(b.vcn.set_decode_wptr(c, 0x40) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kScratch2), 0x40}, {b.S1(kRbWptr), 0x40}}));
  uint32_t rptr = 1, wptr = 0;
  CHECK(b.shared.rb_pointers(&rptr, &wptr) && rptr == 0 && wptr == 0x40);
  // Pause: the decode pointers restored from fw_shared rb after the encode rings.
  b.mmio.clear_log();
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_in_order({{b.S1(kPause), 4}, {b.S1(kEnc2Wptr), 0}, {b.S1(kRbRptr), 0}, {b.S1(kRbWptr), 0x40}, {b.S1(kPower), 0x106}}));
  // Unpause on 3.0 does not wait.
  b.mmio.clear_log();
  CHECK(b.vcn.pause_dpg(c, false) == EngineStatus::Ok);
  CHECK_EQ(b.mmio.read_count(b.S1(kPower)), 0);
  // DPG stop on 3.0 unpauses first (a paused engine is unpaused by the stop).
  CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::Ok);
  b.mmio.poke(b.S1(kRbRptr), 0x40);
  b.mmio.clear_log();
  CHECK(b.vcn.stop(c) == EngineStatus::Ok);
  CHECK(b.mmio.wrote_exactly({{b.S1(kPause), 0}, {b.S1(kPower), 0x101}}));
  CHECK(!b.vcn.dpg_active() && !b.vcn.dpg_paused());
}

// ---- DPG failures

void test_dpg_failures() {
  {
    // The PSP refuses the image: PG_MODE cleared, no ring.
    Bench b;
    drivertest::FakeAmdVideoPsp psp;
    psp.accept = false;
    static uint32_t sram[2 * kVcn25DpgRecords];
    AmdVideoVcn25Config c = config({3, 0, 0}, &b.shared, true);
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * kVcn25DpgRecords);
    c.dpg_sram_address = kSram;
    CHECK(b.vcn.start_dpg(c, &psp) == EngineStatus::LoadFailed);
    CHECK((b.mmio.peek(b.S1(kPower)) & 0x4) == 0);
    CHECK(b.mmio.writes_to(b.S1(kRbCntl)).empty());
    CHECK(!b.vcn.dpg_active());
    // Too small a buffer, no PSP, an unaligned address.
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * 35 - 1);
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
    c.dpg_sram = ArrayView<uint32_t>(sram, 2 * 35);
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::Ok);   // 35 records suffice on 3.0
    CHECK(b.vcn.check_dpg(c, nullptr) == EngineStatus::BadConfig);
    c.dpg_sram_address = kSram + 2;
    CHECK(b.vcn.check_dpg(c, &psp) == EngineStatus::BadConfig);
  }
  {
    // A pause that is never acknowledged is withdrawn; a pause outside DPG is refused.
    Bench b;
    const AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, true);
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::BadConfig);
    CHECK(b.vcn.start_dpg(c, nullptr) == EngineStatus::Ok);
    b.mmio.clear_log();
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.wrote_exactly({{b.S1(kPause), 4}, {b.S1(kPause), 0}}));
    CHECK(!b.vcn.dpg_paused());
    // The engine is never gated by its firmware: the pause writes nothing and the DPG stop is refused, DPG stays on.
    b.mmio.poke(b.S1(kPower), 0x106);
    b.mmio.clear_log();
    CHECK(b.vcn.pause_dpg(c, true) == EngineStatus::PowerTimeout);
    CHECK(b.mmio.writes().empty());
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.mmio.writes().empty());
    CHECK(b.vcn.dpg_active());
    // A ring that never drains refuses the stop too.
    b.mmio.poke(b.S1(kPower), 0x105);
    b.mmio.poke(b.S1(kEncWptr), 9);
    CHECK(b.vcn.stop(c) == EngineStatus::Busy);
    CHECK(b.vcn.dpg_active());
  }
}

// ---- Configurations

void test_config() {
  Bench b;
  AmdVideoVcn25Config c = config({2, 5, 0}, &b.shared, false);
  CHECK(b.vcn.check(c) == EngineStatus::Ok);
  AmdVideoVcn25Config bad = c;
  bad.version = {4, 0, 0};
  CHECK(b.vcn.check(bad) == EngineStatus::Unsupported);
  CHECK(b.vcn.start(bad) == EngineStatus::Unsupported);
  CHECK(b.vcn.stop(bad) == EngineStatus::Unsupported);
  CHECK(b.vcn.set_decode_wptr(bad, 1) == EngineStatus::Unsupported);
  bad = c;
  bad.version = {2, 0, 0};
  CHECK(b.vcn.check(bad) == EngineStatus::Unsupported);
  bad = c;
  bad.instance = 2;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.encode[1].address += 4;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.encode[0].wptr = 1024;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring_bytes = 3000;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.ring += 0x40;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.shared = nullptr;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.vcpu_buffer += 0x100;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  bad = c;
  bad.psp_load = true;   // the layout was made for driver load
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  CHECK(b.mmio.writes().empty());
  // A fw_shared of the VCN 4 kind is refused.
  alignas(8) static uint8_t v4[4096];
  FwShared other;
  CHECK(FwShared::bind(ByteView(v4, sizeof(v4)), FwSharedKind::Vcn4, &other));
  bad = c;
  bad.shared = &other;
  CHECK(b.vcn.check(bad) == EngineStatus::BadConfig);
  uint32_t r = 0, w = 0;
  CHECK(!other.set_rb_wptr(1) && !other.set_rb_rptr(1) && !other.rb_pointers(&r, &w));
  // 3.1 is driven as 3.0.
  CHECK(b.vcn.check(config({3, 1, 1}, &b.shared, true)) == EngineStatus::Ok);
}

}  // namespace

int main() {
  test_25_start_and_stop();
  test_30_start_and_stop();
  test_failures();
  test_26_dpg_sram();
  test_30_dpg_lma();
  test_dpg_failures();
  test_config();
  if (g_failed != 0) {
    printf("AmdVideoVcn25Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdVideoVcn25Test: all passed\n");
  return 0;
}
