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

// Host test of the A5xx command-processor start and ring use (docs/Hardware/Qualcomm/AdrenoA5xx.md 7 steps 26 to 38, "Wait for idle",
// "Preemption start", 10): the register writes and packets of each step, CP_WHERE_AM_I and the read-pointer sources, the doorbell rules,
// the fence clamp, and every failure path (ring stall, busy GPU, GPMU load, zap results, ring out of range).
#include <stdio.h>
#include <string.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA5xxCp.hpp"
#include "FakeAdrenoA5xxGpuMap.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPackets.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::DmaArena;
using drivertest::FakeAdrenoA5xxCp;
using drivertest::FakeAdrenoA5xxGpuMap;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kSpace = 0x40000;

const ChipInfo& chip(ChipKind kind) {
  for (const ChipInfo& c : kChips)
    if (c.kind == kind) return c;
  return kChips[0];
}

RegisterModel::Write at(uint32_t dword, uint64_t value) { return {reg::byte(dword), value}; }

struct Rig {
  DmaArena arena;
  FakeAdrenoA5xxGpuMap map;
  RegisterModel gpu{"gpu", kSpace};
  FakeDriverTime time;
  FakeAdrenoA5xxCp cp{gpu, map};
  AdrenoA5xxRings rings;
  bool where_am_i;
  explicit Rig(ChipKind kind, bool where = true) : where_am_i(where) {
    gpu.define(reg::byte(reg::kGpmuGeneral0)).reset_value(kGpmuRunning);
    CHECK(rings.create(arena, map, chip(kind), where) == RingsStatus::Ok);
  }
  ~Rig() {
    CHECK(rings.release(map));
    CHECK_EQ(map.live(), 0);
  }
};

CpStart params() {
  CpStart p;
  p.pm4_address = 0x10000000;
  p.pfp_address = 0x10100000;
  p.gpmu = GpmuLoad{0x10200000, 303};
  p.agc = AgcParams{0x05030002, 624, 900};
  return p;
}

void test_start_a530() {
  Rig rig(ChipKind::A530);
  AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
  GpmuResult gpmu;
  CHECK(cp.start(params(), &gpmu) == CpStatus::Ok);
  CHECK(gpmu.status == GpmuStatus::Running);
  CHECK(rig.gpu.wrote_in_order({at(reg::kCpMeInstrBaseLo, 0x10000000), at(reg::kCpMeInstrBaseLo + 1, 0), at(reg::kCpPfpInstrBaseLo, 0x10100000),
                                at(reg::kCpRbBase, rig.rings.ring(0).gpu_address() & 0xffffffff), at(reg::kCpRbCntl, 0x0800020C),
                                at(reg::kCpRbRptrAddr, rig.rings.shadow_address(0) & 0xffffffff), at(reg::kCpContextSwitchSmmuInfoLo, 0),
                                at(reg::kCpContextSwitchSmmuInfoLo + 1, 0), at(reg::kRbbmInt0Mask, 0x1190037E), at(reg::kCpPfpMeCntl, 0),
                                at(reg::kRbbmSecvidTrustCntl, 0)}));
  CHECK_EQ(rig.cp.faults, 0);
  CHECK_EQ(rig.cp.bad_headers, 0);
  // CP_ME_INIT first, with the A530 workarounds, then CP_WHERE_AM_I to ring 0's shadow.
  const auto& pk = rig.cp.packets;
  CHECK(!pk.empty() && pk[0].type == 7 && pk[0].code == op::kCpMeInit);
  CHECK(pk[0].payload.size() == 8 && pk[0].payload[0] == 0x0000002F && pk[0].payload[1] == 3);
  CHECK(pk.size() > 1 && pk[1].code == op::kCpWhereAmI && pk[1].payload.size() == 2 && pk[1].payload[0] == (rig.rings.shadow_address(0) & 0xffffffff));
  // The GPMU load IB, the STAT_EVENT, then the preemption start in order, with no CP_WHERE_AM_I after the yield.
  CHECK(rig.cp.index_of(op::kCpIndirectBuffer) > 1);
  const int stat = rig.cp.index_of(op::kCpEventWrite, 2);
  CHECK(stat > 0);
  bool stat_found = false;
  for (const auto* p : rig.cp.find(op::kCpEventWrite)) stat_found |= p->payload.size() == 1 && p->payload[0] == kStatEventA530;
  CHECK(stat_found);
  // The GPMU load is bracketed by CP_SET_PROTECTED_MODE 0 / 1 too; the preemption start follows the STAT_EVENT.
  const int prot0 = rig.cp.index_of(op::kCpSetProtectedMode, stat);
  CHECK(prot0 > stat);
  CHECK(prot0 >= 0 && pk[prot0].payload == std::vector<uint32_t>{0});
  CHECK(pk[prot0 + 1].type == 4 && pk[prot0 + 1].code == reg::kCpContextSwitchSaveAddrLo);
  CHECK((pk[prot0 + 1].payload == std::vector<uint32_t>{static_cast<uint32_t>(rig.rings.record_address(0)),
                                                         static_cast<uint32_t>(rig.rings.record_address(0) >> 32)}));
  CHECK(pk[prot0 + 2].code == op::kCpSetProtectedMode && pk[prot0 + 2].payload == std::vector<uint32_t>{1});
  CHECK(pk[prot0 + 3].code == op::kCpPreemptEnableGlobal && pk[prot0 + 3].payload == std::vector<uint32_t>{0});
  CHECK(pk[prot0 + 4].code == op::kCpPreemptEnableLocal && pk[prot0 + 4].payload == std::vector<uint32_t>{1});
  CHECK(pk[prot0 + 5].code == op::kCpYieldEnable && pk[prot0 + 5].payload == std::vector<uint32_t>{1});
  CHECK((pk[prot0 + 6].code == op::kCpContextSwitchYield && pk[prot0 + 6].payload == std::vector<uint32_t>{0, 0, 1, 1}));
  CHECK_EQ(pk.size(), static_cast<size_t>(prot0 + 7));
  // After the yield the shadow is stale (no CP_WHERE_AM_I); CP_RB_RPTR, which the wait used, is current.
  CHECK(cp.read_rptr(0) < rig.rings.ring(0).committed());
  CHECK_EQ(rig.gpu.peek(reg::byte(reg::kCpRbRptr)), rig.rings.ring(0).committed());
}

void test_start_without_where_am_i() {
  Rig rig(ChipKind::A505, false);
  AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A505), rig.rings);
  CpStart p = params();
  p.zap = adreno_cs::ZapResult::Loaded;
  CHECK(cp.start(p) == CpStatus::Ok);
  CHECK(rig.cp.index_of(op::kCpWhereAmI) < 0);
  CHECK(rig.cp.index_of(op::kCpSetProtectedMode) < 0);
  CHECK(rig.cp.index_of(op::kCpIndirectBuffer) < 0);          // no GPMU
  CHECK(rig.cp.find(op::kCpEventWrite).empty());              // no STAT_EVENT
  const auto secure = rig.cp.find(op::kCpSetSecureMode);
  CHECK(secure.size() == 1 && secure[0]->payload == std::vector<uint32_t>{0});
  for (const auto& w : rig.gpu.writes()) {
    CHECK(w.offset != reg::byte(reg::kCpRbRptrAddr));
    CHECK(w.offset != reg::byte(reg::kRbbmSecvidTrustCntl));
    CHECK(w.offset != reg::byte(reg::kCpContextSwitchSmmuInfoLo));
  }
  // The read pointer comes from CP_RB_RPTR.
  CHECK_EQ(cp.read_rptr(0), rig.rings.ring(0).committed());
  CHECK(rig.gpu.read_count(reg::byte(reg::kCpRbRptr)) > 0);
}

void test_fence_clamp() {
  Rig rig(ChipKind::A530);
  AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
  rig.rings.memptrs(1).set_fence(100);
  rig.rings.memptrs(2).set_fence(40);
  rig.rings.memptrs(1).clean();
  rig.rings.memptrs(2).clean();
  CpStart p = params();
  p.last_fence[1] = 50;
  p.last_fence[2] = 60;
  CHECK(cp.start(p) == CpStatus::Ok);
  CHECK_EQ(rig.rings.memptrs(1).fence(), 50);   // ahead of what was submitted: clamped
  CHECK_EQ(rig.rings.memptrs(2).fence(), 40);   // behind: kept
}

void test_doorbell() {
  Rig rig(ChipKind::A530);
  AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
  CHECK(cp.start(params()) == CpStatus::Ok);
  const uint32_t nop[1] = {adreno_cs::pkt7(op::kCpNop, 0)};
  const ArrayView<const uint32_t> stream(nop, 1);
  // Another ring: written and committed, no doorbell; wait_idle refuses it.
  rig.gpu.clear_log();
  CHECK(cp.write(2, stream) == CpStatus::Ok);
  uint32_t wptr = 0;
  CHECK(cp.flush(2, true, &wptr) == CpStatus::Ok);
  CHECK_EQ(wptr, 4);   // the NOP and a CP_WHERE_AM_I
  CHECK_EQ(rig.gpu.write_count(), 0);
  CHECK(cp.wait_idle(2) == CpStatus::NotCurrent);
  // The current ring during a switch: deferred, then kick_current() writes it.
  CHECK(cp.write(0, stream) == CpStatus::Ok);
  cp.set_switch_in_flight(true);
  CHECK(cp.flush(0, false, &wptr) == CpStatus::Ok);
  CHECK_EQ(rig.gpu.write_count(), 0);
  cp.set_switch_in_flight(false);
  cp.kick_current();
  CHECK(rig.gpu.wrote_in_order({at(reg::kCpRbWptr, wptr)}));
  CHECK(cp.wait_idle(0) == CpStatus::Ok);
  // Out of range.
  CHECK(cp.write(4, stream) == CpStatus::Stream);
  CHECK(cp.flush(7) == CpStatus::Stream);
  // A malformed stream.
  const uint32_t bad[1] = {adreno_cs::pkt7(op::kCpNop, 3)};
  CHECK(cp.write(0, ArrayView<const uint32_t>(bad, 1)) == CpStatus::Stream);
  CHECK(cp_status_name(CpStatus::Busy)[0] != 0);
}

void test_failures() {
  {
    // The CP never fetches: CP_ME_INIT does not drain within 1 s.
    Rig rig(ChipKind::A530);
    rig.cp.stall_after = 0;
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
    const uint64_t t0 = rig.time.now_us();
    CHECK(cp.start(params()) == CpStatus::RingNotIdle);
    CHECK(rig.time.now_us() - t0 >= 1000000);
    CHECK(rig.cp.find(op::kCpSetProtectedMode).empty());
  }
  {
    // RBBM_STATUS stays busy.
    Rig rig(ChipKind::A512);
    rig.cp.busy = true;
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A512), rig.rings);
    CHECK(cp.start(params()) == CpStatus::Busy);
  }
  {
    // HI_BUSY alone is idle; a pending MISC_HANG_DETECT is not.
    Rig rig(ChipKind::A512);
    rig.gpu.poke(reg::byte(reg::kRbbmStatus), kRbbmStatusHiBusy);
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A512), rig.rings);
    CHECK(cp.start(params()) == CpStatus::Ok);
    rig.gpu.poke(reg::byte(reg::kRbbmInt0Status), kMiscHangDetect);
    const uint32_t nop[1] = {adreno_cs::pkt7(op::kCpNop, 0)};
    CHECK(cp.run(0, ArrayView<const uint32_t>(nop, 1)) == CpStatus::Busy);
  }
  {
    // The GPMU load (the second batch) does not drain.
    Rig rig(ChipKind::A540);
    rig.cp.stall_after = 1;
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A540), rig.rings);
    CHECK(cp.start(params()) == CpStatus::GpmuLoad);
  }
  {
    // The STAT_EVENT batch (third on A530) does not drain.
    Rig rig(ChipKind::A530);
    rig.cp.stall_after = 2;
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
    CHECK(cp.start(params()) == CpStatus::RingNotIdle);
  }
  for (const auto& [zap, want] : {std::pair{adreno_cs::ZapResult::PasUnavailable, CpStatus::ZapRetry}, std::pair{adreno_cs::ZapResult::Failed, CpStatus::ZapFailed}}) {
    Rig rig(ChipKind::A530);
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
    CpStart p = params();
    p.zap = zap;
    CHECK(cp.start(p) == want);
    CHECK_EQ(rig.cp.find(op::kCpSetProtectedMode).size(), 2);   // only the GPMU load's pair
  }
  {
    // Out of memory for the stream list: the start fails cleanly.
    Rig rig(ChipKind::A530);
    AdrenoA5xxCp cp(rig.gpu, rig.arena, rig.time, chip(ChipKind::A530), rig.rings);
    rig.arena.fail_after(0);
    CHECK(cp.start(params()) == CpStatus::Stream);
    rig.arena.clear_failures();
  }
}

}  // namespace

int main() {
  test_start_a530();
  test_start_without_where_am_i();
  test_fence_clamp();
  test_doorbell();
  test_failures();
  if (g_failed) {
    printf("AdrenoA5xxCpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxCpTest: all passed\n");
  return 0;
}
