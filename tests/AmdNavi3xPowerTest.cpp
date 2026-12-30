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

// Host test of the GFX clock and power gating and the GC resets (Navi3x.md 15.3, 15.4) against a register model: the clock-gating bits per
// chip flag set (Navi 31 without 3D, Navi 32 without FGCG, Strix Point with 3D), all inside one safe-mode scope; disable; a chip without
// GFX flags; an RLC that never acknowledges (nothing written); GFX power gating with the APU delay and its refusal on a discrete part; the
// CP index mutex taken, released and refused; the gfx queue reset by CP_VMID_RESET with the queue's VMID; the compute queue reset; the
// gfx and compute pipe resets; the GFX soft reset in order with its timeouts and a mutex that cannot be taken; and the idle test.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmwareLoad.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPower.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t at(reg::Reg r) { return reg::gc_byte(r); }
using W = RegisterModel::Write;

struct Rig {
  explicit Rig(bool rlc_answers = true, reg::GcHeader header = reg::GcHeader::Gc1100) : g(mmio, header) {
    if (rlc_answers) mmio.define(at(gc::RlcSafeMode::kRegister)).self_clearing(1);
  }
  RegisterModel mmio{"gc", 0x100000};
  FakeDriverTime time;
  AmdNavi3xGc g;
  uint32_t value(reg::Reg r) { return static_cast<uint32_t>(mmio.peek(at(r))); }
  // Every write lies between the safe-mode enter and exit.
  bool bracketed() {
    const std::vector<W> w = mmio.writes();
    const uint64_t safe = at(gc::RlcSafeMode::kRegister);
    return w.size() >= 2 && w.front().offset == safe && w.front().value == 0x3 && w.back().offset == safe && w.back().value == 0x1;
  }
};

constexpr uint32_t kOverrideBits = 0x7FF;   // RLC_CGTT_MGCG_OVERRIDE [10:0]
constexpr uint32_t kGuiIdle = 0xFu << 18;

void test_clock_gating() {
  {
    // Navi 31: CGCG, CGLS, MGCG, RFGCG, FGCG, PERF; no 3D.
    Rig r;
    r.mmio.poke(at(gc::RlcCgttMgcgOverride::kRegister), kOverrideBits);
    GfxClockGatingReport report;
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi31), true, 2, &report) == PowerStatus::kOk && r.bracketed());
    CHECK(report.applied == (kCgGfxCgcg | kCgGfxCgls | kCgGfxMgcg | kCgGfxRfgcg | kCgGfxFgcg) && report.perf_clock_skipped);
    // Cleared: CGCG [3], CGLS [4], 3D [7] (not: no 3D flags), MGCG trio [1,2,5], repeater [9], FGCG [8]. Left: [0] RLC repeater, [6] MGLS, [10].
    CHECK(r.value(gc::RlcCgttMgcgOverride::kRegister) == (1u << 0 | 1u << 6 | 1u << 7 | 1u << 10));
    CHECK(r.value(gc::RlcCgcgCglsCtrl::kRegister) == (0x36u << 8 | 1u | 0xFu << 2 | 1u << 1));
    CHECK(r.mmio.writes_to(at(gc::RlcCgcgCglsCtrl3d::kRegister)).empty());
    CHECK(r.value(gc::CpRbWptrPollCntl::kRegister) == (0x100u | 0x90u << 16) && r.value(gc::CpIntCntlRing0::kRegister) == kGuiIdle);
    CHECK(r.value(gc::Sdma0RlcCgcgCtrl::kRegister) == 2 && r.value(gc::Sdma1RlcCgcgCtrl::kRegister) == 2);
    // Disable: the overrides back, the enables cleared (threshold kept), interrupts off.
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi31), false, 2) == PowerStatus::kOk);
    CHECK(r.value(gc::RlcCgttMgcgOverride::kRegister) == (1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 7 |
                                                           1u << 8 | 1u << 9 | 1u << 10));
    CHECK(r.value(gc::RlcCgcgCglsCtrl::kRegister) == (0x36u << 8 | 0xFu << 2) && r.value(gc::CpIntCntlRing0::kRegister) == 0);
    CHECK(r.value(gc::Sdma0RlcCgcgCtrl::kRegister) == 0 && r.value(gc::CpRbWptrPollCntl::kRegister) == (0x100u | 0x90u << 16));
    // Enabling twice writes the gating registers once (a value already there is not written again).
    const size_t before = r.mmio.writes_to(at(gc::RlcCgcgCglsCtrl::kRegister)).size();
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi31), true, 1) == PowerStatus::kOk);
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi31), true, 1) == PowerStatus::kOk);
    CHECK(r.mmio.writes_to(at(gc::RlcCgcgCglsCtrl::kRegister)).size() == before + 1 && r.value(gc::Sdma1RlcCgcgCtrl::kRegister) == 0);
  }
  {
    // Navi 32: no FGCG; Strix Point: the 3D variants as well.
    Rig r;
    r.mmio.poke(at(gc::RlcCgttMgcgOverride::kRegister), kOverrideBits);
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi32), true, 2) == PowerStatus::kOk);
    CHECK((r.value(gc::RlcCgttMgcgOverride::kRegister) >> 8 & 1) == 1 && (r.value(gc::RlcCgttMgcgOverride::kRegister) >> 9 & 1) == 0);
    Rig s(true, reg::GcHeader::Gc1150);
    s.mmio.poke(at(gc::RlcCgttMgcgOverride::kRegister), kOverrideBits);
    GfxClockGatingReport report;
    CHECK(set_gfx_clock_gating(s.g, s.time, chip_info(Chip::kStrixPoint), true, 1, &report) == PowerStatus::kOk);
    CHECK((report.applied & (kCgGfx3dCgcg | kCgGfx3dCgls)) == (kCgGfx3dCgcg | kCgGfx3dCgls));
    CHECK((s.value(gc::RlcCgttMgcgOverride::kRegister) >> 7 & 1) == 0);
    CHECK(s.value(gc::RlcCgcgCglsCtrl3d::kRegister) == (0x36u << 8 | 1u | 0xFu << 2 | 1u << 1));
  }
  {
    // No safe mode: nothing but the enter and exit requests. More than 2 SDMA instances: nothing at all.
    Rig r(false);
    CHECK(set_gfx_clock_gating(r.g, r.time, chip_info(Chip::kNavi31), true, 2) == PowerStatus::kSafeMode);
    CHECK(r.mmio.write_count() == 2 && r.bracketed());
    Rig b;
    CHECK(set_gfx_clock_gating(b.g, b.time, chip_info(Chip::kNavi31), true, 3) == PowerStatus::kBadConfig && b.mmio.write_count() == 0);
    // A chip with no GFX clock-gating flags.
    ChipInfo none = chip_info(Chip::kNavi31);
    none.cg_flags = kCgVcnMgcg;
    CHECK(set_gfx_clock_gating(b.g, b.time, none, true, 2) == PowerStatus::kNotApplicable && b.mmio.write_count() == 0);
  }
  CHECK(power_status_name(PowerStatus::kTimeout) != nullptr && power_status_name(static_cast<PowerStatus>(99)) != nullptr);
}

void test_power_gating() {
  Rig r(true, reg::GcHeader::Gc1150);
  r.mmio.poke(at(gc::RlcPgCntl::kRegister), 1u << 23);
  CHECK(set_gfx_power_gating(r.g, r.time, chip_info(Chip::kStrixPoint), true) == PowerStatus::kOk && r.bracketed());
  CHECK(r.value(gc::RlcPgDelay3::kRegister) == 0x1388 && r.value(gc::RlcPgCntl::kRegister) == (1u << 23 | 1u));
  CHECK(r.mmio.wrote_in_order({{at(gc::RlcPgDelay3::kRegister), 0x1388}, {at(gc::RlcPgCntl::kRegister), 1u << 23 | 1u}}));
  CHECK(set_gfx_power_gating(r.g, r.time, chip_info(Chip::kStrixPoint), false) == PowerStatus::kOk && r.value(gc::RlcPgCntl::kRegister) == 1u << 23);
  CHECK(r.mmio.writes_to(at(gc::RlcPgDelay3::kRegister)).size() == 1);
  Rig d;
  CHECK(set_gfx_power_gating(d.g, d.time, chip_info(Chip::kNavi31), true) == PowerStatus::kNotApplicable && d.mmio.write_count() == 0);
  Rig dead(false, reg::GcHeader::Gc1150);
  CHECK(set_gfx_power_gating(dead.g, dead.time, chip_info(Chip::kStrixPoint), true) == PowerStatus::kSafeMode && dead.mmio.write_count() == 2);
}

void test_mutex_and_queue_resets() {
  Rig r;
  const uint64_t mutex = at(gc::CpGfxIndexMutex::kRegister);
  CHECK(cp_index_mutex_acquire(r.g, r.time) && r.mmio.writes_to(mutex).back() == 0x9);
  CHECK(cp_index_mutex_release(r.g, r.time) && r.mmio.writes_to(mutex).back() == 0x8);
  // Firmware holds the mutex: writes do not stick.
  Rig held;
  held.mmio.define(at(gc::CpGfxIndexMutex::kRegister)).read_only().reset_value(0x3);
  const uint64_t t0 = held.time.now_us();
  CHECK(!cp_index_mutex_acquire(held.g, held.time) && held.time.now_us() - t0 >= kUsecTimeoutUs);
  CHECK(cp_index_mutex_release(held.g, held.time));   // 0x3 is not "locked by client 4"
  held.mmio.clear_log();
  CHECK(reset_gfx_queue(held.g, held.time, 0, 0, false) == PowerStatus::kMutex && held.bracketed());

  // A user gfx queue on pipe 1 queue 1 with VMID 5.
  Rig q;
  q.mmio.poke(at(gc::CpGfxHqdVmid::kRegister), 5);
  CHECK(reset_gfx_queue(q.g, q.time, 1, 1, true) == PowerStatus::kOk && q.bracketed());
  CHECK(q.value(gc::CpVmidReset::kRegister) == (1u << 5 | 1u << (24 + 1)));
  const uint64_t cntl = at(gc::GrbmGfxCntl::kRegister), index = at(gc::GrbmGfxIndex::kRegister);
  CHECK(q.mmio.writes_to(cntl).front() == (1u | 1u << 8) && q.value(gc::GrbmGfxCntl::kRegister) == 0);
  CHECK(q.mmio.writes_to(index).front() == 0x80000000u && q.value(gc::GrbmGfxIndex::kRegister) == 0xE0000000u);
  CHECK(q.mmio.wrote_in_order({{mutex, 0x9}, {at(gc::CpVmidReset::kRegister), 1u << 5 | 1u << 25}, {mutex, 0x8}}));
  // A kernel queue on pipe 0 queue 0: VMID 0 and PIPE0_QUEUES.
  Rig k;
  k.mmio.poke(at(gc::CpGfxHqdVmid::kRegister), 7);
  CHECK(reset_gfx_queue(k.g, k.time, 0, 0, false) == PowerStatus::kOk && k.value(gc::CpVmidReset::kRegister) == (1u | 1u << 16));
  // A queue that stays active: timeout, but the mutex is released and the banks restored.
  Rig busy;
  busy.mmio.poke(at(gc::CpGfxHqdActive::kRegister), 1);
  CHECK(reset_gfx_queue(busy.g, busy.time, 0, 1, false) == PowerStatus::kTimeout && busy.mmio.writes_to(mutex).back() == 0x8);
  CHECK(busy.value(gc::GrbmGfxCntl::kRegister) == 0 && busy.bracketed());
  CHECK(reset_gfx_queue(busy.g, busy.time, 2, 0, false) == PowerStatus::kBadConfig);

  // Compute queue ME 1 pipe 2 queue 3.
  Rig c;
  CHECK(reset_compute_queue(c.g, c.time, chip_info(Chip::kNavi31), 2, 3) == PowerStatus::kOk);
  CHECK(c.mmio.wrote_exactly({{cntl, 2u | 1u << 2 | 3u << 8}, {at(gc::CpHqdDequeueRequest::kRegister), 2},
                              {at(gc::SpiComputeQueueReset::kRegister), 1}, {cntl, 0}}));
  CHECK(reset_compute_queue(c.g, c.time, chip_info(Chip::kNavi31), 4, 0) == PowerStatus::kBadConfig);
  CHECK(reset_compute_queue(c.g, c.time, chip_info(Chip::kNavi31), 0, 4) == PowerStatus::kBadConfig);    // 4 queues per pipe on Navi 31
  CHECK(reset_compute_queue(c.g, c.time, chip_info(Chip::kPhoenix1), 0, 7) == PowerStatus::kOk);         // 8 on the APUs
  c.mmio.poke(at(gc::CpHqdActive::kRegister), 1);
  CHECK(reset_compute_queue(c.g, c.time, chip_info(Chip::kNavi31), 0, 0) == PowerStatus::kTimeout && c.value(gc::GrbmGfxCntl::kRegister) == 0);
}

void test_pipe_resets() {
  Rig r;
  r.mmio.poke(at(gc::CpMeCntl::kRegister), 1u << 28);
  CHECK(reset_gfx_pipe(r.g, r.time, 1, 0) == PowerStatus::kOk);
  const std::vector<uint64_t> me = r.mmio.writes_to(at(gc::CpMeCntl::kRegister));
  CHECK(me.size() == 2 && me[0] == (1u << 28 | 1u << 19 | 1u << 21) && me[1] == 1u << 28);
  // The queue's VMID reset bit (16 + 8 + 0 = 24) never clears.
  Rig v;
  v.mmio.poke(at(gc::CpVmidReset::kRegister), 1u << 24);
  CHECK(reset_gfx_pipe(v.g, v.time, 1, 0) == PowerStatus::kTimeout);
  Rig o;
  o.mmio.poke(at(gc::CpVmidReset::kRegister), 1u << 25);   // another queue's bit: not waited for
  CHECK(reset_gfx_pipe(o.g, o.time, 1, 0) == PowerStatus::kOk && reset_gfx_pipe(o.g, o.time, 2, 0) == PowerStatus::kBadConfig);

  // RS64 compute pipe 3: the reset bit around clearing each queue's ACTIVE and DEQUEUE_REQUEST.
  Rig c;
  c.mmio.poke(at(gc::CpHqdActive::kRegister), 1);
  CHECK(reset_compute_pipe(c.g, chip_info(Chip::kNavi31), 3, true) == PowerStatus::kOk);
  const std::vector<uint64_t> rs = c.mmio.writes_to(at(gc::CpMecRs64Cntl::kRegister));
  CHECK(rs.size() == 2 && rs[0] == 1u << 19 && rs[1] == 0);
  CHECK(c.mmio.writes_to(at(gc::CpHqdActive::kRegister)).size() == 4 && c.value(gc::CpHqdActive::kRegister) == 0);
  CHECK(c.mmio.writes_to(at(gc::GrbmGfxCntl::kRegister)).size() == 5 && c.value(gc::GrbmGfxCntl::kRegister) == 0);
  // F32: MEC_ME1_PIPE1_RESET.
  Rig f;
  CHECK(reset_compute_pipe(f.g, chip_info(Chip::kNavi31), 1, false) == PowerStatus::kOk);
  const std::vector<uint64_t> fw = f.mmio.writes_to(at(gc::CpMecCntl::kRegister));
  CHECK(fw.size() == 2 && fw[0] == 1u << 17 && fw[1] == 0);
  CHECK(reset_compute_pipe(f.g, chip_info(Chip::kNavi31), 4, false) == PowerStatus::kBadConfig);
}

void test_soft_reset() {
  Rig r;
  r.mmio.poke(at(gc::CpIntCntl::kRegister), kGuiIdle | 1u << 26);
  r.mmio.define(at(gc::CpVmidReset::kRegister)).self_clearing(~uint64_t{0}, 3);
  r.mmio.poke(at(gc::GrbmSoftReset::kRegister), 1u << 2);   // RLC reset bit: kept
  const ChipInfo chip = chip_info(Chip::kNavi31);
  CHECK(gfx_soft_reset(r.g, r.time, chip, 2) == PowerStatus::kOk && r.bracketed());
  const uint64_t cntl = at(gc::GrbmGfxCntl::kRegister);
  // 16 compute + 4 gfx queue selects to dequeue, the same again to poll, each pass followed by select 0.
  CHECK(r.mmio.writes_to(cntl).size() == 2 * (16 + 4) + 2 && r.value(gc::GrbmGfxCntl::kRegister) == 0);
  CHECK(r.mmio.writes_to(at(gc::CpHqdDequeueRequest::kRegister)).size() == 16 && r.mmio.writes_to(at(gc::SpiComputeQueueReset::kRegister)).size() == 16);
  CHECK(r.mmio.writes_to(at(gc::CpGfxHqdDequeueRequest::kRegister)).size() == 4);
  CHECK(r.mmio.read_count(at(gc::CpVmidReset::kRegister)) >= 4);
  const uint64_t soft = at(gc::GrbmSoftReset::kRegister);
  CHECK(r.mmio.wrote_in_order({{at(gc::CpIntCntl::kRegister), 1u << 26},
                               {at(gc::CpGfxIndexMutex::kRegister), 0x9},
                               {at(gc::CpVmidReset::kRegister), 0xFFFFFFFE},
                               {at(gc::CpGfxIndexMutex::kRegister), 0x8},
                               {soft, 1u << 2 | 0xF0001u},
                               {soft, 1u << 2},
                               {at(gc::CpSoftResetCntl::kRegister), 4},
                               {at(gc::CpMeCntl::kRegister), 0},
                               {at(gc::CpMecRs64Cntl::kRegister), 0},
                               {at(gc::CpIntCntl::kRegister), kGuiIdle | 1u << 26}}));
  // 15.4 step 1 names CP_INT_CNTL: the ring 0 copy (clock gating's) is left alone.
  CHECK(r.mmio.writes_to(at(gc::CpIntCntlRing0::kRegister)).empty());
  // One gfx pipe in use: 2 gfx queues.
  Rig one;
  one.mmio.define(at(gc::CpVmidReset::kRegister)).self_clearing(~uint64_t{0}, 3);
  CHECK(gfx_soft_reset(one.g, one.time, chip, 1) == PowerStatus::kOk && one.mmio.writes_to(at(gc::CpGfxHqdDequeueRequest::kRegister)).size() == 2);
  CHECK(gfx_soft_reset(one.g, one.time, chip, 3) == PowerStatus::kBadConfig && gfx_soft_reset(one.g, one.time, chip, 0) == PowerStatus::kBadConfig);
  // The VMID reset never finishes: timeout, but the CP is still halted and the interrupts are back.
  Rig stuck;
  stuck.mmio.poke(at(gc::CpIntCntl::kRegister), kGuiIdle);
  CHECK(gfx_soft_reset(stuck.g, stuck.time, chip, 2) == PowerStatus::kTimeout && stuck.bracketed());
  CHECK(stuck.mmio.writes_to(at(gc::CpMeCntl::kRegister)).size() == 1 && stuck.value(gc::CpIntCntl::kRegister) == kGuiIdle);
  // The mutex cannot be taken: no VMID reset, kMutex, the rest of the sequence still done.
  Rig held;
  held.mmio.define(at(gc::CpGfxIndexMutex::kRegister)).read_only();
  CHECK(gfx_soft_reset(held.g, held.time, chip, 2) == PowerStatus::kMutex && held.mmio.writes_to(at(gc::CpVmidReset::kRegister)).empty());
  CHECK(held.mmio.writes_to(at(gc::CpMecRs64Cntl::kRegister)).size() == 1);
  // No safe mode: only the enter / exit requests.
  Rig dead(false);
  CHECK(gfx_soft_reset(dead.g, dead.time, chip, 2) == PowerStatus::kSafeMode && dead.mmio.write_count() == 2);
  // Idle test.
  Rig i;
  CHECK(gfx_idle(i.g));
  i.mmio.poke(at(gc::GrbmStatus::kRegister), 1u << 31);
  CHECK(!gfx_idle(i.g));
}

}  // namespace

// 15.1: HDP 6, ATHUB 3 and MMHUB 3 clock gating, each on its own block window with a segment base.
void test_block_gating() {
  using hardware::amd_core::IpVersion;
  constexpr uint32_t kBase0 = 0x0F20, kBase1 = 0x1A000;   // segment bases in dwords
  const uint32_t bases[] = {kBase0, kBase1};
  auto byte = [&](uint8_t segment, uint32_t index) { return uint64_t{bases[segment] + index} * 4; };
  {
    // Strix Point has HDP LS, DS and SD: SD is chosen. The override is set first and cleared last; the power bits cleared in between.
    RegisterModel mmio{"hdp", 0x200000};
    mmio.poke(byte(0, 0xD4), 0xFFFFFFFFu);
    const GatingBlock hdp{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{6, 0, 0}};
    CHECK(set_hdp_clock_gating(hdp, chip_info(Chip::kStrixPoint), true) == PowerStatus::kOk);
    const std::vector<W> w = mmio.writes();
    CHECK(w.size() == 4);
    if (w.size() == 4) {
      CHECK(w[0].offset == byte(0, 0xD8) && w[0].value == (1u << 27));
      CHECK(w[1].offset == byte(0, 0xD4) && w[1].value == (0xFFFFFFFFu & ~0x000F000Fu));
      CHECK(w[2].offset == byte(0, 0xD4) && w[2].value == ((0xFFFFFFFFu & ~0x000F000Fu) | 1u << 0 | 1u << 3 | 1u << 16 | 1u << 19));
      CHECK(w[3].offset == byte(0, 0xD8) && w[3].value == 0);
    }
    // Disable: every power bit cleared, nothing set.
    mmio.clear_log();
    CHECK(set_hdp_clock_gating(hdp, chip_info(Chip::kStrixPoint), false) == PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD4))) == (0xFFFFFFFFu & ~0x000F000Fu));
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD8))) == 0);
  }
  {
    // Phoenix: HDP LS only; HDP 6.1.0 keeps HDP_CLK_CNTL at 0xD5.
    RegisterModel mmio{"hdp", 0x200000};
    const GatingBlock hdp{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{6, 1, 0}};
    CHECK(set_hdp_clock_gating(hdp, chip_info(Chip::kPhoenix1), true) == PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD4))) == (1u << 0 | 1u << 1 | 1u << 16 | 1u << 17));
    CHECK(!mmio.writes_to(byte(0, 0xD5)).empty() && mmio.writes_to(byte(0, 0xD8)).empty());
    // A version outside HDP 6, and a block without a segment base: nothing written.
    RegisterModel other{"hdp", 0x200000};
    CHECK(set_hdp_clock_gating(GatingBlock{other, ArrayView<const uint32_t>(bases, 2), IpVersion{5, 0, 0}}, chip_info(Chip::kPhoenix1),
                               true) == PowerStatus::kBadConfig);
    CHECK(set_hdp_clock_gating(GatingBlock{other, ArrayView<const uint32_t>(), IpVersion{6, 0, 0}}, chip_info(Chip::kPhoenix1), true) ==
          PowerStatus::kBadConfig);
    CHECK(other.writes().empty());
  }
  {
    // Navi 31 HDP SD: DS / LS not chosen.
    RegisterModel mmio{"hdp", 0x200000};
    CHECK(set_hdp_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{6, 0, 0}}, chip_info(Chip::kNavi31), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD4))) == (1u << 0 | 1u << 3 | 1u << 16 | 1u << 19));
  }
  {
    // ATHUB: index per version; both bits on enable, both off on disable; an unknown version refused.
    RegisterModel mmio{"athub", 0x200000};
    mmio.poke(byte(0, 0x75), 0x3Fu);
    const GatingBlock athub{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 0, 0}};
    CHECK(set_athub_clock_gating(athub, chip_info(Chip::kNavi31), true) == PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0x75))) == (0x3Fu | 1u << 6 | 1u << 7));
    CHECK(set_athub_clock_gating(athub, chip_info(Chip::kNavi31), false) == PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0x75))) == 0x3Fu);
    CHECK(set_athub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 0, 1}}, chip_info(Chip::kPhoenix1), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD7))) == (1u << 6 | 1u << 7));
    CHECK(set_athub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 3, 0}}, chip_info(Chip::kStrixPoint), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0xD8))) == (1u << 6 | 1u << 7));
    mmio.clear_log();
    CHECK(set_athub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{2, 1, 0}}, chip_info(Chip::kNavi31), true) ==
          PowerStatus::kBadConfig);
    CHECK(mmio.writes().empty());
  }
  {
    // MMHUB: 3.0.0 segment 0 0x6CD, 3.0.1 segment 1 0x6CD, 3.3.x segment 1 0x7CD; Navi 33 has no MC flags; 3.4.x refused.
    RegisterModel mmio{"mmhub", 0x200000};
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 0, 0}}, chip_info(Chip::kNavi31), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(0, 0x6CD))) == (1u << 18 | 1u << 19));
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 0, 1}}, chip_info(Chip::kPhoenix1), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(1, 0x6CD))) == (1u << 18 | 1u << 19));
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 3, 1}}, chip_info(Chip::kStrixPoint), true) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(1, 0x7CD))) == (1u << 18 | 1u << 19));
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 3, 1}}, chip_info(Chip::kStrixPoint), false) ==
          PowerStatus::kOk);
    CHECK(static_cast<uint32_t>(mmio.peek(byte(1, 0x7CD))) == 0);
    mmio.clear_log();
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 0, 2}}, chip_info(Chip::kNavi33), true) ==
          PowerStatus::kNotApplicable);
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 2), IpVersion{3, 4, 0}}, chip_info(Chip::kGfx1170), true) ==
          PowerStatus::kBadConfig);
    CHECK(set_mmhub_clock_gating(GatingBlock{mmio, ArrayView<const uint32_t>(bases, 1), IpVersion{3, 0, 1}}, chip_info(Chip::kPhoenix1), true) ==
          PowerStatus::kBadConfig);
    CHECK(mmio.writes().empty());
  }
}

int main() {
  test_clock_gating();
  test_power_gating();
  test_mutex_and_queue_resets();
  test_pipe_resets();
  test_soft_reset();
  test_block_gating();
  if (g_failed != 0) {
    printf("AmdNavi3xPowerTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xPowerTest: all passed\n");
  return 0;
}
