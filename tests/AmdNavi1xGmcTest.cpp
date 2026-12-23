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

// Host test of the Navi 1x memory controller (Navi1x.md section 9) against the unit's register model: the MC location registers, the
// page-table geometry and PTE flags of 9.1/9.2 as amd_core gives them for GC 10.1, the exact register sequence of 9.3 for both hubs on
// bare metal and on a virtual function (values worked out by hand from the document), L2_CNTL3 kept from its reset default across a
// disable, the enable order, the direct TLB flush of 9.5 with the MMHUB semaphore and the GFXHUB read-back (every time-out, a dead device,
// four threads), the KIQ route against the independent CP model (new and old microcode), the SDMA route for GART flushes, the ring
// preamble and the HDP flush packet word by word, the engine map, the PASID tables and a PASID flush, and the fault path of 9.6.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#include "FakeAmdNavi1xCp.hpp"
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGmc.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;
using navi1xtest::FakeAmdNavi1xCp;
using navi1xtest::FakeAmdNavi1xDevice;
using Write = drivertest::RegisterModel::Write;
namespace g = reg::gc;
namespace m = reg::mmhub;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;
constexpr uint32_t header(uint8_t opcode, uint32_t payload) { return 0xC0000000u | (payload - 1) << 16 | uint32_t{opcode} << 8; }

// The hub answers an invalidation request on engine e by setting the VMID bits in its acknowledge register.
void model_engines(FakeAmdNavi1xDevice& d, const HubRegisters& r, bool acknowledge = true) {
  for (uint32_t e = 0; e < kInvalidationEngines; ++e) {
    const uint32_t req = r.eng0_req + 4 * e, ack = r.eng0_ack + 4 * e;
    d.bar.define(req).on_write([&d, ack, acknowledge](uint64_t v) {
      if (acknowledge) d.bar.poke(ack, v & 0xFFFF);
    });
  }
}
// The MMHUB semaphore: a read takes it (reads 1) when free, reads 0 while taken; writing 0 frees it.
struct Semaphore {
  std::atomic<bool> taken{false};
  std::atomic<int> holders{0}, max_holders{0};
};
void model_semaphore(FakeAmdNavi1xDevice& d, Semaphore& s, uint32_t engine = kKernelEngine) {
  const uint32_t sem = m::kMmvmInvalidateEng0Sem + 4 * engine;
  d.bar.define(sem)
      .on_read([&s](uint64_t) -> uint64_t {
        bool expected = false;
        if (!s.taken.compare_exchange_strong(expected, true)) return 0;
        const int now = ++s.holders;
        int seen = s.max_holders.load();
        while (now > seen && !s.max_holders.compare_exchange_weak(seen, now)) {
        }
        return 1;
      })
      .on_write([&s](uint64_t v) {
        if (v == 0 && s.taken.load()) {
          --s.holders;
          s.taken.store(false);
        }
      });
}

HubSetup bare_setup() {
  HubSetup s;
  s.fb_start = 0x8000000000ull;
  s.fb_end = 0x81FFFFFFFFull;          // 8 GiB
  s.gart_table = 0x81FF000000ull;
  s.gart_start = 0x7FE0000000ull;
  s.gart_end = 0x7FFFFFFFFFull;        // 512 MiB
  s.scratch_page = 0x1000000;
  s.dummy_page = 0x2000000;
  s.max_pfn = 1ull << 36;
  return s;
}

// 9.3 steps 1-8 on bare metal, by hand: L2_CNTL3's reset default is 0x80100007.
std::vector<Write> expected_init(const HubRegisters& r, bool vf) {
  std::vector<Write> w = {
      {r.context0_base_lo, 0xFF000001u}, {r.context0_base_hi, 0x81},       {r.context0_start_lo, 0x07FE0000u},
      {r.context0_start_hi, 0},          {r.context0_end_lo, 0x07FFFFFFu}, {r.context0_end_hi, 0},
  };
  if (!vf) {
    const std::vector<Write> aperture = {{r.agp_base, 0},           {r.agp_bot, 0xFFFFFF},          {r.agp_top, 0},
                                         {r.aperture_low, 0x200000}, {r.aperture_high, 0x207FFF},    {r.default_addr_lsb, 0x1000},
                                         {r.default_addr_msb, 0}};
    w.insert(w.end(), aperture.begin(), aperture.end());
  }
  w.push_back({r.fault_default_lo, 0x2000});
  w.push_back({r.fault_default_hi, 0});
  w.push_back({r.fault_cntl2, 0xC0000});        // ACTIVE_PAGE_MIGRATION_PTE_READ_RETRY [18], ENABLE_RETRY_FAULT_INTERRUPT [19]
  w.push_back({r.l1_tlb_cntl, 0x1859});         // ENABLE_L1_TLB, SYSTEM_ACCESS_MODE 3, ADVANCED_DRIVER_MODEL, MTYPE 3
  if (!vf) {
    w.push_back({r.l2_cntl, 0x80801});          // ENABLE_L2_CACHE, DEFAULT_PAGE_OUT_TO_SYSTEM_MEMORY, CONTEXT1_IDENTITY_ACCESS_MODE 1
    w.push_back({r.l2_cntl2, 0x3});
    w.push_back({r.l2_cntl3, 0x80130009u});     // reset default with BANK_SELECT 9, BIGK_FRAGMENT_SIZE 6
    w.push_back({r.l2_cntl4, 0});
    w.push_back({r.l2_cntl5, 0});
  }
  w.push_back({r.context0_cntl, 1});
  const std::vector<Write> identity = {{r.identity_low_lo, 0xFFFFFFFFu}, {r.identity_low_hi, 0xF}, {r.identity_high_lo, 0},
                                       {r.identity_high_hi, 0},          {r.identity_offset_lo, 0}, {r.identity_offset_hi, 0}};
  w.insert(w.end(), identity.begin(), identity.end());
  for (uint32_t n = 1; n < 16; ++n) {
    w.push_back({r.context0_cntl + 4 * n, 0x555407});   // ENABLE, DEPTH 3, the seven *_ENABLE_DEFAULT bits
    w.push_back({r.context0_start_lo + 8 * n, 0});
    w.push_back({r.context0_start_hi + 8 * n, 0});
    w.push_back({r.context0_end_lo + 8 * n, 0xFFFFFFFFu});
    w.push_back({r.context0_end_hi + 8 * n, 0xF});
  }
  for (uint32_t e = 0; e < 18; ++e) {
    w.push_back({r.eng0_range_lo + 8 * e, 0xFFFFFFFFu});
    w.push_back({r.eng0_range_hi + 8 * e, 0x1F});
  }
  return w;
}

void test_registers_and_constants() {
  const HubRegisters& gfx = hub_registers(Hub::kGfx);
  const HubRegisters& mmh = hub_registers(Hub::kMm);
  CHECK(gfx.l2_cntl == 0x0A100 && gfx.context0_cntl == 0x0A200 && gfx.eng0_req == 0x0A28C && gfx.ih_vmid_lut == 0x04280);
  CHECK(mmh.l2_cntl == 0x69A00 && mmh.context0_cntl == 0x69B00 && mmh.eng0_sem == 0x69B44 && mmh.ih_vmid_lut == 0x042C0);
  CHECK(gfx.l1_tlb_cntl == 0x0A61C && mmh.l1_tlb_cntl == 0x6A1CC);
  CHECK(invalidate_request(3, 0) == 0x00F80008u && invalidate_request(0, 2) == 0x00FA0001u);
  // 9.1/9.2 as amd_core gives them for GC 10.1.
  ac::PageTableGeometry geometry;
  CHECK(page_geometry(&geometry));
  CHECK(geometry.levels == 4 && geometry.block_size == 9 && geometry.page_table_depth == 3 && geometry.page_table_block_size == 0);
  CHECK(geometry.va_bits == 48 && !geometry.translate_further && geometry.max_pfn == (1ull << 36));
  CHECK(geometry.bank_select == kL2Cntl3BankSelect && geometry.bigk_fragment_size == kL2Cntl3BigkFragment);
  ac::AddressingProfile profile;
  CHECK(addressing(&profile) && profile.pte_address_mask == 0x0000FFFFFFFFF000ull && profile.mc_bits == 48 && profile.va_bits == 48);
  uint64_t flags = 0;
  CHECK(gart_pte_flags(false, false, &flags) && flags == 0x0003000000000071ull);   // MTYPE UC [50:48] 3, EXECUTABLE, READABLE, WRITEABLE, VALID
  CHECK(gart_pte_flags(true, true, &flags) && flags == 0x0003000000000077ull);
  const Optional<uint64_t> prt = ac::prt_entry(ac::GmcGeneration::kGc10);
  CHECK(prt.has_value() && prt.value() == kPrtEntry && (kPrtEntry & 1) == 0);
}

void test_mc_location() {
  FakeAmdNavi1xDevice d;
  McLocation location;
  d.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0xFFFFFFFFu);
  CHECK(read_mc_location(d.gc, &location) == McStatus::kNotReady);
  d.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 8192);
  d.bar.poke(g::kGcmcVmFbLocationBase, 0xFF008000u);   // FB_BASE [23:0]
  d.bar.poke(g::kGcmcVmFbOffset, 0x12);
  CHECK(read_mc_location(d.gc, &location) == McStatus::kOk);
  CHECK(location.fb_base == 0x8000000000ull && location.fb_offset == 0x12000000ull && location.vram_bytes == (8ull << 30));
  ac::McLayout layout;
  CHECK(place_mc(location, false, kDefaultGartBytes, &layout) == ac::McLayoutError::kNone);
  CHECK(layout.vram_start == 0x8000000000ull && layout.vram_end == 0x81FFFFFFFFull);
  CHECK(layout.gart_end - layout.gart_start + 1 == kDefaultGartBytes);
  CHECK(layout.gart_end < layout.vram_start || layout.gart_start > layout.vram_end);
  d.bar.set_dead(true);
  CHECK(read_mc_location(d.gc, &location) == McStatus::kNotReady);   // CONFIG_MEMSIZE reads all-ones
  d.bar.set_dead(false);
  d.bar.poke(reg::nbio::kRccDev0Epf0RccConfigMemsize, 0);
  CHECK(read_mc_location(d.gc, &location) == McStatus::kNotReady);
}

void test_hub_init(Hub hub, bool vf) {
  FakeAmdNavi1xDevice d;
  const HubRegisters& r = hub_registers(hub);
  d.bar.poke(r.l2_cntl3, 0x80100007u);
  AmdNavi1xHub h(d.gc, hub);
  HubSetup s = bare_setup();
  s.virtual_function = vf;
  const uint64_t from = d.bar.writes().size();
  CHECK(h.init(s) == GmcStatus::kOk);
  CHECK(d.bar.wrote_exactly(expected_init(r, vf), from));
  if (vf) CHECK(d.bar.writes_to(r.l2_cntl).empty() && d.bar.writes_to(r.agp_base).empty() && d.bar.writes_to(r.default_addr_lsb).empty());
  CHECK(d.bar.violations().empty());
}

void test_hub_options_and_refusals() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xHub h(d.gc, Hub::kGfx);
  const HubRegisters& r = h.registers();
  HubSetup s = bare_setup();
  s.retry_faults = true;
  s.translate_further = true;
  CHECK(h.init(s) == GmcStatus::kOk);
  CHECK(d.bar.peek(r.context0_cntl + 4 * 7) == (0x555407u | 1u << 7));   // RETRY_PERMISSION_OR_INVALID_PAGE_FAULT
  CHECK(d.bar.peek(r.l2_cntl3) == (12u | 9u << 15));                     // translate-further pair, reset default 0
  // An AGP window that is below the frame buffer moves the system aperture's low end.
  s.agp_start = 0x100000000ull;
  s.agp_end = 0x1FFFFFFFFull;
  CHECK(h.init(s) == GmcStatus::kOk);
  CHECK(d.bar.peek(r.agp_bot) == 0x100 && d.bar.peek(r.agp_top) == 0x1FF && d.bar.peek(r.aperture_low) == (0x100000000ull >> 18));
  // Bad setups write nothing.
  const HubSetup bad[] = {
      [] { HubSetup b = bare_setup(); b.gart_table |= 0x800; return b; }(),
      [] { HubSetup b = bare_setup(); b.gart_start += 0x10; return b; }(),
      [] { HubSetup b = bare_setup(); b.gart_end = b.gart_start - 1; return b; }(),
      [] { HubSetup b = bare_setup(); b.fb_end = b.fb_start - 1; return b; }(),
      [] { HubSetup b = bare_setup(); b.max_pfn = 0; return b; }(),
      [] { HubSetup b = bare_setup(); b.max_pfn = (1ull << 36) + 1; return b; }(),
      [] { HubSetup b = bare_setup(); b.dummy_page = 0x123; return b; }(),
      [] { HubSetup b = bare_setup(); b.scratch_page = 0x10; return b; }(),
  };
  for (const HubSetup& b : bad) {
    const uint64_t before = d.bar.writes().size();
    CHECK(h.init(b) == GmcStatus::kBadArgument);
    CHECK(d.bar.writes().size() == before);
  }
}

void test_disable_and_l2_default() {
  for (const bool vf : {false, true}) {
    FakeAmdNavi1xDevice d;
    AmdNavi1xHub h(d.gc, Hub::kMm);
    const HubRegisters& r = h.registers();
    d.bar.poke(r.l2_cntl3, 0x80100007u);
    CHECK(h.init(bare_setup()) == GmcStatus::kOk);
    const uint64_t from = d.bar.writes().size();
    h.disable(vf);
    std::vector<Write> want;
    for (uint32_t n = 0; n < 16; ++n) want.push_back({r.context0_cntl + 4 * n, 0});
    want.push_back({r.l1_tlb_cntl, 0x1818});   // ENABLE_L1_TLB and ENABLE_ADVANCED_DRIVER_MODEL cleared, the rest kept
    if (!vf) {
      want.push_back({r.l2_cntl, 0x80800});
      want.push_back({r.l2_cntl3, 0});
    }
    CHECK(d.bar.wrote_exactly(want, from));
    // A second init starts L2_CNTL3 from the default seen the first time, not from the 0 the disable left.
    CHECK(h.init(bare_setup()) == GmcStatus::kOk);
    CHECK(d.bar.peek(r.l2_cntl3) == 0x80130009u);
  }
}

void test_fault_bits() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xHub h(d.gc, Hub::kGfx);
  const HubRegisters& r = h.registers();
  d.bar.poke(r.fault_cntl, 0x3);
  h.set_fault_defaults(true);
  CHECK(d.bar.peek(r.fault_cntl) == (0x1FFCu | 0x3));
  h.set_fault_defaults(false);
  CHECK(d.bar.peek(r.fault_cntl) == (0xC0000000u | 0x3));   // CRASH_ON_NO_RETRY_FAULT, CRASH_ON_RETRY_FAULT
  d.bar.poke(r.context0_cntl + 4 * 5, 0x555407);
  h.set_fault_interrupts(true);
  for (uint32_t n = 0; n < 16; ++n) CHECK((d.bar.peek(r.context0_cntl + 4 * n) & 0x2AAA00u) == 0x2AAA00u);
  CHECK(d.bar.peek(r.context0_cntl + 4 * 5) == (0x555407u | 0x2AAA00u));
  h.set_fault_interrupts(false);
  CHECK(d.bar.peek(r.context0_cntl + 4 * 5) == 0x555407u && d.bar.peek(r.context0_cntl) == 0);
}

void test_enable_order() {
  FakeAmdNavi1xDevice d;
  model_engines(d, hub_registers(Hub::kGfx));
  model_engines(d, hub_registers(Hub::kMm));
  Semaphore sem;
  model_semaphore(d, sem);
  AmdNavi1xGmc gmc(d.gc);
  GmcSetup setup;
  setup.gfx = bare_setup();
  setup.mm = bare_setup();
  CHECK(gmc.enable(setup) == GmcStatus::kOk && gmc.enabled());
  const HubRegisters& gr = hub_registers(Hub::kGfx);
  const HubRegisters& mr = hub_registers(Hub::kMm);
  CHECK(d.bar.wrote_in_order({{gr.eng0_range_hi + 8 * 17, 0x1F},
                              {mr.context0_base_lo, 0xFF000001u},
                              {mr.eng0_range_hi + 8 * 17, 0x1F},
                              {reg::hdp::kHdpMiscCntl, 1},          // HDP init
                              {kHdpFlushHole, 0},                   // HDP flush
                              {gr.fault_cntl, 0x1FFC},
                              {mr.fault_cntl, 0x1FFC},
                              {gr.eng0_req + 4 * 17, 0x00F80001u},  // VMID 0 on the GFXHUB, then the MMHUB
                              {mr.eng0_req + 4 * 17, 0x00F80001u},
                              {mr.eng0_sem + 4 * 17, 0}}));
  CHECK(!sem.taken.load());
  gmc.disable();
  CHECK(!gmc.enabled() && d.bar.peek(gr.context0_cntl) == 0 && d.bar.peek(mr.l2_cntl3) == 0);
  // A failing MMHUB setup leaves the GFXHUB disabled again.
  FakeAmdNavi1xDevice d2;
  AmdNavi1xGmc gmc2(d2.gc);
  setup.mm.max_pfn = 0;
  CHECK(gmc2.enable(setup) == GmcStatus::kBadArgument && !gmc2.enabled());
  CHECK(d2.bar.peek(gr.context0_cntl + 4) == 0 && d2.bar.peek(gr.l2_cntl3) == 0);
  // A flush that never completes during enable disables both hubs.
  FakeAmdNavi1xDevice d3;
  model_engines(d3, gr, false);
  AmdNavi1xGmc gmc3(d3.gc);
  setup.mm = bare_setup();
  CHECK(gmc3.enable(setup) == GmcStatus::kAckTimeout && !gmc3.enabled());
  CHECK(d3.bar.peek(gr.context0_cntl + 4) == 0 && d3.bar.peek(mr.context0_cntl + 4) == 0);
  // A virtual function flushes the HDP through HDP_MEM_COHERENCY_FLUSH_CNTL (no remap on a VF) and keeps the host's L2.
  FakeAmdNavi1xDevice d4;
  model_engines(d4, gr);
  model_engines(d4, mr);
  Semaphore sem4;
  model_semaphore(d4, sem4);
  AmdNavi1xGmc gmc4(d4.gc);
  setup.gfx.virtual_function = setup.mm.virtual_function = true;
  CHECK(gmc4.enable(setup) == GmcStatus::kOk);
  CHECK(d4.bar.writes_to(reg::nbio::kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl).size() == 1 && d4.bar.writes_to(kHdpFlushHole).empty());
  gmc4.disable();
  CHECK(d4.bar.writes_to(gr.l2_cntl3).empty());
}

void test_hdp() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xGmc gmc(d.gc);
  const uint64_t from = d.bar.writes().size();
  gmc.hdp_flush();
  gmc.hdp_invalidate();
  CHECK(d.bar.wrote_exactly({{kHdpFlushHole, 0}, {reg::hdp::kHdpReadCacheInvalidate, 1}}, from));
  bool read_back = false;
  for (const auto& a : d.bar.accesses()) read_back |= !a.write && a.offset == reg::hdp::kHdpReadCacheInvalidate;
  CHECK(read_back);
}

void test_flush_direct() {
  // GFXHUB: request, the read-back, the acknowledge; no semaphore.
  {
    FakeAmdNavi1xDevice d;
    const HubRegisters& r = hub_registers(Hub::kGfx);
    model_engines(d, r);
    AmdNavi1xHub h(d.gc, Hub::kGfx);
    d.bar.clear_log();
    CHECK(h.flush_direct(5) == GmcStatus::kOk);
    const std::vector<drivertest::RegisterModel::Access> a = d.bar.accesses();
    CHECK(a.size() >= 3 && a[0].write && a[0].offset == r.eng0_req + 68 && a[0].value == 0x00F80020u);
    CHECK(!a[1].write && a[1].offset == r.eng0_req + 68);   // the GC 10.1 read-back
    CHECK(!a[2].write && a[2].offset == r.eng0_ack + 68);
    for (const auto& x : a) CHECK(x.offset != r.eng0_sem + 68);
    CHECK(h.flush_direct(16) == GmcStatus::kBadArgument && h.flush_direct(1, 8) == GmcStatus::kBadArgument);
  }
  // GFXHUB acknowledge never comes: 100 ms of 1 us polls.
  {
    FakeAmdNavi1xDevice d;
    AmdNavi1xHub h(d.gc, Hub::kGfx);
    CHECK(h.flush_direct(2) == GmcStatus::kAckTimeout);
    CHECK(d.time.total_delay_us() >= kFlushTimeoutUs);
  }
  // MMHUB: semaphore, request, acknowledge, release.
  {
    FakeAmdNavi1xDevice d;
    const HubRegisters& r = hub_registers(Hub::kMm);
    model_engines(d, r);
    Semaphore sem;
    model_semaphore(d, sem);
    AmdNavi1xHub h(d.gc, Hub::kMm);
    const uint64_t from = d.bar.writes().size();
    CHECK(h.flush_direct(9, 1) == GmcStatus::kOk);
    CHECK(d.bar.wrote_exactly({{r.eng0_req + 68, 0x00F90200u}, {r.eng0_sem + 68, 0}}, from));
    CHECK(!sem.taken.load());
  }
  // MMHUB semaphore never free: nothing requested.
  {
    FakeAmdNavi1xDevice d;
    const HubRegisters& r = hub_registers(Hub::kMm);
    AmdNavi1xHub h(d.gc, Hub::kMm);
    CHECK(h.flush_direct(1) == GmcStatus::kSemaphoreTimeout);
    CHECK(d.bar.writes_to(r.eng0_req + 68).empty() && d.time.total_delay_us() >= kFlushTimeoutUs);
  }
  // MMHUB acknowledge never comes: the semaphore is released all the same.
  {
    FakeAmdNavi1xDevice d;
    const HubRegisters& r = hub_registers(Hub::kMm);
    model_engines(d, r, false);
    Semaphore sem;
    model_semaphore(d, sem);
    AmdNavi1xHub h(d.gc, Hub::kMm);
    CHECK(h.flush_direct(1) == GmcStatus::kAckTimeout);
    CHECK(d.bar.writes_to(r.eng0_sem + 68) == std::vector<uint64_t>({0}) && !sem.taken.load());
  }
  // A dead device reads all-ones: that is neither an acquired semaphore nor an acknowledge.
  for (const Hub hub : {Hub::kGfx, Hub::kMm}) {
    FakeAmdNavi1xDevice d;
    AmdNavi1xHub h(d.gc, hub);
    d.bar.set_dead(true);
    CHECK(h.flush_direct(3) == GmcStatus::kDeviceLost);
  }
}

void test_flush_threads() {
  FakeAmdNavi1xDevice d;
  const HubRegisters& r = hub_registers(Hub::kMm);
  model_engines(d, r);
  Semaphore sem;
  model_semaphore(d, sem);
  AmdNavi1xHub h(d.gc, Hub::kMm);
  std::atomic<int> failures{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; ++i) {
        if (h.flush_direct(static_cast<uint32_t>(1 + (t + i) % 15)) != GmcStatus::kOk) ++failures;
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(failures.load() == 0 && sem.max_holders.load() == 1 && !sem.taken.load());
  CHECK(d.bar.writes_to(r.eng0_req + 68).size() == 800);
}

// The KIQ rig of AmdNavi1xKiqTest: a KIQ ring in host memory consumed by the CP model through the doorbell.
constexpr uint64_t kWbGpu = 0x0000004580000000ull;
constexpr uint64_t kRingGpu = 0x90000000ull;
constexpr uint32_t kRingWords = 1024;
constexpr CpFirmware kNew{0x46, 27, 0x68, 27, 0x5B, 27};
constexpr CpFirmware kOld{0x45, 27, 0x68, 27, 0x5B, 27};

struct KiqRig {
  KiqRig()
      : wb_memory(ac::AmdCoreWriteback::kWords, 0),
        wb(ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu),
        doorbells("doorbells", 0x1000),
        ring_memory(kRingWords, 0),
        ring(config(), ArrayView<uint32_t>(ring_memory.data(), ring_memory.size()), kRingGpu, wb, d.mmio, &doorbells),
        cp(ring_memory.data(), kRingWords, d.bar, [this](uint64_t address) -> uint32_t* {
          if (address < kWbGpu || address >= kWbGpu + 4ull * wb_memory.size() || (address & 3) != 0) return nullptr;
          return &wb_memory[(address - kWbGpu) / 4];
        }) {
    ok = ring.init() == ac::RingError::kNone;
    fences = std::make_unique<ac::AmdCoreFences>(wb, ring.fence_slot(), ac::ring_defaults(ac::RingType::kKiq).hw_submissions, d.time);
    cp.set_read_pointer_slot(&wb_memory[ring.rptr_slot()]);
    doorbells.define(0).on_write([this](uint64_t value) { cp.doorbell(value); });
  }
  static ac::RingConfig config() {
    ac::RingConfig c;
    c.type = ac::RingType::kKiq;
    c.use_doorbell = true;
    c.doorbell_slot = 0;
    return c;
  }
  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> wb_memory;
  ac::AmdCoreWriteback wb;
  drivertest::RegisterModel doorbells;
  std::vector<uint32_t> ring_memory;
  ac::AmdCoreRing ring;
  std::unique_ptr<ac::AmdCoreFences> fences;
  FakeAmdNavi1xCp cp;
  bool ok = false;
};

void test_flush_through_kiq() {
  const HubRegisters& gr = hub_registers(Hub::kGfx);
  const HubRegisters& mr = hub_registers(Hub::kMm);
  const uint32_t req = (gr.eng0_req + 68) / 4, ack = (gr.eng0_ack + 68) / 4;
  // New microcode: one combined WAIT_REG_MEM (OPERATION 1) on the KIQ (ENGINE ME), no MMIO request, no semaphore.
  {
    KiqRig r;
    CHECK(r.ok);
    model_engines(r.d, gr);
    model_engines(r.d, mr);
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    AmdNavi1xGmc gmc(r.d.gc);
    gmc.set_kiq(&kiq, &r.ring);
    CHECK(gmc.flush_tlb(Hub::kGfx, 4) == GmcStatus::kOk);
    CHECK(r.cp.packets.at(0).words == Words({header(0x3C, 6), 0x43u, req, ack, 0x00F80010u, 0x10, 0x20}));
    CHECK(gmc.flush_tlb(Hub::kMm, 2) == GmcStatus::kOk);
    CHECK(r.cp.of(FakeAmdNavi1xCp::kWaitRegMem).back().words ==
          Words({header(0x3C, 6), 0x43u, (mr.eng0_req + 68) / 4, (mr.eng0_ack + 68) / 4, 0x00F80004u, 0x4, 0x20}));
    bool read_sem = false;
    for (const auto& a : r.d.bar.accesses()) read_sem |= a.offset == mr.eng0_sem + 68;
    CHECK(!read_sem);
    // A ring that is not ready: the direct path (with its read-back) instead.
    r.ring.set_ready(false);
    r.d.bar.clear_log();
    CHECK(gmc.flush_tlb(Hub::kGfx, 4) == GmcStatus::kOk);
    CHECK(r.d.bar.writes_to(gr.eng0_req + 68) == std::vector<uint64_t>({0x00F80010u}));
    CHECK(r.cp.bad_packets == 0 && r.cp.bad_memory == 0);
  }
  // Old microcode: the request written, then a WAIT_REG_MEM on the acknowledge with the masked reference.
  {
    KiqRig r;
    model_engines(r.d, gr);
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kOld);
    AmdNavi1xGmc gmc(r.d.gc);
    gmc.set_kiq(&kiq, &r.ring);
    CHECK(gmc.flush_tlb(Hub::kGfx, 7) == GmcStatus::kOk);
    CHECK(r.cp.packets.at(0).words == Words({header(0x37, 4), 1u << 16, req, 0, 0x00F80080u}));
    CHECK(r.cp.packets.at(1).words == Words({header(0x3C, 6), 0x3u, ack, 0, 0x80, 0x80, 0x20}));
  }
  // The hub never acknowledges: the KIQ stalls and its fence times out.
  {
    KiqRig r;
    model_engines(r.d, gr, false);
    AmdNavi1xKiq kiq(r.ring, *r.fences, r.d.time, kNew);
    AmdNavi1xGmc gmc(r.d.gc);
    gmc.set_kiq(&kiq, &r.ring);
    CHECK(gmc.flush_tlb(Hub::kGfx, 1, 0, false) == GmcStatus::kKiqFailed);
  }
}

struct FakeSdmaFlush final : IAmdNavi1xGartFlush {
  bool gart_flush_ready() const override { return ready; }
  bool flush_gart() override {
    ++calls;
    return succeed;
  }
  int calls = 0;
  bool succeed = true;
  bool ready = true;
};

void test_sdma_route() {
  FakeAmdNavi1xDevice d;
  model_engines(d, hub_registers(Hub::kGfx));
  model_engines(d, hub_registers(Hub::kMm));
  Semaphore sem;
  model_semaphore(d, sem);
  AmdNavi1xGmc gmc(d.gc);
  FakeSdmaFlush sdma;
  gmc.set_gart_flush(&sdma);
  const uint32_t gfx_req = hub_registers(Hub::kGfx).eng0_req + 68;
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kOk && sdma.calls == 1 && d.bar.writes_to(gfx_req).empty());
  CHECK(gmc.flush_tlb(Hub::kGfx, 3) == GmcStatus::kOk && sdma.calls == 1 && d.bar.writes_to(gfx_req).size() == 1);
  CHECK(gmc.flush_tlb(Hub::kMm, 0) == GmcStatus::kOk && sdma.calls == 1);   // only the GFXHUB has the hazard
  sdma.succeed = false;
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kSdmaFailed);
  // An SDMA ring that does not run (not yet started, or stopped by a failed test or reset): the direct path of 9.5.
  sdma.ready = false;
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kOk && sdma.calls == 2 && d.bar.writes_to(gfx_req).size() == 2);
  gmc.set_gart_flush(nullptr);
  CHECK(gmc.flush_tlb(Hub::kGfx, 0) == GmcStatus::kOk && d.bar.writes_to(gfx_req).size() == 3);
  CHECK(gmc.flush_tlb(Hub::kGfx, 16) == GmcStatus::kBadArgument);
}

uint32_t pm4_words(const std::vector<uint32_t>& ring, uint32_t count, Words* out) {
  out->assign(ring.begin(), ring.begin() + count);
  return count;
}

void test_ring_packets() {
  std::vector<uint32_t> ring(256, 0);
  const HubRegisters& gr = hub_registers(Hub::kGfx);
  const HubRegisters& mr = hub_registers(Hub::kMm);
  // Graphics ring, GFXHUB, new microcode, engine 2, VMID 3.
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
    emit_vm_flush(w, RingKind::kGfx, Hub::kGfx, kNew, 2, 3, 0x0000004012345001ull);
    CHECK(w.ok() && w.position() == vm_flush_words(RingKind::kGfx, Hub::kGfx, kNew));
    Words got;
    pm4_words(ring, w.position(), &got);
    const uint32_t base = (gr.context0_base_lo + 24) / 4;
    CHECK(got == Words({header(0x37, 4), 0x40100000u, base, 0, 0x12345001u,           // ENGINE_SEL PFP, WR_CONFIRM
                        header(0x37, 4), 0x40100000u, base + 1, 0, 0x40,
                        header(0x3C, 6), 0x143u, (gr.eng0_req + 8) / 4, (gr.eng0_ack + 8) / 4, 0x00F80008u, 0x8, 0x20,
                        header(0x42, 1), 0}));                                          // PFP_SYNC_ME
  }
  // Compute ring, MMHUB, old microcode, engine 16, VMID 1: semaphore wait, base, write, wait, release.
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
    emit_vm_flush(w, RingKind::kCompute, Hub::kMm, kOld, 16, 1, 0x1000001ull);
    CHECK(w.ok() && w.position() == vm_flush_words(RingKind::kCompute, Hub::kMm, kOld));
    Words got;
    pm4_words(ring, w.position(), &got);
    const uint32_t sem = (mr.eng0_sem + 64) / 4, base = (mr.context0_base_lo + 8) / 4;
    CHECK(got == Words({header(0x3C, 6), 0x3u, sem, 0, 1, 1, 0x20,
                        header(0x37, 4), 0x00100000u, base, 0, 0x01000001u,
                        header(0x37, 4), 0x00100000u, base + 1, 0, 0,
                        header(0x37, 4), 0x00100000u, (mr.eng0_req + 64) / 4, 0, 0x00F80002u,
                        header(0x3C, 6), 0x3u, (mr.eng0_ack + 64) / 4, 0, 0x2, 0x2, 0x20,
                        header(0x37, 4), 0x00100000u, sem, 0, 0}));
  }
  // Refusals: the kernel's engine 17, VMID 16, a bad flush type.
  for (const auto& bad : {std::make_pair(17u, 1u), std::make_pair(0u, 16u)}) {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
    emit_vm_flush(w, RingKind::kGfx, Hub::kGfx, kNew, bad.first, bad.second, 1);
    CHECK(!w.ok());
  }
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
    emit_vm_flush(w, RingKind::kGfx, Hub::kGfx, kNew, 0, 1, 1, 8);
    CHECK(!w.ok());
  }
  // A writer one word short is refused.
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, vm_flush_words(RingKind::kGfx, Hub::kGfx, kNew) - 1,
                           ac::CpGeneration::kGfx10);
    emit_vm_flush(w, RingKind::kGfx, Hub::kGfx, kNew, 0, 1, 1);
    CHECK(!w.ok());
  }
  // HDP flush: graphics pipe 0 (CP0, PFP), compute pipe 1 (CP3, ME), KIQ (CP9).
  const uint32_t hdp_req = reg::nbio::kBifBxPfGpuHdpFlushReq / 4, hdp_done = reg::nbio::kBifBxPfGpuHdpFlushDone / 4;
  CHECK(hdp_req == 0xE26 && hdp_done == 0xE27);
  const struct {
    RingKind kind;
    uint32_t pipe, bit, control;
  } hdp[] = {{RingKind::kGfx, 0, 1, 0x143}, {RingKind::kGfx, 1, 2, 0x143}, {RingKind::kCompute, 1, 8, 0x43},
             {RingKind::kCompute, 3, 0x20, 0x43}, {RingKind::kKiq, 0, 0x200, 0x43}};
  for (const auto& c : hdp) {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
    emit_hdp_flush(w, c.kind, c.pipe);
    Words got;
    pm4_words(ring, w.position(), &got);
    CHECK(w.ok() && got == Words({header(0x3C, 6), c.control, hdp_req, hdp_done, c.bit, c.bit, 0x20}));
  }
  CHECK(hdp_flush_ring_bit(RingKind::kGfx, 2) == 0 && hdp_flush_ring_bit(RingKind::kCompute, 4) == 0);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(ring.data(), ring.size()), 0, 256, ac::CpGeneration::kGfx10);
  emit_hdp_flush(w, RingKind::kCompute, 4);
  CHECK(!w.ok());
}

void test_engine_map() {
  AmdNavi1xEngineMap map;
  uint32_t engine = 99;
  for (uint32_t i = 0; i < kRingEngines; ++i) CHECK(map.take(Hub::kGfx, &engine) && engine == i);
  CHECK(!map.take(Hub::kGfx, &engine) && map.used(Hub::kGfx) == 17);
  CHECK(map.take(Hub::kMm, &engine) && engine == 0 && map.used(Hub::kMm) == 1);
  map.give_back(Hub::kGfx, 5);
  CHECK(map.take(Hub::kGfx, &engine) && engine == 5);
  map.give_back(Hub::kGfx, 17);   // not a ring engine: ignored
  CHECK(map.used(Hub::kGfx) == 17);
}

void test_pasid() {
  FakeAmdNavi1xDevice d;
  model_engines(d, hub_registers(Hub::kGfx));
  model_engines(d, hub_registers(Hub::kMm));
  Semaphore sem;
  model_semaphore(d, sem);
  AmdNavi1xGmc gmc(d.gc);
  CHECK(gmc.map_pasid(3, 0x8001));
  CHECK(gmc.map_pasid(9, 0x8001));
  CHECK(gmc.map_pasid(4, 0x8002));
  CHECK(d.bar.peek(0x04280 + 12) == 0x8001 && d.bar.peek(0x042C0 + 12) == 0x8001);
  CHECK(d.bar.peek(0x03030 + 12) == (0x80000000u | 0x8001) && d.bar.peek(0x03030 + 16) == (0x80000000u | 0x8002));
  CHECK(!gmc.map_pasid(0, 1) && !gmc.map_pasid(16, 1));
  const uint32_t gfx_req = hub_registers(Hub::kGfx).eng0_req + 68, mm_req = hub_registers(Hub::kMm).eng0_req + 68;
  CHECK(gmc.flush_pasid(0x8001, false) == GmcStatus::kOk);
  CHECK(d.bar.writes_to(gfx_req) == std::vector<uint64_t>({0x00F80008u, 0x00F80200u}) && d.bar.writes_to(mm_req).empty());
  CHECK(gmc.flush_pasid(0x8002, true) == GmcStatus::kOk);
  CHECK(d.bar.writes_to(gfx_req).back() == 0x00F80010u && d.bar.writes_to(mm_req) == std::vector<uint64_t>({0x00F80010u}));
  // An entry that is cleared (or not valid) does not match.
  CHECK(gmc.map_pasid(4, 0));
  CHECK(d.bar.peek(0x03030 + 16) == 0);
  d.bar.poke(0x03030 + 20, 0x8002);   // the PASID without VALID
  const uint64_t before = d.bar.writes_to(gfx_req).size();
  CHECK(gmc.flush_pasid(0x8002, true) == GmcStatus::kOk && d.bar.writes_to(gfx_req).size() == before);
  CHECK(gmc.flush_pasid(0, true) == GmcStatus::kBadArgument);
  d.bar.set_dead(true);
  CHECK(gmc.flush_pasid(0x8001, false) == GmcStatus::kDeviceLost);
}

void test_faults() {
  FakeAmdNavi1xDevice d;
  AmdNavi1xGmc gmc(d.gc);
  const HubRegisters& gr = hub_registers(Hub::kGfx);
  const HubRegisters& mr = hub_registers(Hub::kMm);
  // UTCL2 (GFXHUB): the first status read is stale, the second is used.
  const uint32_t status = 1u | 2u << 1 | 0x5u << 4 | 1u << 8 | 0x1ABu << 9 | 1u << 18 | 1u << 19 | 0x7u << 20;
  d.bar.define(gr.fault_status).script({0xDEAD0000u, status});
  d.bar.poke(gr.fault_cntl, 0x1FFC);
  ac::IvEntry iv;
  iv.client = 0x1B;
  iv.vmid = 7;
  iv.pasid = 0x8001;
  iv.data[0] = 0x00012345u;
  iv.data[1] = 0xC3;   // retry, read, address bits 47:44 = 3
  VmFault fault;
  CHECK(gmc.handle_fault(iv, &fault));
  CHECK(fault.hub == Hub::kGfx && fault.address == (0x12345000ull | 3ull << 44) && fault.retry && fault.read && !fault.write_access &&
        !fault.execute && fault.vmid == 7 && fault.pasid == 0x8001);
  CHECK(fault.status == status && fault.more_faults && fault.walker_error == 2 && fault.permission_faults == 5 && fault.mapping_error &&
        fault.cid == 0x1AB && fault.rw && fault.atomic && fault.status_vmid == 7);
  CHECK(d.bar.writes_to(gr.fault_cntl) == std::vector<uint64_t>({0x1FFDu}));   // acknowledged: bit 0 set, the rest kept
  // VMC (MMHUB): one read.
  d.bar.poke(mr.fault_status, 0x00300000u);
  iv.client = 0x12;
  iv.data[1] = 0x30;   // write, execute
  CHECK(gmc.handle_fault(iv, &fault));
  CHECK(fault.hub == Hub::kMm && fault.write_access && fault.execute && !fault.retry && !fault.read && fault.status_vmid == 3);
  int reads = 0;
  for (const auto& a : d.bar.accesses()) reads += !a.write && a.offset == mr.fault_status;
  CHECK(reads == 1 && d.bar.writes_to(mr.fault_cntl) == std::vector<uint64_t>({1}));
  // Another client is not a fault.
  iv.client = 0x14;
  CHECK(!gmc.handle_fault(iv, &fault));
}

}  // namespace

int main() {
  test_registers_and_constants();
  test_mc_location();
  for (const Hub hub : {Hub::kGfx, Hub::kMm}) {
    test_hub_init(hub, false);
    test_hub_init(hub, true);
  }
  test_hub_options_and_refusals();
  test_disable_and_l2_default();
  test_fault_bits();
  test_enable_order();
  test_hdp();
  test_flush_direct();
  test_flush_threads();
  test_flush_through_kiq();
  test_sdma_route();
  test_ring_packets();
  test_engine_map();
  test_pasid();
  test_faults();
  if (g_failed == 0) printf("AmdNavi1xGmcTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
