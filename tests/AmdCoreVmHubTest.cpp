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

// Host test of the amdgpu core's VM hub code (AmdgpuCore.md 9.6 to 9.9) and of the generated register tables it runs on: the hub layouts
// against offsets and fields read by hand from AmdgpuCore.Registers.md, the init sequence on GFXHUB 3.0 as exact register values, the
// VF/MMHUB variant, disable, the CPU flush with its semaphore (acquired, timed out, ACK timed out, dead device, extra heavyweight, private
// invalidation), the per-VMID base, the fault status, the semaphore and errata rules, and the engine assignment.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmHub.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

constexpr uint32_t kBase = 0x1260;   // the GC segment 0 base used by the tests (any value works)
constexpr uint64_t at(uint32_t offset) { return 4ull * (kBase + offset); }
constexpr uint32_t kBases[] = {kBase, 0xA000, 0x1C000};

void test_tables() {
  CHECK(reg::kRegisterCount > 800 && reg::kFieldCount > 4000);
  // Hand-picked from AmdgpuCore.Registers.md.
  CHECK(reg::osssys_6::kIhRbCntl.offset == 0x0080 && reg::osssys_6::kIhRbCntl_RbSize.shift == 1 && reg::osssys_6::kIhRbCntl_RbSize.bits == 5);
  CHECK(reg::nbio_7_4::kBifIhDoorbellRange.segment == 2 && reg::nbio_7_4::kBifIhDoorbellRange.offset == 0x01D2);
  CHECK(reg::client_soc21::kUtcl2 == 0x1B && reg::client_soc15::kVmc == 0x12 && reg::client_soc15::kUtcl2 == 0x1B);
  CHECK(reg::client_soc21::kGrbmCp == 0x14);

  const reg::HubLayout& g3 = reg::kGfxhub3_0;
  CHECK(g3.l2_cntl.offset == 0x15BC && g3.l2_cntl3.offset == 0x15BE && g3.fault_cntl.offset == 0x15C4 && g3.fault_status.offset == 0x15C8);
  CHECK(g3.context0_cntl.offset == 0x1688 && g3.inv_sem.offset == 0x1699 && g3.inv_req.offset == 0x16AB && g3.inv_ack.offset == 0x16BD);
  CHECK(g3.inv_range_lo.offset == 0x16CF && g3.inv_range_hi.offset == 0x16D0 && g3.context0_base_lo.offset == 0x16F3);
  CHECK(g3.context0_start_lo.offset == 0x1713 && g3.context0_end_lo.offset == 0x1733 && g3.cp_debug.offset == 0x1E1F);
  CHECK(g3.fb_location_base.offset == 0x1678 && g3.l1_tlb_cntl.offset == 0x167F && g3.fb_offset.offset == 0x15A7);
  CHECK(g3.context1_cntl_page_table_depth.shift == 1 && g3.context1_cntl_page_table_depth.bits == 2);
  CHECK(g3.context1_cntl_page_table_block_size.shift == 3 && g3.context1_cntl_page_table_block_size.bits == 4);
  CHECK(g3.inv_req_flush_type.shift == 16 && g3.inv_req_flush_type.bits == 3 && g3.inv_req_invalidate_l2_ptes.shift == 19);
  CHECK(g3.fault_status_cid.shift == 9 && g3.fault_status_cid.bits == 9 && g3.fault_status_prt.shift == 29);
  CHECK(g3.l1_tlb_cntl_mtype.shift == 11 && g3.l1_tlb_cntl_mtype.bits == 3);
  // GFXHUB 1.0 (GC 9) packs the REQ fields one bit lower.
  const reg::HubLayout& g1 = reg::kGfxhub1_0;
  CHECK(g1.inv_req.offset == 0x08A3 && g1.l2_cntl.offset == 0x0840 && g1.context0_cntl.offset == 0x0880);
  CHECK(g1.inv_req_flush_type.bits == 2 && g1.inv_req_invalidate_l2_ptes.shift == 18 && g1.inv_req_invalidate_l1_ptes.shift == 22);
  CHECK(!g1.l2_cntl5.present() && !g1.cp_debug.present());
  const reg::HubLayout& m3 = reg::kMmhub3_0;
  CHECK(m3.inv_sem.offset == 0x0751 && m3.inv_req.offset == 0x0763 && m3.inv_ack.offset == 0x0775 && m3.context0_cntl.offset == 0x0740);
  CHECK(m3.bank_select_reserved_cid2.offset == 0x071B && m3.fb_location_base.offset == 0x08EC && !m3.fb_location_top.present());
  CHECK(!reg::kMmhub2_0.fb_location_base.present());
  // Strides the code relies on (the generator refuses a table that breaks them).
  for (const reg::HubLayout* l : {&reg::kGfxhub1_0, &reg::kGfxhub2_0, &reg::kGfxhub2_1, &reg::kGfxhub3_0, &reg::kGfxhub12_0, &reg::kMmhub1_0,
                                  &reg::kMmhub2_0, &reg::kMmhub3_0, &reg::kMmhub4_1}) {
    CHECK(l->context1_cntl.offset == l->context0_cntl.offset + 1);
    CHECK(l->context1_base_lo.offset == l->context0_base_lo.offset + 2);
    CHECK(l->inv_req1.offset == l->inv_req.offset + 1);
    CHECK(l->inv_ack.offset == l->inv_req.offset + kInvalidationEngines);
    CHECK(l->inv_req.offset == l->inv_sem.offset + kInvalidationEngines);
    CHECK(l->fault_status.present() && l->fault_status_vmid.bits == 4);
  }

  CHECK(gfxhub_layout(gc(9, 4, 2)) == &reg::kGfxhub1_0 && gfxhub_layout(gc(10, 1, 10)) == &reg::kGfxhub2_0);
  CHECK(gfxhub_layout(gc(10, 3, 0)) == &reg::kGfxhub2_1 && gfxhub_layout(gc(11, 0, 3)) == &reg::kGfxhub3_0);
  CHECK(gfxhub_layout(gc(12, 0, 1)) == &reg::kGfxhub12_0);
  CHECK(gfxhub_layout(gc(11, 5, 0)) == nullptr && gfxhub_layout(gc(12, 1, 0)) == nullptr && gfxhub_layout(gc(10, 2, 0)) == nullptr);
  CHECK(mmhub_layout(gc(3, 0, 2)) == &reg::kMmhub3_0 && mmhub_layout(gc(4, 1, 0)) == &reg::kMmhub4_1 && mmhub_layout(gc(1, 0, 0)) == &reg::kMmhub1_0);
  CHECK(mmhub_layout(gc(3, 3, 0)) == nullptr && mmhub_layout(gc(4, 2, 0)) == nullptr);
}

HubInitConfig gfx11_config() {
  HubInitConfig c;
  c.fb_start = 0x8000000000ull;
  c.fb_end = 0x83FFFFFFFFull;
  c.gart_pde = 0x8000100001ull;
  c.gart_start = 0x7FFF00000000ull;
  c.gart_end = 0x7FFF1FFFFFFFull;
  c.scratch_page_bus = 0x123456000ull;
  c.dummy_page_bus = 0x200007000ull;
  CHECK(page_table_geometry(GmcGeneration::kGc11, gc(11, 0, 0), 0, &c.geometry));
  return c;
}

void test_init_gfxhub3() {
  drivertest::RegisterModel bar("bar", 0x40000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(bar, time);
  AmdCoreVmHub hub(mmio, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(kBases));
  CHECK(hub.init(gfx11_config()) == HubError::kNone);
  // Steps 2 and 3 in the document's order.
  CHECK(bar.wrote_in_order({{at(0x16F3), 0x00100001}, {at(0x16F4), 0x80}, {at(0x1713), 0xFFF00000}, {at(0x1714), 0x7}, {at(0x1733), 0xFFF1FFFF},
                            {at(0x1734), 0x7}, {at(0x167C), 0}, {at(0x167B), 0xFFFFFF}, {at(0x167A), 0}, {at(0x167D), 0x200000},
                            {at(0x167E), 0x20FFFF}, {at(0x15A8), 0x123456}, {at(0x15A9), 0}, {at(0x15CB), 0x200007}, {at(0x15CC), 0},
                            {at(0x15C5), 0xC0000}}));
  // Steps 4 to 7.
  CHECK(bar.wrote_in_order({{at(0x167F), 0x1859}, {at(0x15BC), 0x80801}, {at(0x15BD), 0x3}, {at(0x15BE), 0x30009}, {at(0x15D4), 0},
                            {at(0x15DA), 0}, {at(0x1688), 0x1}, {at(0x15CE), 0xFFFFFFFF}, {at(0x15CF), 0xF}, {at(0x15D0), 0},
                            {at(0x15D1), 0}, {at(0x15D2), 0}, {at(0x15D3), 0}}));
  // Step 8: contexts 1 to 15 (DEPTH 3, every fault default), start 0, end max_pfn - 1 = 2^36 - 1.
  for (uint32_t n = 1; n < 16; ++n) {
    CHECK(bar.writes_to(at(0x1688 + n)) == std::vector<uint64_t>{0x555407});
    CHECK(bar.writes_to(at(0x1713 + 2 * n)) == std::vector<uint64_t>{0});
    CHECK(bar.writes_to(at(0x1733 + 2 * n)) == std::vector<uint64_t>{0xFFFFFFFF});
    CHECK(bar.writes_to(at(0x1734 + 2 * n)) == std::vector<uint64_t>{0xF});
  }
  // Step 9: all 18 engines.
  for (uint32_t e = 0; e < 18; ++e) {
    CHECK(bar.writes_to(at(0x16CF + 2 * e)) == std::vector<uint64_t>{0xFFFFFFFF});
    CHECK(bar.writes_to(at(0x16D0 + 2 * e)) == std::vector<uint64_t>{0x1F});
  }
  // Step 10: every default on, no crash bits; CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE.
  CHECK(bar.writes_to(at(0x15C4)) == std::vector<uint64_t>{0x1FFC});
  CHECK(bar.writes_to(at(0x1E1F)) == std::vector<uint64_t>{0x8000});
  CHECK(bar.writes_to(at(0x1678)).empty());   // FB location: a VF's only
  CHECK(bar.violations().empty());

  // Retry faults, translate-further geometry, XGMI, the faults-off choice.
  drivertest::RegisterModel bar2("bar2", 0x40000);
  AmdCoreMmio mmio2(bar2, time);
  AmdCoreVmHub hub2(mmio2, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(kBases));
  HubInitConfig c = gfx11_config();
  c.retry_faults = true;
  c.xgmi_cpu_attached = true;
  c.fault_enable_default = false;
  c.geometry.translate_further = true;
  c.geometry.page_table_depth = 2;
  c.geometry.page_table_block_size = 9;
  c.geometry.bank_select = 12;
  c.geometry.bigk_fragment_size = 9;
  CHECK(hub2.init(c) == HubError::kNone);
  CHECK(bar2.writes_to(at(0x1689)) == std::vector<uint64_t>{0x555400 | 1 | (2 << 1) | (9 << 3) | (1 << 7)});
  CHECK(bar2.writes_to(at(0x15BE)) == std::vector<uint64_t>{12 | (9 << 15)});
  CHECK(bar2.writes_to(at(0x15D4)) == std::vector<uint64_t>{0xC0});
  CHECK(bar2.writes_to(at(0x15C4)) == std::vector<uint64_t>{0xC0000000});

  // Read-modify-write keeps the bits the sequence does not name.
  drivertest::RegisterModel bar3("bar3", 0x40000);
  bar3.define(at(0x15BE)).reset_value(0x80000000u | 0x3F);   // L2_CACHE_4K_ASSOCIATIVITY set, BANK_SELECT all ones
  AmdCoreMmio mmio3(bar3, time);
  AmdCoreVmHub hub3(mmio3, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(kBases));
  CHECK(hub3.init(gfx11_config()) == HubError::kNone);
  CHECK(bar3.writes_to(at(0x15BE)) == std::vector<uint64_t>{0x80030009u});

  // Bad configurations change nothing.
  drivertest::RegisterModel bar4("bar4", 0x40000);
  AmdCoreMmio mmio4(bar4, time);
  AmdCoreVmHub hub4(mmio4, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(kBases));
  HubInitConfig bad = gfx11_config();
  bad.gart_end = bad.gart_start - 1;
  CHECK(hub4.init(bad) == HubError::kBadConfig);
  bad = gfx11_config();
  bad.geometry.max_pfn = 0;
  CHECK(hub4.init(bad) == HubError::kBadConfig);
  AmdCoreVmHub no_bases(mmio4, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>());
  CHECK(no_bases.init(gfx11_config()) == HubError::kBadConfig);
  CHECK(bar4.write_count() == 0);
}

void test_init_vf_mmhub() {
  drivertest::RegisterModel bar("bar", 0x40000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(bar, time);
  AmdCoreVmHub hub(mmio, reg::kMmhub3_0, HubKind::kMm, ArrayView<const uint32_t>(kBases));
  HubInitConfig c = gfx11_config();
  c.virtual_function = true;
  CHECK(hub.init(c) == HubError::kNone);
  CHECK(bar.writes_to(at(0x08EC)) == std::vector<uint64_t>{0x8000});    // FB_LOCATION_BASE = fb_start >> 24
  CHECK(bar.writes_to(at(0x0740)) == std::vector<uint64_t>{0x1});       // context 0 set
  for (uint32_t n = 1; n < 16; ++n) CHECK(bar.writes_to(at(0x0740 + n)).empty());   // contexts 1 to 15 left to the host
  CHECK(bar.writes_to(at(reg::kMmhub3_0.cp_debug.offset)).empty());
  CHECK(bar.violations().empty());

  hub.disable();
  for (uint32_t n = 0; n < 16; ++n) CHECK(bar.writes_to(at(0x0740 + n)).back() == 0);
  CHECK(bar.peek(at(reg::kMmhub3_0.l1_tlb_cntl.offset)) == (0x1859u & ~1u));
  CHECK((bar.peek(at(reg::kMmhub3_0.l2_cntl.offset)) & 1) == 0);
  CHECK(bar.writes_to(at(reg::kMmhub3_0.l2_cntl3.offset)).back() == 0);
}

void test_flush() {
  CHECK(invalidate_request(reg::kGfxhub3_0, 3, FlushType::kLegacy) == 0x00F80008u);
  CHECK(invalidate_request(reg::kGfxhub1_0, 1, FlushType::kHeavyweight) == 0x007E0002u);

  drivertest::RegisterModel bar("bar", 0x40000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(bar, time);
  const reg::HubLayout& m = reg::kMmhub3_0;
  AmdCoreVmHub hub(mmio, m, HubKind::kMm, ArrayView<const uint32_t>(kBases));
  const uint32_t engine = 17, vmid = 0;
  const uint64_t sem = at(m.inv_sem.offset + engine), req = at(m.inv_req.offset + engine), ack = at(m.inv_ack.offset + engine);
  bar.define(sem).script({0, 0, 1});
  bar.define(req).on_write([&](uint64_t value) { bar.poke(ack, value & 0xFFFF); });
  CHECK(hub.flush_cpu(engine, vmid, FlushType::kLegacy, true) == HubError::kNone);
  CHECK(bar.read_count(sem) == 3);
  CHECK(bar.wrote_exactly({{req, invalidate_request(m, 0, FlushType::kLegacy)}, {sem, 0}}));
  // Extra heavyweight flush and the private invalidation.
  bar.clear_log();
  bar.define(sem).script({1});
  CHECK(hub.flush_cpu(engine, 5, FlushType::kLightweight, true, true, true) == HubError::kNone);
  CHECK(bar.wrote_exactly({{req, invalidate_request(m, 5, FlushType::kLightweight)}, {req, invalidate_request(m, 5, FlushType::kHeavyweight)},
                           {sem, 0}, {at(0x071B), 1u << 25}}));
  // Semaphore never acquired: nothing written, after 100 ms.
  bar.clear_log();
  const uint64_t before = time.now_us();
  CHECK(hub.flush_cpu(engine, 1, FlushType::kLegacy, true) == HubError::kSemaphoreTimeout);
  CHECK(bar.write_count() == 0 && time.now_us() - before >= 99'999);
  // ACK never set: the semaphore is still released.
  drivertest::RegisterModel bar2("bar2", 0x40000);
  AmdCoreMmio mmio2(bar2, time);
  AmdCoreVmHub hub2(mmio2, m, HubKind::kMm, ArrayView<const uint32_t>(kBases));
  bar2.define(sem).reset_value(1);
  CHECK(hub2.flush_cpu(engine, 2, FlushType::kLegacy, true) == HubError::kAckTimeout);
  CHECK(bar2.writes_to(sem) == std::vector<uint64_t>{0});
  // Without the semaphore.
  bar2.clear_log();
  bar2.define(req).on_write([&](uint64_t value) { bar2.poke(ack, value & 0xFFFF); });
  CHECK(hub2.flush_cpu(engine, 2, FlushType::kLegacy, false) == HubError::kNone);
  CHECK(bar2.wrote_exactly({{req, invalidate_request(m, 2, FlushType::kLegacy)}}));
  CHECK(bar2.read_count(sem) == 0);
  // A dead device.
  bar2.set_dead(true);
  CHECK(hub2.flush_cpu(engine, 2, FlushType::kLegacy, true) == HubError::kDeviceLost);
  CHECK(hub2.flush_cpu(engine, 2, FlushType::kLegacy, false) == HubError::kDeviceLost);
  // Bad arguments.
  CHECK(hub2.flush_cpu(18, 0, FlushType::kLegacy, false) == HubError::kBadConfig);
  CHECK(hub2.flush_cpu(0, 16, FlushType::kLegacy, false) == HubError::kBadConfig);
  CHECK(bar.violations().empty() && bar2.violations().empty());
}

void test_base_and_fault() {
  drivertest::RegisterModel bar("bar", 0x40000);
  drivertest::FakeDriverTime time;
  AmdCoreMmio mmio(bar, time);
  AmdCoreVmHub hub(mmio, reg::kGfxhub3_0, HubKind::kGfx, ArrayView<const uint32_t>(kBases));
  CHECK(hub.set_context_base(5, 0x0000001234567001ull));
  CHECK(bar.wrote_exactly({{at(0x16F3 + 10), 0x34567001}, {at(0x16F4 + 10), 0x12}}));
  CHECK(!hub.set_context_base(16, 0));
  // Status: MORE_FAULTS, WALKER_ERROR 2, PERMISSION 5, CID 5 (CPC), RW, VMID 7, PRT.
  const uint32_t raw = 1u | (2u << 1) | (5u << 4) | (5u << 9) | (1u << 18) | (7u << 20) | (1u << 29);
  bar.poke(at(0x15C8), raw);
  bar.clear_log();
  HubFaultStatus s;
  CHECK(hub.read_and_clear_fault(&s));
  CHECK(bar.read_count(at(0x15C8)) == 2);   // the dummy read on GFXHUB
  CHECK(s.raw == raw && s.more_faults && s.walker_error == 2 && s.permission_faults == 5 && s.cid == 5 && s.write && !s.atomic &&
        s.vmid == 7 && s.prt && !s.mapping_error);
  CHECK(bar.writes_to(at(0x15C4)) == std::vector<uint64_t>{1});
  CHECK(gfxhub3_client_name(5) != nullptr && gfxhub3_client_name(1) == nullptr && gfxhub3_client_name(18) == nullptr);
  // MMHUB: one read.
  AmdCoreVmHub mm(mmio, reg::kMmhub3_0, HubKind::kMm, ArrayView<const uint32_t>(kBases));
  bar.clear_log();
  CHECK(mm.read_and_clear_fault(&s));
  CHECK(bar.read_count(at(0x070C)) == 1);
}

void test_rules_and_engines() {
  CHECK(!hub_uses_semaphore(HubKind::kGfx, 0, gc(11, 0, 0), false, false));
  CHECK(!hub_uses_semaphore(HubKind::kMm, 0, gc(11, 0, 0), true, false));
  CHECK(hub_uses_semaphore(HubKind::kMm, 0, gc(11, 0, 0), false, false) && !hub_uses_semaphore(HubKind::kMm, 1, gc(11, 0, 0), false, false));
  CHECK(hub_uses_semaphore(HubKind::kMm, 1, gc(9, 4, 0), false, false));
  CHECK(!hub_uses_semaphore(HubKind::kMm, 0, gc(9, 4, 2), false, false) && !hub_uses_semaphore(HubKind::kMm, 0, gc(9, 5, 0), false, false));
  CHECK(!hub_uses_semaphore(HubKind::kMm, 0, gc(9, 1, 0), false, true) && hub_uses_semaphore(HubKind::kMm, 0, gc(9, 2, 2), false, false));
  CHECK(hub_needs_extra_heavyweight(gc(9, 4, 0), true) && !hub_needs_extra_heavyweight(gc(9, 4, 0), false));
  CHECK(hub_needs_extra_heavyweight(gc(9, 4, 3), false) && hub_needs_extra_heavyweight(gc(9, 5, 0), false));
  CHECK(!hub_needs_extra_heavyweight(gc(11, 0, 0), true));

  // GFX, compute 0 and 1, SDMA0 + its page ring, SDMA1; MMHUB: VCN, two JPEG rings sharing.
  const RingEngineRequest rings[] = {{HubKind::kGfx, 0}, {HubKind::kGfx, 0}, {HubKind::kGfx, 0}, {HubKind::kGfx, 1}, {HubKind::kGfx, 1},
                                     {HubKind::kGfx, 0}, {HubKind::kMm, 0},  {HubKind::kMm, 2},  {HubKind::kMm, 2}};
  uint8_t engines[9] = {};
  CHECK(assign_invalidation_engines(EnginePolicy{}, ArrayView<const RingEngineRequest>(rings), ArrayView<uint8_t>(engines)));
  const uint8_t plain[] = {0, 1, 4, 5, 5, 6, 0, 1, 1};
  for (uint32_t i = 0; i < 9; ++i) CHECK(engines[i] == plain[i]);
  EnginePolicy mes;
  mes.mes = true;
  mes.unified_mes = true;
  mes.umsch = true;
  CHECK(assign_invalidation_engines(mes, ArrayView<const RingEngineRequest>(rings), ArrayView<uint8_t>(engines)));
  const uint8_t with_mes[] = {0, 1, 4, 7, 7, 8, 0, 1, 1};
  for (uint32_t i = 0; i < 9; ++i) CHECK(engines[i] == with_mes[i]);
  // 15 engines in the mask: a 16th ring of one hub fails; the driver's engine 17 is never handed out.
  RingEngineRequest many[16];
  uint8_t out[16] = {};
  CHECK(assign_invalidation_engines(EnginePolicy{}, ArrayView<const RingEngineRequest>(many, 15), ArrayView<uint8_t>(out)));
  for (uint32_t i = 0; i < 15; ++i) CHECK(out[i] != 2 && out[i] != 3 && out[i] != 17 && out[i] < 17);
  CHECK(!assign_invalidation_engines(EnginePolicy{}, ArrayView<const RingEngineRequest>(many), ArrayView<uint8_t>(out)));
  CHECK(!assign_invalidation_engines(EnginePolicy{}, ArrayView<const RingEngineRequest>(rings), ArrayView<uint8_t>(out, 3)));
}

}  // namespace

int main() {
  test_tables();
  test_init_gfxhub3();
  test_init_vf_mmhub();
  test_flush();
  test_base_and_fault();
  test_rules_and_engines();
  if (g_failed) {
    printf("AmdCoreVmHubTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreVmHubTest: all passed\n");
  return 0;
}
