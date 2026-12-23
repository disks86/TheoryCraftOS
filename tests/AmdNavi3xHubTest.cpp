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

// Host test of the GC 11 VM hubs (Navi3x.md section 9) against register models of GFXHUB and MMHUB: the generated tables, the MC
// placement, both enable sequences with every value of 9.4, SR-IOV, the GFXHUB 11.5.0 refusal, the CPU flush (semaphore, ACK, firmware
// path, power-down skip, timeout, lost device, the MMHUB re-arm), the ring flush packets, the fault path, and concurrent CPU flushes.
#include <stdio.h>
#include <atomic>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi3x;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi3x::reg::gc;
namespace hub = hardware::amd_navi3x::reg::hub;
namespace amd_core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x100000;
constexpr uint32_t kMmBases[2] = {0x1A000, 0x1B000};

struct Hdp final : IHdpFlush {
  std::atomic<int> calls{0};
  bool ok = true;
  bool flush_hdp() override {
    ++calls;
    return ok;
  }
};

struct Firmware final : IHubFirmwareFlush {
  bool up = true, answer = true;
  int calls = 0;
  uint32_t req = 0, request = 0, ack = 0, mask = 0;
  bool running() const override { return up; }
  bool write_wait(uint32_t r, uint32_t v, uint32_t a, uint32_t m) override {
    ++calls, req = r, request = v, ack = a, mask = m;
    return answer;
  }
};

struct Rig {
  RegisterModel mmio{"hub", kBarBytes};
  FakeDriverTime time;
  Hdp hdp;
  const hub::HubTable& table;
  ArrayView<const uint32_t> bases;
  AmdNavi3xHub hub;
  Rig(const hub::HubTable& t, HubKind kind)
      : table(t),
        bases(kind == HubKind::kGfx ? ArrayView<const uint32_t>(reg::kGcSegmentBase, 2) : ArrayView<const uint32_t>(kMmBases, 2)),
        hub(mmio, t, kind, bases) {}
  uint64_t at(hub::HubReg r, uint32_t extra = 0) const { return (uint64_t{bases[r.segment]} + r.index + extra) * 4; }
  // Every engine acknowledges every VMID, every semaphore is free.
  void acknowledge_all() {
    for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
      mmio.poke(at(table.eng0_ack, e * hub.engine_stride()), 0xFFFF);
      if (table.eng0_sem.present) mmio.poke(at(table.eng0_sem, e * hub.engine_stride()), 1);
    }
  }
};

HubEnableConfig config() {
  HubEnableConfig c;
  c.fb_start = 0x0000008000000000ull;
  c.fb_end = 0x00000083FFFFFFFFull;
  c.gart_pde = 0x0000008000100001ull;
  c.gart_start = 0x00007FFF00000000ull;
  c.gart_end = 0x00007FFF1FFFFFFFull;
  c.scratch_page = 0x0000000123456000ull;
  c.dummy_page_bus = 0x00000ABCDEF01000ull;
  c.geometry.levels = 4;
  c.geometry.page_table_depth = 3;
  c.geometry.page_table_block_size = 0;
  c.geometry.max_pfn = uint64_t{1} << 36;
  return c;
}

void test_tables() {
  CHECK(&gfxhub_table(reg::GcHeader::Gc1100) == &hub::kGfxhub3_0);
  CHECK(&gfxhub_table(reg::GcHeader::Gc1103) == &hub::kGfxhub3_0_3);
  CHECK(&gfxhub_table(reg::GcHeader::Gc1150) == &hub::kGfxhub11_5_0);
  CHECK(mmhub_table({3, 0, 0}) == &hub::kMmhub3_0_0 && mmhub_table({3, 0, 1}) == &hub::kMmhub3_0_1);
  CHECK(mmhub_table({3, 0, 2}) == &hub::kMmhub3_0_2 && mmhub_table({3, 3, 1}) == &hub::kMmhub3_3_0);
  CHECK(mmhub_table({3, 4, 0}) == nullptr && mmhub_table({3, 0, 3}) == nullptr && mmhub_table({2, 3, 0}) == nullptr);
  CHECK(l2_cntl3_base(hub::kGfxhub3_0) == 0x80120007 && l2_cntl3_base(hub::kGfxhub3_0_3) == 0x80100007);
  CHECK(l2_cntl3_base(hub::kGfxhub11_5_0) == 0x80100007 && l2_cntl3_base(hub::kMmhub3_0_0) == 0x80100007);
  // Indices from the companion: GC 11.0.0 and 11.0.3 GCVM, MMHUB 3.0.2 and 3.3.0.
  CHECK(hub::kGfxhub3_0.context0_cntl.index == 0x1688 && hub::kGfxhub3_0.eng0_req.index == 0x16AB);
  CHECK(hub::kGfxhub3_0_3.context0_cntl.index == 0x1698 && hub::kGfxhub3_0_3.eng0_req.index == 0x16BB);
  CHECK(hub::kGfxhub3_0_3.fb_offset.index == 0x15A7 && hub::kGfxhub3_0_3.fb_offset.present);   // unchanged from 11.0.0
  CHECK(hub::kMmhub3_0_2.l2_cntl.index == 0x0680 && hub::kMmhub3_3_0.l2_cntl.segment == 1 && hub::kMmhub3_3_0.l2_cntl.index == 0x0800);
  // What the document does not index: the GFXHUB 11.5.0 engines and contexts, MMHUB 3.0.1 CID2, contexts-disable outside 3.0.0.
  CHECK(!hub::kGfxhub11_5_0.eng0_req.present && !hub::kGfxhub11_5_0.context0_base_lo.present && hub::kGfxhub11_5_0.l2_cntl.present);
  CHECK(!hub::kMmhub3_0_1.bank_select_reserved_cid2.present && hub::kMmhub3_0_2.bank_select_reserved_cid2.present);
  CHECK(hub::kMmhub3_0_0.contexts_disable.present && !hub::kMmhub3_3_0.contexts_disable.present);
  CHECK(!hub::kMmhub3_0_0.cp_debug.present && hub::kGfxhub3_0.cp_debug.present);
  // The request word: VMID bit, flush type 0, the five INVALIDATE bits (19 to 23).
  CHECK(invalidate_request(3) == 0x00F80008 && invalidate_request(15, 2) == 0x00FA8000);
}

void test_vram_and_mc() {
  Rig rig(hub::kMmhub3_0_0, HubKind::kMm);
  rig.mmio.poke(rig.at(rig.table.fb_location_base), 0xAB008000);   // only FB_BASE [23:0] counts
  rig.mmio.poke(rig.at(rig.table.fb_offset), 0x00000010);
  VramLocation v;
  CHECK(rig.hub.read_vram_location(16384, &v) == HubStatus::kOk);
  CHECK(v.fb_base == 0x0000008000000000ull && v.fb_offset == 0x10000000ull && v.vram_bytes == (16ull << 30));
  CHECK(rig.hub.read_vram_location(0, &v) == HubStatus::kBadConfig);
  CHECK(rig.hub.read_vram_location(0xFFFFFFFF, &v) == HubStatus::kBadConfig);   // NBIO still in reset
  amd_core::McLayout layout;
  McPlan plan;
  plan.gc = {11, 0, 0};
  CHECK(place_mc(v, plan, &layout) == HubStatus::kOk);
  CHECK(layout.vram_start == 0x0000008000000000ull && layout.vram_end == 0x00000083FFFFFFFFull);
  CHECK(layout.gart_start == 0x00007FFF00000000ull && layout.gart_end == 0x00007FFF1FFFFFFFull && !layout.agp_enabled());
  // AGP is refused from GC 11.5.0 on even when asked for.
  plan.agp_requested = true;
  plan.gc = {11, 5, 0};
  CHECK(place_mc(v, plan, &layout) == HubStatus::kOk && !layout.agp_enabled());
  plan.gc = {10, 3, 0};
  CHECK(place_mc(v, plan, &layout) == HubStatus::kBadConfig);
  v.vram_bytes = 0;
  plan.gc = {11, 0, 0};
  CHECK(place_mc(v, plan, &layout) == HubStatus::kBadConfig);
  // A dead device reads all-ones.
  rig.mmio.set_dead(true);
  CHECK(rig.hub.read_vram_location(1024, &v) == HubStatus::kDeviceLost);
  // A hub table without FB_OFFSET (GFXHUB 11.5.0) cannot answer.
  Rig g(hub::kGfxhub11_5_0, HubKind::kGfx);
  CHECK(g.hub.read_vram_location(1024, &v) == HubStatus::kAbsent);
}

void test_gfxhub_enable() {
  Rig rig(hub::kGfxhub3_0, HubKind::kGfx);
  const hub::HubTable& t = rig.table;
  rig.acknowledge_all();
  rig.mmio.poke(rig.at(t.l2_cntl), 0xFFFFFFFF);   // fields outside the ones 9.4 names keep their value
  rig.mmio.poke(rig.at(t.cp_debug), 0x00000001);
  const HubEnableConfig c = config();
  uint32_t cntl = 0;
  CHECK(rig.hub.enable(c, rig.hdp, rig.time, &cntl) == HubStatus::kOk);
  CHECK(rig.hdp.calls == 1);
  // Step 2.
  CHECK(rig.mmio.peek(rig.at(t.context0_base_lo)) == 0x00100001 && rig.mmio.peek(rig.at(t.context0_base_hi)) == 0x80);
  CHECK(rig.mmio.peek(rig.at(t.context0_start_lo)) == 0xFFF00000 && rig.mmio.peek(rig.at(t.context0_start_hi)) == 0x7);
  CHECK(rig.mmio.peek(rig.at(t.context0_end_lo)) == 0xFFF1FFFF && rig.mmio.peek(rig.at(t.context0_end_hi)) == 0x7);
  // Step 3: no AGP window (bottom 0xFFFFFF, top 0), apertures in 256 KiB units, the two default pages.
  CHECK(rig.mmio.peek(rig.at(t.agp_bot)) == 0x00FFFFFF && rig.mmio.peek(rig.at(t.agp_top)) == 0 && rig.mmio.peek(rig.at(t.agp_base)) == 0);
  CHECK(rig.mmio.peek(rig.at(t.system_aperture_low)) == (0x0000008000000000ull >> 18));
  CHECK(rig.mmio.peek(rig.at(t.system_aperture_high)) == static_cast<uint32_t>(0x00000083FFFFFFFFull >> 18));
  CHECK(rig.mmio.peek(rig.at(t.default_addr_lsb)) == 0x00123456 && rig.mmio.peek(rig.at(t.default_addr_msb)) == 0);
  CHECK(rig.mmio.peek(rig.at(t.fault_default_lo)) == 0xABCDEF01 && rig.mmio.peek(rig.at(t.fault_default_hi)) == 0);
  using F2 = gc::GcvmL2ProtectionFaultCntl2;
  CHECK(rig.mmio.peek(rig.at(t.fault_cntl2)) == (F2::kActivePageMigrationPteReadRetry.mask() | F2::kEnableRetryFaultInterrupt.mask()));
  // Step 4.
  using L1 = gc::GcmcVmMxL1TlbCntl;
  CHECK(rig.mmio.peek(rig.at(t.l1_tlb_cntl)) == (L1::kEnableL1Tlb.place(1) | L1::kSystemAccessMode.place(3) |
                                                  L1::kEnableAdvancedDriverModel.place(1) | L1::kMtype.place(3)));
  // Step 5.
  using C = gc::GcvmL2Cntl;
  const uint32_t cleared = C::kEnableL2FragmentProcessing.mask() | C::kL2Pde0CacheTagGenerationMode.mask() |
                           C::kPdeFaultClassification.mask() | C::kContext1IdentityAccessMode.mask() | C::kIdentityModeFragmentSize.mask();
  CHECK(rig.mmio.peek(rig.at(t.l2_cntl)) == ((0xFFFFFFFFu & ~cleared) | C::kContext1IdentityAccessMode.place(1)));
  CHECK(rig.mmio.peek(rig.at(t.l2_cntl2)) == 0x3);
  using C3 = gc::GcvmL2Cntl3;
  const uint32_t cntl3 = rig.mmio.peek(rig.at(t.l2_cntl3));
  CHECK(C3::kBankSelect.take(cntl3) == 9 && C3::kL2CacheBigkFragmentSize.take(cntl3) == 6);
  CHECK((cntl3 & ~(C3::kBankSelect.mask() | C3::kL2CacheBigkFragmentSize.mask())) ==
        (0x80120007u & ~(C3::kBankSelect.mask() | C3::kL2CacheBigkFragmentSize.mask())));
  CHECK(rig.mmio.peek(rig.at(t.l2_cntl4)) == 0x00000001 && rig.mmio.peek(rig.at(t.l2_cntl5)) == 0x00003FE0);
  // Step 6.
  CHECK(rig.mmio.peek(rig.at(t.context0_cntl)) == 1);
  // Step 7.
  CHECK(rig.mmio.peek(rig.at(t.identity_low_lo)) == 0xFFFFFFFF && rig.mmio.peek(rig.at(t.identity_low_hi)) == 0xF);
  // Step 8: every context 1 to 15, and the value handed back for the MES.
  using C1 = gc::GcvmContext1Cntl;
  const uint32_t want = C1::kEnableContext.place(1) | C1::kPageTableDepth.place(3) | C1::kRangeProtectionFaultEnableDefault.mask() |
                        C1::kDummyPageProtectionFaultEnableDefault.mask() | C1::kPde0ProtectionFaultEnableDefault.mask() |
                        C1::kValidProtectionFaultEnableDefault.mask() | C1::kReadProtectionFaultEnableDefault.mask() |
                        C1::kWriteProtectionFaultEnableDefault.mask() | C1::kExecuteProtectionFaultEnableDefault.mask();
  CHECK(cntl == want);
  for (uint32_t n = 1; n < 16; ++n) {
    CHECK(rig.mmio.peek(rig.at(t.context0_cntl, n)) == want);
    CHECK(rig.mmio.peek(rig.at(t.context0_end_lo, 2 * n)) == 0xFFFFFFFF && rig.mmio.peek(rig.at(t.context0_end_hi, 2 * n)) == 0xF);
    CHECK(rig.mmio.peek(rig.at(t.context0_start_lo, 2 * n)) == 0);
  }
  // Step 9: all 18 engines.
  for (uint32_t e = 0; e < 18; ++e) {
    CHECK(rig.mmio.peek(rig.at(t.eng0_range_lo, 2 * e)) == 0xFFFFFFFF && rig.mmio.peek(rig.at(t.eng0_range_hi, 2 * e)) == 0x1F);
  }
  // Step 10.
  CHECK(rig.mmio.peek(rig.at(t.cp_debug)) == (0x1u | gc::CpDebug::kCpgUtcl1ErrorHaltDisable.mask()));
  using F = gc::GcvmL2ProtectionFaultCntl;
  const uint32_t fault = rig.mmio.peek(rig.at(t.fault_cntl));
  CHECK(fault == 0x1FFC);   // the eleven DEFAULT bits [12:2], CRASH_ON_* 0
  CHECK(F::kCrashOnNoRetryFault.take(fault) == 0 && F::kCrashOnRetryFault.take(fault) == 0);
  // Step 11: VMID 0 on engine 17, no semaphore on GFXHUB.
  CHECK(rig.mmio.peek(rig.at(t.eng0_req, 17)) == invalidate_request(0));
  CHECK(rig.mmio.writes_to(rig.at(t.eng0_sem, 17)).empty());

  // Translate further and retry, "stop on every fault".
  Rig tf(hub::kGfxhub3_0_3, HubKind::kGfx);
  tf.acknowledge_all();
  HubEnableConfig d = config();
  d.geometry.translate_further = true;
  d.no_retry = false;
  d.stop_on_every_fault = true;
  CHECK(tf.hub.enable(d, tf.hdp, tf.time, &cntl) == HubStatus::kOk);
  const uint32_t tf3 = tf.mmio.peek(tf.at(tf.table.l2_cntl3));
  CHECK(C3::kBankSelect.take(tf3) == 12 && C3::kL2CacheBigkFragmentSize.take(tf3) == 9 && (tf3 & 0x80000000u) != 0);
  CHECK(C3::kL2CacheBigkEffectiveSize.take(tf3) == C3::kL2CacheBigkEffectiveSize.take(0x80100007));
  CHECK(C1::kRetryPermissionOrInvalidPageFault.take(cntl) == 1);
  CHECK(tf.mmio.peek(tf.at(tf.table.fault_cntl)) == (F::kCrashOnNoRetryFault.mask() | F::kCrashOnRetryFault.mask()));
  // The 11.0.3 indices were used.
  CHECK(tf.mmio.peek((uint64_t{reg::kGcSegmentBase[0]} + 0x1698) * 4) == 1);

  // Failure paths: a bad window writes nothing; an HDP flush failure is reported after the sequence; an ACK timeout too.
  Rig bad(hub::kGfxhub3_0, HubKind::kGfx);
  HubEnableConfig e = config();
  e.gart_start += 0x800;
  CHECK(bad.hub.enable(e, bad.hdp, bad.time) == HubStatus::kBadConfig && bad.mmio.write_count() == 0);
  e = config();
  e.fb_end = e.fb_start - 1;
  CHECK(bad.hub.enable(e, bad.hdp, bad.time) == HubStatus::kBadConfig && bad.mmio.write_count() == 0);
  e = config();
  e.geometry.max_pfn = 0;
  CHECK(bad.hub.enable(e, bad.hdp, bad.time) == HubStatus::kBadConfig && bad.mmio.write_count() == 0);
  bad.hdp.ok = false;
  CHECK(bad.hub.enable(config(), bad.hdp, bad.time) == HubStatus::kFirmware);
  bad.hdp.ok = true;
  CHECK(bad.hub.enable(config(), bad.hdp, bad.time) == HubStatus::kTimeout);   // nobody acknowledges
  CHECK(bad.time.now_us() >= 100000);
}

void test_gfxhub_11_5_refused() {
  Rig rig(hub::kGfxhub11_5_0, HubKind::kGfx);
  CHECK(rig.hub.enable(config(), rig.hdp, rig.time) == HubStatus::kAbsent);
  CHECK(rig.mmio.write_count() == 0 && rig.hdp.calls == 0);
  CHECK(rig.hub.set_context_base(1, 0x1000) == HubStatus::kAbsent);
  AmdNavi3xHub::FlushOptions o;
  CHECK(rig.hub.flush_cpu(1, o, rig.hdp, rig.time) == HubStatus::kAbsent && rig.mmio.write_count() == 0);
  // The registers it does have are reached at the 11.5.0 indices.
  FaultStatus s;
  CHECK(rig.hub.read_fault(&s) == HubStatus::kOk);
  CHECK(rig.mmio.read_count((uint64_t{reg::kGcSegmentBase[0]} + 0x15CC) * 4) == 2);
  CHECK(rig.hub.disable() == HubStatus::kOk);
  CHECK(rig.mmio.writes_to((uint64_t{reg::kGcSegmentBase[0]} + 0x168C) * 4).size() == 1);
}

void test_mmhub_enable() {
  Rig rig(hub::kMmhub3_0_0, HubKind::kMm);
  const hub::HubTable& t = rig.table;
  rig.acknowledge_all();
  uint32_t cntl = 0;
  CHECK(rig.hub.enable(config(), rig.hdp, rig.time, &cntl) == HubStatus::kOk);
  CHECK(rig.mmio.peek(rig.at(t.l2_cntl3)) == ((0x80100007u & ~0x3Fu & ~(0x1Fu << 15)) | 9u | (6u << 15)));
  CHECK(rig.mmio.writes_to(rig.at(t.contexts_disable)).empty());   // only under SR-IOV
  // The VMID 0 flush took the semaphore of engine 17, released it, and re-armed the hub.
  CHECK(rig.mmio.read_count(rig.at(t.eng0_sem, 17)) >= 1 && rig.mmio.peek(rig.at(t.eng0_sem, 17)) == 0);
  CHECK((rig.mmio.peek(rig.at(t.bank_select_reserved_cid2)) & (1u << 25)) != 0);
  CHECK(rig.mmio.peek(rig.at(t.eng0_req, 17)) == invalidate_request(0));
  // MMHUB 3.3.0: segment 1, no CID2 re-arm.
  Rig apu(hub::kMmhub3_3_0, HubKind::kMm);
  apu.acknowledge_all();
  CHECK(apu.hub.enable(config(), apu.hdp, apu.time) == HubStatus::kOk);
  CHECK(apu.mmio.peek((uint64_t{kMmBases[1]} + 0x0840) * 4) == 1);   // MMVM_CONTEXT0_CNTL
  // SR-IOV on MMHUB 3.0.0: CONTEXTS_DISABLE = 0, no L2 / identity / fault-control writes, no semaphore.
  Rig vf(hub::kMmhub3_0_0, HubKind::kMm);
  vf.acknowledge_all();
  vf.mmio.poke(vf.at(vf.table.contexts_disable), 0xFFFF);
  HubEnableConfig c = config();
  c.sriov = true;
  CHECK(vf.hub.enable(c, vf.hdp, vf.time) == HubStatus::kOk);
  CHECK(vf.mmio.peek(vf.at(vf.table.contexts_disable)) == 0 && vf.mmio.writes_to(vf.at(vf.table.l2_cntl)).empty());
  CHECK(vf.mmio.writes_to(vf.at(vf.table.fault_cntl)).empty() && vf.mmio.writes_to(vf.at(vf.table.identity_low_lo)).empty());
  CHECK(vf.mmio.read_count(vf.at(vf.table.eng0_sem, 17)) == 0);
  CHECK(vf.mmio.writes_to(vf.at(vf.table.bank_select_reserved_cid2)).empty());
  CHECK(vf.mmio.peek(vf.at(vf.table.agp_bot)) == 0x00FFFFFF);   // MMHUB keeps step 3 under SR-IOV
  // SR-IOV on GFXHUB 3.0: the VF writes its FB location (step 1); on 3.0.3 step 3 is skipped.
  Rig g(hub::kGfxhub3_0, HubKind::kGfx);
  g.acknowledge_all();
  CHECK(g.hub.enable(c, g.hdp, g.time) == HubStatus::kOk);
  CHECK(g.mmio.peek(g.at(g.table.fb_location_base)) == 0x8000 && g.mmio.peek(g.at(g.table.fb_location_top)) == 0x83FF);
  Rig g3(hub::kGfxhub3_0_3, HubKind::kGfx);
  g3.acknowledge_all();
  CHECK(g3.hub.enable(c, g3.hdp, g3.time) == HubStatus::kOk);
  CHECK(g3.mmio.writes_to(g3.at(g3.table.agp_bot)).empty() && g3.mmio.writes_to(g3.at(g3.table.fb_location_base)).empty());
}

void test_disable_and_interrupts() {
  Rig rig(hub::kGfxhub3_0, HubKind::kGfx);
  const hub::HubTable& t = rig.table;
  for (uint32_t n = 0; n < 16; ++n) rig.mmio.poke(rig.at(t.context0_cntl, n), 0x3);
  CHECK(rig.hub.set_fault_interrupts(true) == HubStatus::kOk);
  for (uint32_t n = 0; n < 16; ++n) CHECK(rig.mmio.peek(rig.at(t.context0_cntl, n)) == (0x3u | 0x2AAA00u));
  CHECK(rig.hub.set_fault_interrupts(false) == HubStatus::kOk && rig.mmio.peek(rig.at(t.context0_cntl, 15)) == 0x3);
  rig.mmio.poke(rig.at(t.l1_tlb_cntl), 0xFFFFFFFF);
  rig.mmio.poke(rig.at(t.l2_cntl), 0xFFFFFFFF);
  rig.mmio.poke(rig.at(t.l2_cntl3), 0x80120007);
  CHECK(rig.hub.disable() == HubStatus::kOk);
  for (uint32_t n = 0; n < 16; ++n) CHECK(rig.mmio.peek(rig.at(t.context0_cntl, n)) == 0);
  CHECK(rig.mmio.peek(rig.at(t.l1_tlb_cntl)) == (0xFFFFFFFFu & ~0x41u) && rig.mmio.peek(rig.at(t.l2_cntl)) == 0xFFFFFFFE);
  CHECK(rig.mmio.peek(rig.at(t.l2_cntl3)) == 0);
}

void test_cpu_flush() {
  Rig rig(hub::kMmhub3_0_2, HubKind::kMm);
  const hub::HubTable& t = rig.table;
  rig.acknowledge_all();
  AmdNavi3xHub::FlushOptions o;
  o.semaphore = true;
  CHECK(rig.hub.set_context_base(5, 0x0000001234567001ull) == HubStatus::kOk);
  CHECK(rig.mmio.peek(rig.at(t.context0_base_lo, 10)) == 0x34567001 && rig.mmio.peek(rig.at(t.context0_base_hi, 10)) == 0x12);
  CHECK(rig.hub.set_context_base(16, 0) == HubStatus::kBadConfig);
  CHECK(rig.hub.flush_cpu(5, o, rig.hdp, rig.time) == HubStatus::kOk && rig.hdp.calls == 1);
  CHECK(rig.mmio.peek(rig.at(t.eng0_req, 17)) == invalidate_request(5) && rig.mmio.peek(rig.at(t.eng0_sem, 17)) == 0);
  CHECK((rig.mmio.peek(rig.at(t.bank_select_reserved_cid2)) & (1u << 25)) != 0);
  CHECK(rig.mmio.read_count(rig.at(t.bank_select_reserved_cid2)) == 2);   // read-modify-write, then the read back
  // Bad arguments.
  CHECK(rig.hub.flush_cpu(16, o, rig.hdp, rig.time) == HubStatus::kBadConfig);
  o.flush_type = 8;
  CHECK(rig.hub.flush_cpu(1, o, rig.hdp, rig.time) == HubStatus::kBadConfig);
  o.flush_type = 0;
  // The semaphore never comes: timeout, nothing requested.
  rig.mmio.poke(rig.at(t.eng0_sem, 17), 0);
  rig.mmio.clear_log();
  CHECK(rig.hub.flush_cpu(1, o, rig.hdp, rig.time) == HubStatus::kTimeout);
  CHECK(rig.mmio.writes_to(rig.at(t.eng0_req, 17)).empty());
  // The ACK never comes: timeout, and the semaphore is released anyway; no re-arm.
  rig.mmio.poke(rig.at(t.eng0_sem, 17), 1);
  rig.mmio.poke(rig.at(t.eng0_ack, 17), 0);
  rig.mmio.clear_log();
  CHECK(rig.hub.flush_cpu(2, o, rig.hdp, rig.time) == HubStatus::kTimeout);
  CHECK(rig.mmio.writes_to(rig.at(t.eng0_sem, 17)) == std::vector<uint64_t>{0});
  CHECK(rig.mmio.writes_to(rig.at(t.bank_select_reserved_cid2)).empty());
  // The firmware path: no register access at all, the absolute dwords of engine 17.
  Firmware fw;
  o.firmware = &fw;
  rig.mmio.clear_log();
  CHECK(rig.hub.flush_cpu(4, o, rig.hdp, rig.time) == HubStatus::kOk && rig.mmio.accesses().empty());
  CHECK(fw.calls == 1 && fw.request == invalidate_request(4) && fw.mask == 0x10);
  CHECK(uint64_t{fw.req} * 4 == rig.at(t.eng0_req, 17) && uint64_t{fw.ack} * 4 == rig.at(t.eng0_ack, 17));
  fw.answer = false;
  CHECK(rig.hub.flush_cpu(4, o, rig.hdp, rig.time) == HubStatus::kFirmware);
  fw.up = false;   // not running: the register path again
  rig.mmio.poke(rig.at(t.eng0_ack, 17), 0xFFFF);
  rig.mmio.poke(rig.at(t.eng0_sem, 17), 1);
  CHECK(rig.hub.flush_cpu(4, o, rig.hdp, rig.time) == HubStatus::kOk && fw.calls == 2);
  // A lost device.
  rig.mmio.set_dead(true);
  CHECK(rig.hub.flush_cpu(4, o, rig.hdp, rig.time) == HubStatus::kDeviceLost);
  // GFXHUB while GC is powered down: skipped, no HDP flush either; an HDP failure stops a flush.
  Rig g(hub::kGfxhub3_0, HubKind::kGfx);
  AmdNavi3xHub::FlushOptions go;
  go.gc_powered = false;
  CHECK(g.hub.flush_cpu(1, go, g.hdp, g.time) == HubStatus::kSkipped && g.hdp.calls == 0 && g.mmio.write_count() == 0);
  go.gc_powered = true;
  g.hdp.ok = false;
  CHECK(g.hub.flush_cpu(1, go, g.hdp, g.time) == HubStatus::kFirmware && g.mmio.write_count() == 0);
  // GFXHUB never takes the semaphore even when asked.
  g.hdp.ok = true;
  g.acknowledge_all();
  g.mmio.clear_log();
  go.semaphore = true;
  CHECK(g.hub.flush_cpu(1, go, g.hdp, g.time) == HubStatus::kOk && g.mmio.read_count(g.at(g.table.eng0_sem, 17)) == 0);
}

void test_ring_flush() {
  Rig rig(hub::kMmhub3_0_0, HubKind::kMm);
  const hub::HubTable& t = rig.table;
  uint32_t ring[64] = {};
  amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(ring, 64), amd_core::CpGeneration::kGfx11);
  CHECK(rig.hub.emit_vm_flush(w, 4, 3, 0x0000004000000001ull, true));
  const uint32_t sem = static_cast<uint32_t>(rig.at(t.eng0_sem, 4) / 4), req = static_cast<uint32_t>(rig.at(t.eng0_req, 4) / 4);
  const uint32_t ack = static_cast<uint32_t>(rig.at(t.eng0_ack, 4) / 4);
  const uint32_t lo = static_cast<uint32_t>(rig.at(t.context0_base_lo, 6) / 4), hi = static_cast<uint32_t>(rig.at(t.context0_base_hi, 6) / 4);
  // WAIT_REG_MEM on SEM (register space, equal, reference 1, mask 1, interval 0x20).
  CHECK(ring[0] == amd_core::pm4::type3_header(0x3C, 5) && ring[1] == 3 && ring[2] == sem && ring[4] == 1 && ring[5] == 1 &&
        ring[6] == 0x20);
  // WRITE_DATA of the two base words (register, write confirm).
  CHECK(ring[7] == amd_core::pm4::type3_header(0x37, 3) && ring[9] == lo && ring[11] == 0x00000001);
  CHECK(ring[12] == amd_core::pm4::type3_header(0x37, 3) && ring[14] == hi && ring[16] == 0x40);
  // WAIT_REG_MEM write-wait-write REQ / ACK.
  CHECK(ring[17] == amd_core::pm4::type3_header(0x3C, 5) && ring[18] == (3u | 1u << 6) && ring[19] == req && ring[20] == ack);
  CHECK(ring[21] == invalidate_request(3) && ring[22] == 0x8 && ring[23] == 0x20);
  // WRITE_DATA SEM = 0.
  CHECK(ring[24] == amd_core::pm4::type3_header(0x37, 3) && ring[26] == sem && ring[28] == 0 && w.written() == 29);
  // GFXHUB: no semaphore packets.
  Rig g(hub::kGfxhub3_0, HubKind::kGfx);
  uint32_t ring2[64] = {};
  amd_core::AmdCorePm4Writer w2(ArrayView<uint32_t>(ring2, 64), amd_core::CpGeneration::kGfx11);
  CHECK(g.hub.emit_vm_flush(w2, 4, 3, 0x1, true) && w2.written() == 17);
  // Bad arguments refuse the writer.
  amd_core::AmdCorePm4Writer w3(ArrayView<uint32_t>(ring2, 64), amd_core::CpGeneration::kGfx11);
  CHECK(!g.hub.emit_vm_flush(w3, 18, 3, 0x1, false) && !w3.ok());
  amd_core::AmdCorePm4Writer w4(ArrayView<uint32_t>(ring2, 64), amd_core::CpGeneration::kGfx11);
  CHECK(!g.hub.emit_vm_flush(w4, 1, 16, 0x1, false) && !w4.ok());
  // No room: the writer fails and nothing past the room is written.
  uint32_t tiny[8] = {};
  amd_core::AmdCorePm4Writer w5(ArrayView<uint32_t>(tiny, 8), amd_core::CpGeneration::kGfx11);
  CHECK(!g.hub.emit_vm_flush(w5, 1, 1, 0x1, false));
  // SDMA on GFXHUB: two SRBM_WRITEs and the VM invalidation packet; refused on MMHUB.
  uint32_t sring[32] = {};
  amd_core::AmdCoreSdmaWriter s(ArrayView<uint32_t>(sring, 32), amd_core::SdmaVersion::k6);
  CHECK(g.hub.emit_vm_flush(s, 7, 2, 0x0000002000000001ull));
  const uint32_t glo = static_cast<uint32_t>(g.at(g.table.context0_base_lo, 4) / 4);
  CHECK(sring[0] == (14u | 0xFu << 28) && sring[1] == glo && sring[2] == 1);
  CHECK(sring[3] == (14u | 0xFu << 28) && sring[5] == 0x20);
  CHECK((sring[6] & 0xFF) == 8 && ((sring[6] >> 8) & 0xFF) == 4 && ((sring[6] >> 16) & 0x1F) == 7 && ((sring[6] >> 24) & 0x1F) == 0x1F);
  CHECK(sring[7] == invalidate_request(2) && sring[8] == 0xFFFFFFFF && sring[9] == (0x4u | 0x1Fu << 16) && s.written() == 10);
  amd_core::AmdCoreSdmaWriter s2(ArrayView<uint32_t>(sring, 32), amd_core::SdmaVersion::k6);
  CHECK(!rig.hub.emit_vm_flush(s2, 7, 2, 0x1) && !s2.ok());
}

void test_faults() {
  using S = gc::GcvmL2ProtectionFaultStatus;
  const uint32_t raw = S::kMoreFaults.place(1) | S::kWalkerError.place(5) | S::kPermissionFaults.place(0xA) | S::kMappingError.place(1) |
                       S::kCid.place(5) | S::kRw.place(1) | S::kVmid.place(9) | S::kVfid.place(3) | S::kPrt.place(1);
  const FaultStatus f = decode_fault_status(raw);
  CHECK(f.raw == raw && f.more_faults && f.walker_error == 5 && f.permission_faults == 0xA && f.mapping_error && f.cid == 5 && f.write);
  CHECK(!f.atomic && f.vmid == 9 && !f.vf && f.vfid == 3 && f.prt);
  CHECK(gfxhub_client_name(5) != nullptr && gfxhub_client_name(1) == nullptr && gfxhub_client_name(17) != nullptr &&
        gfxhub_client_name(18) == nullptr);
  CHECK(mmhub3_client_name(20, true) != nullptr && mmhub3_client_name(20, false) == nullptr && mmhub3_client_name(52, false) != nullptr);
  CHECK(mmhub3_client_name(15, true) != nullptr && mmhub3_client_name(15, false) == nullptr && mmhub3_client_name(16, false) != nullptr);
  CHECK(mmhub3_client_name(9, true) == nullptr && mmhub3_client_name(60, true) == nullptr);
  const FaultVector v = decode_fault_vector(0x00ABCDEF, 0xA5, 0xFFFF);
  CHECK(v.address == ((0xABCDEFull << 12) | (0x5ull << 44)) && v.retry && v.write && v.cam_index == 0x3FF);
  CHECK(!decode_fault_vector(0, 0x40, 0).retry && !decode_fault_vector(0, 0x40, 0).write);
  // GFXHUB reads the status twice and uses the second; then re-arms.
  Rig g(hub::kGfxhub3_0, HubKind::kGfx);
  g.mmio.define(g.at(g.table.fault_status)).script({0x1, raw});
  g.mmio.poke(g.at(g.table.fault_cntl), 0x1FFC);
  FaultStatus got;
  CHECK(g.hub.read_fault(&got) == HubStatus::kOk && got.raw == raw);
  CHECK(g.mmio.peek(g.at(g.table.fault_cntl)) == 0x1FFD);
  // MMHUB reads once.
  Rig m(hub::kMmhub3_0_0, HubKind::kMm);
  m.mmio.define(m.at(m.table.fault_status)).script({raw, 0x1});
  CHECK(m.hub.read_fault(&got) == HubStatus::kOk && got.raw == raw && m.mmio.read_count(m.at(m.table.fault_status)) == 1);
  m.mmio.set_dead(true);
  CHECK(m.hub.read_fault(&got) == HubStatus::kDeviceLost);
}

// Several threads flushing through engine 17 at once: the semaphore is never seen taken twice and every request is answered.
void test_concurrent_flush() {
  Rig rig(hub::kMmhub3_0_0, HubKind::kMm);
  const hub::HubTable& t = rig.table;
  std::atomic<int> holders{0}, overlap{0};
  const uint64_t sem = rig.at(t.eng0_sem, 17), ack = rig.at(t.eng0_ack, 17), req = rig.at(t.eng0_req, 17);
  rig.mmio.define(sem).on_read([&](uint64_t) -> uint64_t {
    if (holders.fetch_add(1) != 0) overlap.fetch_add(1);
    return 1;
  });
  rig.mmio.define(sem).on_write([&](uint64_t) { holders.fetch_sub(1); });
  rig.mmio.define(req).on_write([&](uint64_t v) { rig.mmio.poke(ack, v & 0xFFFF); });
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      AmdNavi3xHub::FlushOptions o;
      o.semaphore = true;
      for (int k = 0; k < 200; ++k) {
        if (rig.hub.flush_cpu(static_cast<uint32_t>((i + k) % 16), o, rig.hdp, rig.time) != HubStatus::kOk) failures.fetch_add(1);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(failures.load() == 0 && overlap.load() == 0 && holders.load() == 0);
}

}  // namespace

int main() {
  test_tables();
  test_vram_and_mc();
  test_gfxhub_enable();
  test_gfxhub_11_5_refused();
  test_mmhub_enable();
  test_disable_and_interrupts();
  test_cpu_flush();
  test_ring_flush();
  test_faults();
  test_concurrent_flush();
  if (g_failed) {
    printf("AmdNavi3xHubTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xHubTest: all passed\n");
  return 0;
}
