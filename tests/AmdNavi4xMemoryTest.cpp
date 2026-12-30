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

// Host test of the memory management of docs/Hardware/AMD/Navi4x.md section 9 against the register model: the two hub layouts
// against the AmdgpuCore GFXHUB 12.0 / MMHUB 4.1 layouts (two readings of the same registers), the 9.3 enable and disable sequences,
// the 9.4 flush through engine 17 with the MMHUB semaphore and every way it can fail, the 9.5 fault status and client names, the
// clock gating of MMHUB and ATHUB, the PASID table, the 9.1 plan, the GART in a modelled frame-buffer aperture, the 9.2 page tables
// of a process, allocation failure at every index, and several threads flushing at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmHub.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

namespace core = hardware::amd_core;

constexpr uint32_t kFbBaseField = 0x8000;                  // video memory at MC 0x80_0000_0000
constexpr uint64_t kVramStart = uint64_t{kFbBaseField} << 24;
constexpr uint32_t kVramMib = 16384;                        // 16 GiB
constexpr uint64_t kApertureBytes = 4ull << 20;             // a small frame-buffer BAR

reg::Reg nth(reg::Reg r, uint32_t stride, uint32_t n) { return reg::Reg{r.block, r.segment, r.index + stride * n}; }

// The device as bring-up finds it: video memory reported, the engine 17 semaphores free, every acknowledge bit set.
void prepare(FakeNavi4xGpu& gpu, bool acks = true) {
  gpu.regs.poke(gpu.at(reg::kMmmcVmFbLocationBase), kFbBaseField);
  gpu.regs.poke(gpu.at(reg::kMmmcVmFbOffset), 0);
  gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), kVramMib);
  for (Hub h : {Hub::kGfx, Hub::kMm}) {
    const HubRegisters& r = hub_registers(h);
    // Reading the semaphore acquires it (reads 1 while it is free); the hub keeps no state the test needs.
    gpu.regs.define(gpu.at(nth(r.inv_sem0, 1, 17))).on_read([](uint64_t) -> uint64_t { return 1; });
    if (acks) gpu.regs.poke(gpu.at(nth(r.inv_ack0, 1, 17)), 0xFFFF);
  }
}

// --- the two readings of the hub and IH registers ---------------------------------------------------------------------------------------
bool same(reg::Reg ours, core::reg::Reg theirs) { return theirs.present() && ours.segment == theirs.segment && ours.index == theirs.offset; }

void test_layouts_agree() {
  struct Pair {
    Hub hub;
    const core::reg::HubLayout* layout;
  };
  const Pair pairs[] = {{Hub::kGfx, core::gfxhub_layout(IpVersion{12, 0, 1})}, {Hub::kMm, core::mmhub_layout(IpVersion{4, 1, 0})}};
  for (const Pair& p : pairs) {
    CHECK(p.layout != nullptr);
    if (!p.layout) continue;
    const HubRegisters& r = hub_registers(p.hub);
    const core::reg::HubLayout& l = *p.layout;
    CHECK(same(r.agp_base, l.agp_base) && same(r.agp_bot, l.agp_bot) && same(r.agp_top, l.agp_top));
    CHECK(same(r.aperture_low, l.system_aperture_low) && same(r.aperture_high, l.system_aperture_high));
    CHECK(same(r.default_lsb, l.default_addr_lsb) && same(r.default_msb, l.default_addr_msb));
    CHECK(same(r.l1_tlb_cntl, l.l1_tlb_cntl) && same(r.l2_cntl, l.l2_cntl) && same(r.l2_cntl2, l.l2_cntl2) && same(r.l2_cntl3, l.l2_cntl3));
    CHECK(same(r.l2_cntl4, l.l2_cntl4) && same(r.l2_cntl5, l.l2_cntl5));
    CHECK(same(r.fault_cntl, l.fault_cntl) && same(r.fault_cntl2, l.fault_cntl2) && same(r.fault_status, l.fault_status));
    CHECK(same(r.fault_default_lo, l.fault_default_lo) && same(r.fault_default_hi, l.fault_default_hi));
    CHECK(same(r.identity_low_lo, l.identity_low_lo) && same(r.identity_offset_hi, l.identity_offset_hi));
    CHECK(same(r.context0_cntl, l.context0_cntl) && same(r.context1_cntl, l.context1_cntl));
    CHECK(same(r.context0_base_lo, l.context0_base_lo) && same(r.context1_base_lo, l.context1_base_lo));
    CHECK(same(r.context0_start_lo, l.context0_start_lo) && same(r.context0_end_hi, l.context0_end_hi));
    CHECK(same(r.inv_sem0, l.inv_sem) && same(r.inv_req0, l.inv_req) && same(r.inv_ack0, l.inv_ack));
    CHECK(same(r.inv_range_lo0, l.inv_range_lo) && same(r.inv_range_hi0, l.inv_range_hi) && same(r.inv_range_lo1, l.inv_range1_lo));
    CHECK(same(r.fb_offset, l.fb_offset) && same(r.fb_location_base, l.fb_location_base));
    if (r.has_cid2) CHECK(same(r.cid2, l.bank_select_reserved_cid2));
    // Engine 17 and context 15, derived by both.
    CHECK(engine_register(r, r.inv_req0, 17).index == l.inv_req.offset + 17);
    CHECK(engine_register(r, r.inv_range_hi0, 17).index == l.inv_range_hi.offset + 34);
    CHECK(context_register(r.context0_end_hi, r.context0_end_lo, r.context1_end_lo, 15).index == l.context0_end_hi.offset + 30);
  }
  // GFXHUB engine 17: GCVM_INVALIDATE_ENG17_SEM/REQ/ACK at 0x1646, 0x1658, 0x166A.
  const HubRegisters& g = hub_registers(Hub::kGfx);
  CHECK(engine_register(g, g.inv_sem0, 17).index == 0x1646 && engine_register(g, g.inv_req0, 17).index == 0x1658 &&
        engine_register(g, g.inv_ack0, 17).index == 0x166A);
  const HubRegisters& m = hub_registers(Hub::kMm);
  CHECK(engine_register(m, m.inv_sem0, 17).index == 0x0586 && engine_register(m, m.inv_req0, 17).index == 0x0598 &&
        engine_register(m, m.inv_ack0, 17).index == 0x05AA);
}

// --- 9.3 --------------------------------------------------------------------------------------------------------------------------------------
HubConfig config() {
  HubConfig c;
  c.vram_start = kVramStart;
  c.vram_end = kVramStart + (16ull << 30) - 1;
  c.gart_table = 0x300000;
  c.gart_start = 0;
  c.gart_end = (512ull << 20) - 1;
  c.agp_start = 0xFFFFFFFFFFFFull;
  c.agp_end = 0;
  c.scratch_page = 0x12345000;
  c.dummy_page = 0x1'2345'6000;
  c.max_pfn = 1ull << 36;
  return c;
}

void test_hub_init(Hub hub) {
  FakeNavi4xGpu gpu;
  AmdNavi4xVmHub h(gpu.mmio, hub);
  const HubRegisters& r = hub_registers(hub);
  CHECK(h.init(config()) == HubStatus::kOk);
  auto at = [&](reg::Reg x) { return gpu.at(x); };
  // Step 1 in the document's order.
  CHECK(gpu.regs.wrote_in_order({{at(r.context0_base_lo), 0x300001}, {at(r.context0_base_hi), 0}, {at(r.context0_start_lo), 0},
                                 {at(r.context0_start_hi), 0}, {at(r.context0_end_lo), 0x1FFFF}, {at(r.context0_end_hi), 0}}));
  // Step 2.
  CHECK(gpu.regs.peek(at(r.agp_base)) == 0 && gpu.regs.peek(at(r.agp_bot)) == 0xFFFFFF && gpu.regs.peek(at(r.agp_top)) == 0);
  CHECK(gpu.regs.peek(at(r.aperture_low)) == (kVramStart >> 18));
  CHECK(gpu.regs.peek(at(r.aperture_high)) == ((kVramStart + (16ull << 30) - 1) >> 18));   // max(VRAM end, AGP end 0) >> 18
  CHECK(gpu.regs.peek(at(r.default_lsb)) == 0x12345 && gpu.regs.peek(at(r.default_msb)) == 0);
  CHECK(gpu.regs.peek(at(r.fault_default_lo)) == 0x123456 && gpu.regs.peek(at(r.fault_default_hi)) == 0);
  // ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY bit 18; ENABLE_RETRY_FAULT_INTERRUPT bit 19 on GFXHUB only.
  CHECK(gpu.regs.peek(at(r.fault_cntl2)) == (hub == Hub::kGfx ? 0xC0000u : 0x40000u));
  // Steps 3 and 4: worked out by hand from the field positions of the companion.
  CHECK(gpu.regs.peek(at(r.l1_tlb_cntl)) == 0x1859);          // ENABLE_L1_TLB, SYSTEM_ACCESS_MODE 3, ADVANCED_DRIVER_MODEL, MTYPE 3
  CHECK(gpu.regs.peek(at(r.l2_cntl)) == 0x80801);             // ENABLE_L2_CACHE, DEFAULT_PAGE_OUT, CONTEXT1_IDENTITY_ACCESS_MODE 1
  CHECK(gpu.regs.peek(at(r.l2_cntl2)) == 0x3);
  CHECK(gpu.regs.peek(at(r.l2_cntl3)) == 0x80130009);         // both defaults with BANK_SELECT 9, BIGK 6
  CHECK(gpu.regs.peek(at(r.l2_cntl4)) == 0x01 && gpu.regs.peek(at(r.l2_cntl5)) == 0x3FE0);
  // Step 5: context 0 enabled, depth 0.
  CHECK(gpu.regs.peek(at(r.context0_cntl)) == 1);
  // Step 6.
  CHECK(gpu.regs.peek(at(r.identity_low_lo)) == 0xFFFFFFFF && gpu.regs.peek(at(r.identity_low_hi)) == 0xF);
  // Step 7: contexts 1..15: ENABLE, depth 3, the seven ENABLE_DEFAULT bits (11, 13, 15, 17, 19, 21, 23), no retry.
  for (uint32_t n = 1; n < 16; ++n) {
    CHECK(gpu.regs.peek(at(nth(r.context0_cntl, 1, n))) == (0x1 | 0x6 | 0xAAA800));
    CHECK(gpu.regs.peek(at(nth(r.context0_end_lo, 2, n))) == 0xFFFFFFFF && gpu.regs.peek(at(nth(r.context0_end_hi, 2, n))) == 0xF);
    CHECK(gpu.regs.peek(at(nth(r.context0_start_lo, 2, n))) == 0);
  }
  // Step 8: 18 engines.
  for (uint32_t e = 0; e < 18; ++e) {
    CHECK(gpu.regs.peek(at(nth(r.inv_range_lo0, 2, e))) == 0xFFFFFFFF && gpu.regs.peek(at(nth(r.inv_range_hi0, 2, e))) == 0x1F);
  }
  // Step 9: every *_ENABLE_DEFAULT (bits 2..12), no crash bits; CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE on GFXHUB only.
  const uint32_t fault = static_cast<uint32_t>(gpu.regs.peek(at(r.fault_cntl)));
  CHECK((fault & 0x1FFC) == 0x1FFC && (fault & (reg::kGcvmL2ProtectionFaultCntl_CrashOnNoRetryFault.mask() |
                                                 reg::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault.mask())) == 0);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kCpDebug)).size() == (hub == Hub::kGfx ? 1u : 0u));
  if (hub == Hub::kGfx) CHECK(gpu.regs.peek(gpu.at(reg::kCpDebug)) == reg::kCpDebug_CpgUtcl1ErrorHaltDisable.mask());
  CHECK(gpu.regs.violations().empty());

  // Retry faults on and redirect-to-dummy: the other values of the two choices.
  FakeNavi4xGpu gpu2;
  AmdNavi4xVmHub h2(gpu2.mmio, hub);
  HubConfig c = config();
  c.retry_faults = true;
  c.stop_on_faults = false;
  CHECK(h2.init(c) == HubStatus::kOk);
  CHECK(gpu2.regs.peek(gpu2.at(nth(r.context0_cntl, 1, 5))) == (0x1 | 0x6 | 0xAAA800 | 0x100));
  const uint32_t fault2 = static_cast<uint32_t>(gpu2.regs.peek(gpu2.at(r.fault_cntl)));
  CHECK((fault2 & 0x1FFC) == 0 && (fault2 & reg::kGcvmL2ProtectionFaultCntl_CrashOnRetryFault.mask()) != 0);
}

void test_hub_refusals() {
  FakeNavi4xGpu gpu;
  AmdNavi4xVmHub h(gpu.mmio, Hub::kGfx);
  HubConfig c = config();
  c.gart_table = 0x300800;   // not page aligned
  CHECK(h.init(c) == HubStatus::kBadConfig);
  c = config();
  c.vram_end = c.vram_start - 1;
  CHECK(h.init(c) == HubStatus::kBadConfig);
  c = config();
  c.max_pfn = 0;
  CHECK(h.init(c) == HubStatus::kBadConfig);
  CHECK(gpu.regs.writes().empty());
  // MMHUB absent from the discovery table: nothing written.
  drivertest::navi4x::SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kMmhub)] = 0;
  FakeNavi4xGpu partial(bases);
  AmdNavi4xVmHub mm(partial.mmio, Hub::kMm);
  CHECK(mm.init(config()) == HubStatus::kBadConfig);
  CHECK(partial.regs.writes().empty());
}

void test_hub_disable() {
  FakeNavi4xGpu gpu;
  AmdNavi4xVmHub h(gpu.mmio, Hub::kMm);
  CHECK(h.init(config()) == HubStatus::kOk);
  h.disable();
  const HubRegisters& r = h.registers();
  for (uint32_t n = 0; n < 16; ++n) CHECK(gpu.regs.peek(gpu.at(nth(r.context0_cntl, 1, n))) == 0);
  CHECK(gpu.regs.peek(gpu.at(r.l1_tlb_cntl)) == 0x1818);   // ENABLE_L1_TLB and ADVANCED_DRIVER_MODEL cleared, the rest kept
  CHECK(gpu.regs.peek(gpu.at(r.l2_cntl)) == 0x80800);
  CHECK(gpu.regs.peek(gpu.at(r.l2_cntl3)) == 0);
}

// --- 9.4 --------------------------------------------------------------------------------------------------------------------------------------
struct Hubs {
  explicit Hubs(FakeNavi4xGpu& gpu, bool vf = false)
      : gfx(gpu.mmio, Hub::kGfx), mm(gpu.mmio, Hub::kMm), tlb(gfx, mm, hdp_remap(gpu.mmio, 4096, false), vf) {}
  AmdNavi4xVmHub gfx, mm;
  AmdNavi4xTlb tlb;
};

void test_flush() {
  const HubRegisters& g = hub_registers(Hub::kGfx);
  const HubRegisters& m = hub_registers(Hub::kMm);
  {
    FakeNavi4xGpu gpu;
    prepare(gpu);
    Hubs hubs(gpu);
    const uint64_t hdp = hdp_remap(gpu.mmio, 4096, false).mem_flush_byte;
    // GFXHUB before the graphics core is up: only the HDP flush happens.
    CHECK(hubs.tlb.flush(Hub::kGfx, 0) == HubStatus::kPoweredOff);
    CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).empty());
    hubs.tlb.set_gfx_powered(true);
    gpu.regs.clear_log();
    CHECK(hubs.tlb.flush(Hub::kGfx, 3, FlushType::kHeavyweight) == HubStatus::kOk);
    // HDP flush, then REQ = VMID 3, FLUSH_TYPE 2, the five INVALIDATE bits; no semaphore on GFXHUB.
    CHECK(gpu.regs.wrote_exactly({{hdp, 0}, {gpu.at(nth(g.inv_req0, 1, 17)), 0x00F80008u | (2u << 16)}}));
    CHECK(gpu.regs.read_count(gpu.at(nth(g.inv_sem0, 1, 17))) == 0);
    // MMHUB: semaphore, REQ with FLUSH_TYPE 0 whatever was asked, release, private invalidation.
    gpu.regs.clear_log();
    CHECK(hubs.tlb.flush(Hub::kMm, 5, FlushType::kHeavyweight) == HubStatus::kOk);
    CHECK(gpu.regs.wrote_exactly({{hdp, 0}, {gpu.at(nth(m.inv_req0, 1, 17)), 0x00F80020u}, {gpu.at(nth(m.inv_sem0, 1, 17)), 0},
                                  {gpu.at(m.cid2), 1u << 25}}));
    CHECK(gpu.regs.read_count(gpu.at(nth(m.inv_sem0, 1, 17))) >= 1 && gpu.regs.read_count(gpu.at(m.cid2)) == 2);
    CHECK(hubs.tlb.flush(Hub::kMm, 16) == HubStatus::kBadVmid);
    // Both hubs.
    gpu.regs.clear_log();
    CHECK(hubs.tlb.flush_all(0) == HubStatus::kOk);
    CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).size() == 1 && gpu.regs.writes_to(gpu.at(nth(m.inv_req0, 1, 17))).size() == 1);
    // Binding a page directory: base | 1 for that context, then the flush.
    gpu.regs.clear_log();
    CHECK(hubs.tlb.bind(Hub::kGfx, 4, 0x1'2340'0000ull) == HubStatus::kOk);
    CHECK(gpu.regs.wrote_in_order({{gpu.at(nth(g.context0_base_lo, 2, 4)), 0x23400001}, {gpu.at(nth(g.context0_base_hi, 2, 4)), 1},
                                   {gpu.at(nth(g.inv_req0, 1, 17)), 0x00F80010}}));
    CHECK(hubs.tlb.bind(Hub::kGfx, 4, 0x1234) == HubStatus::kBadConfig);
    CHECK(gpu.regs.violations().empty());
  }
  {
    // The acknowledge never comes: the device time-out, the semaphore released, no private invalidation.
    FakeNavi4xGpu gpu;
    prepare(gpu, false);
    Hubs hubs(gpu);
    const uint64_t before = gpu.time.total_delay_us();
    CHECK(hubs.tlb.flush(Hub::kMm, 1) == HubStatus::kAckTimeout);
    CHECK(gpu.time.total_delay_us() - before >= kDeviceTimeoutUs);
    CHECK(gpu.regs.writes_to(gpu.at(nth(m.inv_sem0, 1, 17))) == std::vector<uint64_t>{0});
    CHECK(gpu.regs.writes_to(gpu.at(m.cid2)).empty());
  }
  {
    // The semaphore is never free: no request at all.
    FakeNavi4xGpu gpu;
    prepare(gpu);
    gpu.regs.define(gpu.at(nth(m.inv_sem0, 1, 17))).on_read([](uint64_t) -> uint64_t { return 0; });
    Hubs hubs(gpu);
    CHECK(hubs.tlb.flush(Hub::kMm, 1) == HubStatus::kSemaphoreTimeout);
    CHECK(gpu.regs.writes_to(gpu.at(nth(m.inv_req0, 1, 17))).empty());
  }
  {
    // A device that reads all ones.
    FakeNavi4xGpu gpu;
    prepare(gpu);
    Hubs hubs(gpu);
    hubs.tlb.set_gfx_powered(true);
    gpu.regs.set_dead(true);
    CHECK(hubs.tlb.flush(Hub::kMm, 1) == HubStatus::kDeviceLost);
    CHECK(hubs.tlb.flush(Hub::kGfx, 1) == HubStatus::kDeviceLost);
  }
  {
    // A virtual function: no semaphore and no private invalidation on MMHUB.
    FakeNavi4xGpu gpu;
    prepare(gpu);
    Hubs hubs(gpu, true);
    CHECK(hubs.tlb.flush(Hub::kMm, 2) == HubStatus::kOk);
    CHECK(gpu.regs.read_count(gpu.at(nth(m.inv_sem0, 1, 17))) == 0 && gpu.regs.writes_to(gpu.at(nth(m.inv_sem0, 1, 17))).empty());
    CHECK(gpu.regs.writes_to(gpu.at(m.cid2)).empty());
  }
}

void test_flush_threads() {
  FakeNavi4xGpu gpu;
  prepare(gpu);
  Hubs hubs(gpu);
  hubs.tlb.set_gfx_powered(true);
  // The semaphore model: reading it while it is held by somebody else would be a broken lock; count overlapping holders.
  int holders = 0, overlap = 0;
  std::mutex m;
  const HubRegisters& mr = hub_registers(Hub::kMm);
  gpu.regs.define(gpu.at(nth(mr.inv_sem0, 1, 17)))
      .on_read([&](uint64_t) -> uint64_t {
        std::lock_guard<std::mutex> g(m);
        overlap += holders != 0;
        ++holders;
        return 1;
      })
      .on_write([&](uint64_t) {
        std::lock_guard<std::mutex> g(m);
        --holders;
      });
  std::vector<std::thread> threads;
  int failures = 0;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 50; ++i) {
        if (hubs.tlb.flush_all(static_cast<uint32_t>((t + i) % 16)) != HubStatus::kOk) __atomic_fetch_add(&failures, 1, __ATOMIC_RELAXED);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures == 0 && overlap == 0 && holders == 0);
  CHECK(gpu.regs.writes_to(gpu.at(nth(mr.inv_req0, 1, 17))).size() == 200);
}

// --- 9.5, clock gating, PASID ------------------------------------------------------------------------------------------------------------------
void test_faults_and_gating() {
  // CID 5 (CPC), write, VMID 3, a permission fault, more faults.
  const uint32_t raw = 1u | (2u << 4) | (5u << 9) | (1u << 18) | (3u << 20);
  const HubFault f = decode_hub_fault(Hub::kGfx, raw);
  CHECK(f.more_faults && f.permission_faults == 2 && f.cid == 5 && f.write && f.vmid == 3 && f.client && StringView(f.client) == StringView("CPC"));
  CHECK(StringView(hub_client_name(Hub::kGfx, 9, false)) == StringView("SQC (instructions)") && hub_client_name(Hub::kGfx, 12, false) == nullptr);
  CHECK(StringView(hub_client_name(Hub::kMm, 55, false)) == StringView("VCNRD") && hub_client_name(Hub::kMm, 55, true) == nullptr);
  CHECK(StringView(hub_client_name(Hub::kMm, 15, true)) == StringView("OSSSYS") && hub_client_name(Hub::kMm, 15, false) == nullptr);
  CHECK(hub_client_name(Hub::kGfx, 511, false) == nullptr);

  FakeNavi4xGpu gpu;
  AmdNavi4xVmHub gfx(gpu.mmio, Hub::kGfx), mm(gpu.mmio, Hub::kMm);
  gpu.regs.poke(gpu.at(reg::kGcvmL2ProtectionFaultStatusLo32), raw);
  gpu.regs.poke(gpu.at(reg::kMmvmL2ProtectionFaultStatusLo32), (16u << 9));
  const HubFault g = gfx.read_and_clear_fault();
  CHECK(g.cid == 5 && gpu.regs.read_count(gpu.at(reg::kGcvmL2ProtectionFaultStatusLo32)) == 2);
  CHECK((gpu.regs.peek(gpu.at(reg::kGcvmL2ProtectionFaultCntl)) & 1) == 1);
  const HubFault mf = mm.read_and_clear_fault();
  CHECK(mf.cid == 16 && StringView(mf.client) == StringView("LSDMA") && gpu.regs.read_count(gpu.at(reg::kMmvmL2ProtectionFaultStatusLo32)) == 1);
  CHECK((gpu.regs.peek(gpu.at(reg::kMmvmL2ProtectionFaultCntl)) & 1) == 1);

  // MMHUB gating: bits 7 and 8 of both DAGB registers; nothing written when unchanged.
  gpu.regs.poke(gpu.at(reg::kDagb0CntlMisc2), 0x181);
  gpu.regs.poke(gpu.at(reg::kDagb1CntlMisc2), 0x001);
  gpu.regs.clear_log();
  set_mmhub_clock_gating(gpu.mmio, true);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kDagb0CntlMisc2), 0x001}}));
  set_mmhub_clock_gating(gpu.mmio, false);
  CHECK(gpu.regs.peek(gpu.at(reg::kDagb0CntlMisc2)) == 0x181 && gpu.regs.peek(gpu.at(reg::kDagb1CntlMisc2)) == 0x181);
  set_athub_clock_gating(gpu.mmio, true, true);
  CHECK(gpu.regs.peek(gpu.at(reg::kAthubMiscCntl)) == 0xC0);
  set_athub_clock_gating(gpu.mmio, true, false);
  CHECK(gpu.regs.peek(gpu.at(reg::kAthubMiscCntl)) == 0x40);

  CHECK(set_vmid_pasid(gpu.mmio, Hub::kGfx, 7, 0x1234) && set_vmid_pasid(gpu.mmio, Hub::kMm, 15, 0x55));
  CHECK(gpu.regs.peek(gpu.at(reg::Reg{reg::Block::kOsssys, 0, 7})) == 0x1234 && gpu.regs.peek(gpu.at(reg::Reg{reg::Block::kOsssys, 0, 0x1F})) == 0x55);
  CHECK(!set_vmid_pasid(gpu.mmio, Hub::kGfx, 16, 1));
}

// --- 9.1 / 9.2 ---------------------------------------------------------------------------------------------------------------------------------
void test_plan() {
  FakeNavi4xGpu gpu;
  prepare(gpu);
  VramLocation v;
  CHECK(read_vram_location(gpu.mmio, &v) == MemoryStatus::kOk);
  CHECK(v.fb_base == kVramStart && v.bytes == (16ull << 30) && v.fb_offset_field == 0);
  MemoryPlan p;
  CHECK(plan_memory(v, IpVersion{12, 0, 1}, 0xC0, kApertureBytes, 0x10000, &p) == MemoryStatus::kOk);
  CHECK(p.mc.vram_start == kVramStart && p.mc.vram_end == kVramStart + (16ull << 30) - 1);
  // 512 MiB above the identity AGP window [0, 4 GiB) (video memory starts far above both).
  CHECK(p.mc.gart_start == (4ull << 30) && p.mc.gart_end == (4ull << 30) + (512ull << 20) - 1);
  CHECK(p.mc.gart_bytes == (512ull << 20) && p.gart_pages() == 131072);
  CHECK(p.agp_identity() && p.mc.agp_start == 0 && p.mc.agp_end == (4ull << 30) - 1 && p.mc.agp_bytes == (4ull << 30));
  {
    // Video memory too low for both windows: the aperture stays closed and amd_core places the GART low.
    VramLocation low = v;
    low.fb_base = 4ull << 30;
    MemoryPlan q;
    CHECK(plan_memory(low, IpVersion{12, 0, 1}, 0xC0, kApertureBytes, 0x10000, &q) == MemoryStatus::kOk);
    CHECK(!q.agp_identity() && !q.mc.agp_enabled() && q.mc.gart_start == 0);
  }
  CHECK(p.gart_table_bytes == (1ull << 20) && p.gart_table_offset == kApertureBytes - (1ull << 20));
  CHECK(p.geometry.levels == 4 && p.geometry.page_table_depth == 3 && p.geometry.page_table_block_size == 0);
  CHECK(p.geometry.bank_select == 9 && p.geometry.bigk_fragment_size == 6 && p.geometry.max_pfn == (1ull << 36));
  CHECK(!p.retry_faults);
  CHECK(p.physical(0x1000) == 0x1000 && p.mc_address(0x1000) == kVramStart + 0x1000);

  // The table cannot fit: the visible part holds only the reservation.
  CHECK(plan_memory(v, IpVersion{12, 0, 1}, 0, 1ull << 20, 0x1000, &p) == MemoryStatus::kNoRoom);
  // Size not reported, and a device that reads all ones.
  gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), 0);
  CHECK(read_vram_location(gpu.mmio, &v) == MemoryStatus::kVramNotReady);
  gpu.regs.set_dead(true);
  CHECK(read_vram_location(gpu.mmio, &v) == MemoryStatus::kDeviceLost);

  CHECK(gart_entry_flags() == 0x80C0000000000077ull);
  CHECK(dcc_alignment_bytes(16).value() == 64 * 1024 && dcc_alignment_bytes(12).value() == 16 * 12 * 1024 &&
        dcc_alignment_bytes(4).value() == 4096 && !dcc_alignment_bytes(0).has_value());
}

void test_gart() {
  FakeNavi4xGpu gpu;
  prepare(gpu);
  FakeNavi4xVram vram(kApertureBytes);
  DmaArena arena;
  AmdNavi4xMemory memory(gpu.mmio, vram, arena, hdp_remap(gpu.mmio, 4096, false), false);
  CHECK(memory.init(IpVersion{12, 0, 1}, 0xC0, 0x10000) == MemoryStatus::kOk);
  AmdNavi4xGart& gart = memory.gart();
  const uint64_t table = memory.plan().gart_table_offset;
  CHECK(gart.pages() == 131072 && vram.peek64(table) == 0 && vram.peek64(table + (131071) * 8) == 0);
  // Before the hubs are enabled: entries only.
  const uint64_t pages[] = {0x1000'0000, 0x2000'3000, 0xF'FFFF'F000};
  CHECK(gart.map(10, ArrayView<const uint64_t>(pages, 3)) == MemoryStatus::kOk);
  CHECK(gart.entry(10) == (0x1000'0000 | gart_entry_flags()) && gart.entry(12) == (0xF'FFFF'F000 | gart_entry_flags()));
  CHECK(gart.gpu_address(10) == memory.plan().mc.gart_start + 10 * 4096);
  // A bad address anywhere in the list: nothing written.
  const uint64_t bad[] = {0x5000, 0x6008};
  const uint64_t writes = vram.writes();
  CHECK(gart.map(20, ArrayView<const uint64_t>(bad, 2)) == MemoryStatus::kBadRange && vram.writes() == writes);
  const uint64_t wide[] = {1ull << 48};
  CHECK(gart.map(20, ArrayView<const uint64_t>(wide, 1)) == MemoryStatus::kBadRange);
  CHECK(gart.map(131071, ArrayView<const uint64_t>(pages, 2)) == MemoryStatus::kBadRange);
  CHECK(gart.unmap(131072, 1) == MemoryStatus::kBadRange && gart.unmap(~uint64_t{0}, 2) == MemoryStatus::kBadRange);
  // Page allocation.
  const Optional<uint64_t> first = gart.allocate(16);
  CHECK(first.has_value() && gart.release(first.value()) && !gart.release(first.value()));

  // Enable: both hubs, then the VMID 0 flush (MMHUB only: the graphics core is still off).
  const HubRegisters& g = hub_registers(Hub::kGfx);
  const HubRegisters& m = hub_registers(Hub::kMm);
  CHECK(memory.enable() == MemoryStatus::kOk && memory.enabled());
  CHECK(gpu.regs.peek(gpu.at(g.context0_base_lo)) == (table | 1) && gpu.regs.peek(gpu.at(m.context0_base_lo)) == (table | 1));
  CHECK(gpu.regs.writes_to(gpu.at(nth(m.inv_req0, 1, 17))) == std::vector<uint64_t>{0x00F80001});
  CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).empty());
  // Now every change flushes VMID 0 on both hubs.
  memory.tlb().set_gfx_powered(true);
  CHECK(gart.unmap(10, 3) == MemoryStatus::kOk && gart.entry(11) == 0);
  CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).size() == 1 && gpu.regs.writes_to(gpu.at(nth(m.inv_req0, 1, 17))).size() == 2);
  // A flush that fails is reported.
  gpu.regs.poke(gpu.at(nth(m.inv_ack0, 1, 17)), 0);
  CHECK(gart.map(10, ArrayView<const uint64_t>(pages, 1)) == MemoryStatus::kFlush);
  memory.disable();
  CHECK(!memory.enabled() && gpu.regs.peek(gpu.at(g.l2_cntl3)) == 0 && gpu.regs.peek(gpu.at(m.l2_cntl3)) == 0);
  memory.release();
  CHECK(arena.live_device_allocations() == 0);
  CHECK(gpu.regs.violations().empty() && vram.violations().empty());

  // enable() failing at the VMID 0 flush leaves both hubs disabled.
  FakeNavi4xGpu gpu2;
  prepare(gpu2, false);
  FakeNavi4xVram vram2(kApertureBytes);
  AmdNavi4xMemory memory2(gpu2.mmio, vram2, arena, hdp_remap(gpu2.mmio, 4096, false), false);
  CHECK(memory2.enable() == MemoryStatus::kNotReady);
  CHECK(memory2.init(IpVersion{12, 0, 1}, 0xC0, 0) == MemoryStatus::kOk);
  CHECK(memory2.enable() == MemoryStatus::kFlush && !memory2.enabled());
  CHECK(gpu2.regs.peek(gpu2.at(m.l2_cntl3)) == 0 && gpu2.regs.peek(gpu2.at(m.context0_cntl)) == 0);
  memory2.release();

  // Memory running out at every allocation of init().
  for (uint32_t n = 0;; ++n) {
    FakeNavi4xGpu gpu3;
    prepare(gpu3);
    FakeNavi4xVram vram3(kApertureBytes);
    AmdNavi4xMemory memory3(gpu3.mmio, vram3, arena, hdp_remap(gpu3.mmio, 4096, false), false);
    arena.fail_after(n);
    const MemoryStatus status = memory3.init(IpVersion{12, 0, 1}, 0, 0);
    arena.clear_failures();
    if (status == MemoryStatus::kOk) {
      memory3.release();
      CHECK(arena.live_device_allocations() == 0);
      break;
    }
    CHECK(status == MemoryStatus::kOutOfMemory && arena.live_device_allocations() == 0);
    if (n > 8) {
      CHECK(false);
      break;
    }
  }
  // A frame-buffer BAR too small for the table.
  FakeNavi4xGpu gpu4;
  prepare(gpu4);
  FakeNavi4xVram tiny(512 * 1024);
  AmdNavi4xMemory memory4(gpu4.mmio, tiny, arena, hdp_remap(gpu4.mmio, 4096, false), false);
  CHECK(memory4.init(IpVersion{12, 0, 1}, 0, 0) == MemoryStatus::kNoRoom && arena.live_device_allocations() == 0);
}

void test_address_space() {
  FakeNavi4xGpu gpu;
  prepare(gpu);
  DmaArena arena;
  Hubs hubs(gpu);
  hubs.tlb.set_gfx_powered(true);
  {
    AmdNavi4xAddressSpace vm(arena, hubs.tlb);
    core::MappingFlags rw;
    rw.writeable = true;
    core::BufferKind vram_buffer;
    CHECK(vm.map(0x10000, 0x1000, 0x1000, rw, vram_buffer) == MemoryStatus::kNotReady);
    CHECK(vm.initialize());
    // The VA allocator leaves out the null page area and the reserved ranges at the top of the lower half.
    const Optional<uint64_t> va = vm.allocate(0x3000);
    CHECK(va.has_value() && va.value() >= 0x10000 && va.value() + 0x3000 <= core::reserved_va(48).trap_start);
    CHECK(vm.map(va.value(), 0x8'0000'0000ull, 0x3000, rw, vram_buffer) == MemoryStatus::kOk);
    CHECK(vm.translate(va.value() + 0x1234).value() == 0x8'0000'1234ull);
    uint64_t entry = 0;
    CHECK(vm.entry_for(va.value() + 0x2000, &entry));
    CHECK((entry & AmdNavi4xPageFormat::kAddressMask) == 0x8'0000'2000ull && (entry & core::pte::kIsPteGc12) != 0 &&
          (entry & (core::pte::kValid | core::pte::kReadable | core::pte::kWriteable)) == (core::pte::kValid | core::pte::kReadable | core::pte::kWriteable) &&
          (entry & core::pte::kSystem) == 0);
    // DCC and uncached buffers.
    core::BufferKind dcc;
    dcc.gfx12_dcc = true;
    dcc.uncached = true;
    CHECK(vm.map(0x100000, 0x9'0000'0000ull, 0x1000, rw, dcc) == MemoryStatus::kOk);
    CHECK(vm.entry_for(0x100000, &entry) && (entry & core::pte::kDccGc12) != 0 && ((entry >> 54) & 3) == 3);
    // The upper half folds onto bit 47; the hole is refused.
    CHECK(vm.map(0xFFFF'8000'0000'0000ull, 0x1000, 0x1000, rw, vram_buffer) == MemoryStatus::kOk);
    CHECK(vm.translate(0xFFFF'8000'0000'0000ull).value() == 0x1000);
    CHECK(vm.map(0x0000'8000'0000'0000ull, 0x1000, 0x1000, rw, vram_buffer) == MemoryStatus::kBadRange);
    CHECK(vm.map(0x0000'7FFF'FFFF'F000ull, 0x1000, 0x2000, rw, vram_buffer) == MemoryStatus::kBadRange);   // runs into the hole
    CHECK(vm.map(0x200000, 0x1000, 0x1001, rw, vram_buffer) == MemoryStatus::kBadRange);
    CHECK(vm.map(0x200000, 1ull << 48, 0x1000, rw, vram_buffer) == MemoryStatus::kBadRange);
    core::MappingFlags noalloc = rw;
    noalloc.noalloc = true;
    CHECK(vm.map(0x200000, 0x1000, 0x1000, noalloc, vram_buffer) == MemoryStatus::kBadRange);
    CHECK(vm.map(va.value(), 0x1000, 0x1000, rw, vram_buffer) == MemoryStatus::kBadRange);   // already mapped
    // Bound to VMID 3: the root goes into context 3, and every change flushes VMID 3.
    CHECK(vm.bind(Hub::kGfx, 0) == HubStatus::kBadVmid);
    CHECK(vm.bind(Hub::kGfx, 3) == HubStatus::kOk);
    const HubRegisters& g = hub_registers(Hub::kGfx);
    CHECK(gpu.regs.peek(gpu.at(nth(g.context0_base_lo, 2, 3))) == ((vm.root() & 0xFFFFFFFF) | 1));
    const uint64_t flushes = gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).size();
    CHECK(vm.unmap(va.value(), 0x3000) == MemoryStatus::kOk && !vm.translate(va.value()).has_value());
    CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).size() == flushes + 1);
    CHECK(gpu.regs.writes_to(gpu.at(nth(g.inv_req0, 1, 17))).back() == 0x00F80008);
    CHECK(vm.release(va.value()) && !vm.release(va.value()));
    vm.shutdown();
  }
  CHECK(arena.live_device_allocations() == 0);
  // Memory running out at every table allocation of a map.
  for (uint32_t n = 0;; ++n) {
    AmdNavi4xAddressSpace vm(arena, hubs.tlb);
    CHECK(vm.initialize());
    const uint64_t live = arena.live_device_allocations();
    arena.fail_after(n);
    core::MappingFlags rw;
    const MemoryStatus status = vm.map(0x40'0000'0000ull, 0x1000, 0x1000, rw, core::BufferKind{});
    arena.clear_failures();
    if (status == MemoryStatus::kOk) {
      vm.shutdown();
      break;
    }
    // The tables built before the allocation failed stay with the address space (the builder frees them at shutdown); nothing is mapped.
    CHECK(status == MemoryStatus::kOutOfMemory && arena.live_device_allocations() >= live && !vm.translate(0x40'0000'0000ull).has_value());
    vm.shutdown();
    CHECK(arena.live_device_allocations() == 0);
    if (n > 8) {
      CHECK(false);
      break;
    }
  }
  CHECK(arena.live_device_allocations() == 0);
}

}  // namespace

int main() {
  test_layouts_agree();
  test_hub_init(Hub::kGfx);
  test_hub_init(Hub::kMm);
  test_hub_refusals();
  test_hub_disable();
  test_flush();
  test_flush_threads();
  test_faults_and_gating();
  test_plan();
  test_gart();
  test_address_space();
  if (g_failed) {
    printf("AmdNavi4xMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xMemoryTest: all passed\n");
  return 0;
}
