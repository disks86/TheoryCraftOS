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

// The ADS (GuCHuC/IntelUcAds, docs/Hardware/Intel/GuCHuC.md 8.4, 15.5, 16.3) read back the way the GuC reads it: by GGTT address from the
// fake GGTT, with every offset typed in from the document's tables (not taken from the unit's header). Covers the policies, the system info
// (mapping table, masks, generic sysinfo by driver policy), the save/restore lists per engine (sorted, deduplicated, the fixed registers and
// the workaround-driven ones), golden contexts (addresses, sizes, kept across fills), the workaround KLV list, the capture lists with the null
// list, private data, the page-fault queues, the generic sysinfo helpers, and the failure paths (bad configurations, out of memory, conflicting
// registers, a GGTT block out of the GuC's reach).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAds.hpp"

using namespace hardware::intel_uc;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kFloor = 0x200000, kTop = 0xFEE00000;

UcPlatform platform(UcPlatformId id, uint16_t graphics, uint16_t media, bool discrete = false) {
  UcPlatform p;
  p.platform = id;
  p.graphics_ip = graphics;
  p.media_ip = media;
  p.discrete = discrete;
  return p;
}

// The GuC's view: dwords by GGTT address.
struct Reader {
  FakeIntelUcGgtt& ggtt;
  uint32_t at(uint64_t address) {
    const uint8_t* b = ggtt.at(address, 4);
    if (!b) {
      printf("  (no memory at GGTT 0x%llx)\n", static_cast<unsigned long long>(address));
      ++g_failed;
      return 0xDEADBEEF;
    }
    return uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
  }
  uint8_t byte(uint64_t address) {
    const uint8_t* b = ggtt.at(address, 1);
    return b ? *b : 0xEE;
  }
  struct Entry {
    uint32_t offset, value, flags, mask;
  };
  std::vector<Entry> list(uint64_t address, uint32_t count) {
    std::vector<Entry> out;
    for (uint32_t i = 0; i < count; ++i)
      out.push_back(Entry{at(address + 16 * i), at(address + 16 * i + 4), at(address + 16 * i + 8), at(address + 16 * i + 12)});
    return out;
  }
  // The save/restore list of (class, physical instance): reg_state_list at ADS 0x0, 8 bytes per entry.
  std::vector<Entry> regset(uint64_t ads, uint32_t cls, uint32_t physical) {
    const uint64_t slot = ads + (cls * 32 + physical) * 8;
    return list(at(slot), at(slot + 4) & 0xFFFF);
  }
  // A capture list: info (15:0 count) then entries.
  std::vector<Entry> capture(uint32_t address) { return list(address + 4, at(address) & 0xFFFF); }
};

bool has(const std::vector<Reader::Entry>& list, uint32_t offset, uint32_t flags = 0) {
  for (const Reader::Entry& e : list)
    if (e.offset == offset) return e.flags == flags && e.value == 0 && e.mask == 0;
  return false;
}
bool sorted_unique(const std::vector<Reader::Entry>& list) {
  for (size_t i = 1; i < list.size(); ++i)
    if (list[i - 1].offset >= list[i].offset) return false;
  return true;
}

void test_lunar_lake() {
  FakeIntelUcGgtt ggtt;
  Reader r{ggtt};
  const UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004, 2000);
  const UcMmioReg render_regs[] = {{0x7004, kUcRegMasked}, {0x20E4, kUcRegMasked}, {0x2080, 0}};   // 0x2080 = HWS_PGA again: merged
  const UcMmioReg steered[] = {{0xE640, uc_reg_steering(3, 1)}, {0xE640, uc_reg_steering(3, 2)}};
  UcAdsEngine engines[3];
  engines[0].guc_class = 0, engines[0].physical = 0, engines[0].logical = 0, engines[0].mmio_base = 0x2000;
  engines[0].registers = ArrayView<const UcMmioReg>(render_regs, 3);
  engines[1].guc_class = 4, engines[1].physical = 0, engines[1].logical = 0, engines[1].mmio_base = 0x1A000, engines[1].holds_ccs_mode = true;
  engines[2].guc_class = 3, engines[2].physical = 0, engines[2].logical = 0, engines[2].mmio_base = 0x22000;
  UcAdsConfig config;
  config.platform = &lnl;
  config.engines = ArrayView<const UcAdsEngine>(engines, 3);
  config.golden[0] = UcAdsGolden{0x15000, 0x1000};
  config.golden[4] = UcAdsGolden{0x14800, 0x1000};
  config.golden[3] = UcAdsGolden{0x2000, 0x800};
  config.private_data_size = 0x2801;
  config.page_faults = true;
  config.capture_steered = ArrayView<const UcMmioReg>(steered, 2);
  UcAds ads;
  CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::Ok);
  CHECK(ggtt.live() == 2);
  // The golden images, written by the family unit before the fill, must survive it.
  ByteView render_golden = ads.golden_context(0);
  CHECK(render_golden.size() == 0x15000);
  render_golden[0] = 0xA5;
  render_golden[0x14FFF] = 0x5A;
  ads.golden_written(0);
  CHECK(ads.golden_context(1).empty() && ads.golden_context(16).empty());

  UcAdsFill fill;
  fill.guc_release = UcVersion{70, 53, 0, 0};
  fill.slice_count = 7;   // xe platform: not written
  fill.vdbox_sfc_mask = 3;
  fill.dist_dbs_populated = 0x003F0000;
  CHECK(ads.fill(fill) == UcAdsStatus::Ok);
  const uint64_t a = ads.ggtt();
  CHECK(a % 4096 == 0);

  // guc_policies
  CHECK(r.at(a + 0x1004) == a + 0x11DC);
  CHECK(r.at(a + 0x11DC + 0x40) == 500000 && r.at(a + 0x11DC + 0x44) == 1 && r.at(a + 0x11DC + 0x48) == 15 && r.at(a + 0x11DC + 0x4C) == 0);
  // guc_gt_system_info
  const uint64_t si = a + 0x123C;
  CHECK(r.at(a + 0x1008) == si);
  CHECK(r.at(a + 0x1010) == 0);
  CHECK(r.byte(si + 0 * 32 + 0) == 0 && r.byte(si + 0 * 32 + 1) == 32 && r.byte(si + 4 * 32 + 0) == 0 && r.byte(si + 1 * 32 + 0) == 32);
  CHECK(r.byte(si + 15 * 32 + 31) == 32);
  CHECK(r.at(si + 0x200 + 0 * 4) == 1 && r.at(si + 0x200 + 3 * 4) == 1 && r.at(si + 0x200 + 4 * 4) == 1 && r.at(si + 0x200 + 1 * 4) == 0);
  CHECK(r.at(si + 0x240) == 0 && r.at(si + 0x244) == 0);   // xe leaves [0] and [1] zero
  CHECK(r.at(si + 0x248) == 0x40);                          // [2]: 0x3F + 1 (integrated)
  // Engine usage area is zero.
  CHECK(r.at(a + 0x14BC) == 0 && r.at(a + 0x14BC + 0x3FFC) == 0);

  // Save/restore lists.
  const auto render = r.regset(a, 0, 0);
  CHECK(render.size() == 5);   // 0x7004, 0x20E4, HWS_PGA, IMR, IDLEDLY (Wa_16023105232 / Wa_14025941587 on 20.04)
  CHECK(sorted_unique(render));
  CHECK(has(render, 0x2080) && has(render, 0x20A8) && has(render, 0x223C) && has(render, 0x7004, 1) && has(render, 0x20E4, 1));
  CHECK(r.at(a + 0) >= a + 0x553C);
  const auto compute = r.regset(a, 4, 0);
  CHECK(compute.size() == 4 && has(compute, 0x14804) && has(compute, 0x1A080) && has(compute, 0x1A0A8) && has(compute, 0x1A23C));
  const auto copy = r.regset(a, 3, 0);
  CHECK(copy.size() == 3 && has(copy, 0x22080) && has(copy, 0x220A8) && has(copy, 0x2223C) && !has(copy, 0x14804));
  CHECK(r.at(a + (1 * 32 + 0) * 8) == 0);   // no video engine: no list

  // Golden contexts: page aligned, sizes, image kept.
  const uint32_t render_lrca = r.at(a + 0x1014 + 0 * 4), compute_lrca = r.at(a + 0x1014 + 4 * 4), copy_lrca = r.at(a + 0x1014 + 3 * 4);
  CHECK(render_lrca % 4096 == 0 && compute_lrca % 4096 == 0 && copy_lrca % 4096 == 0);
  CHECK(render_lrca > a + 0x553C && r.at(a + 0x1014 + 1 * 4) == 0);
  CHECK(r.at(a + 0x1054 + 0 * 4) == 0x14000 && r.at(a + 0x1054 + 4 * 4) == 0x13800 && r.at(a + 0x1054 + 3 * 4) == 0x1800);
  CHECK(r.byte(render_lrca) == 0xA5 && r.byte(render_lrca + 0x14FFF) == 0x5A);

  // Workaround KLVs (16.3, Lunar Lake 20.04 with GuC 70.53): the same list the builder makes.
  uint32_t expect[64] = {};
  uint32_t expect_dwords = 0;
  CHECK(uc_build_workaround_klvs(lnl, UcVersion{70, 53, 0, 0}, UcWaKlvOptions{}, ArrayView<uint32_t>(expect, 64), &expect_dwords));
  CHECK(expect_dwords > 0);
  const uint64_t klv = r.at(a + 0x11A4) | uint64_t{r.at(a + 0x11A8)} << 32;
  CHECK(klv % 4096 == 0 && r.at(a + 0x11AC) == expect_dwords * 4);
  for (uint32_t i = 0; i < expect_dwords; ++i) CHECK(r.at(klv + 4 * i) == expect[i]);

  // Capture lists.
  const uint32_t global = r.at(a + 0x119C);
  const auto global_list = r.capture(global);
  CHECK(global_list.size() == 1 && global_list[0].offset == 0xA188);
  const uint32_t null_list = r.at(a + 0x119C + 4);   // VF owner global: the null list
  CHECK(null_list % 4096 == 0 && r.at(null_list) == 0 && null_list != global);
  const auto render_class = r.capture(r.at(a + 0x111C + 0 * 4));
  CHECK(render_class.size() == 3 && render_class[0].offset == 0x14800 && render_class[1].offset == 0xE640 && render_class[1].flags == 0x00103002 &&
        render_class[2].flags == 0x00203002);
  const auto render_instance = r.capture(r.at(a + 0x109C + 0 * 4));
  CHECK(render_instance.size() == 27);   // 15 single + 6 pairs, no CSMQDEBUG below Xe3p
  CHECK(has(render_instance, 0x98) && has(render_instance, 0x240) && has(render_instance, 0x74) && has(render_instance, 0x5C) &&
        has(render_instance, 0x514) && has(render_instance, 0x108));
  const auto blitter_class = r.capture(r.at(a + 0x111C + 3 * 4));
  CHECK(blitter_class.empty() && r.at(a + 0x111C + 3 * 4) != null_list);
  CHECK(r.capture(r.at(a + 0x109C + 3 * 4)).size() == 27);
  CHECK(r.at(a + 0x111C + 2 * 4) == null_list && r.at(a + 0x109C + 1 * 4) == null_list);    // no video engines
  CHECK(r.at(a + 0x109C + 16 * 4 + 0 * 4) == null_list && r.at(a + 0x111C + 16 * 4) == null_list);   // VF owner

  // Private data and the page-fault queues.
  const uint32_t priv = r.at(a + 0x1094);
  CHECK(priv % 4096 == 0 && ads.layout().private_bytes == 0x3000 && priv + 0x3000 == a + ads.layout().total);
  const uint64_t um = r.at(a + 0x1098);
  CHECK(um == a + 0x54BC);
  CHECK(r.at(um) == 0xFFFFFFFF && r.at(um + 4) == 0xFFFFFFFF);
  for (uint32_t q = 0; q < 3; ++q) {
    CHECK(r.at(um + 0x20 + q * 32) == 0 && r.at(um + 0x24 + q * 32) == 0);
    CHECK(r.at(um + 0x28 + q * 32) == ads.um_queue_ggtt() + q * 0x10000);
    CHECK(r.at(um + 0x2C + q * 32) == 0x10000);
  }

  // A second fill with engine resets disabled: policies change, golden image stays.
  fill.disable_engine_reset = true;
  CHECK(ads.fill(fill) == UcAdsStatus::Ok);
  CHECK(r.at(a + 0x11DC + 0x4C) == 1);
  CHECK(r.byte(render_lrca) == 0xA5);
  CHECK(ggtt.violations().empty());
  ads.release();
  CHECK(ggtt.live() == 0);
}

void test_tiger_lake_and_ice_lake() {
  {
    FakeIntelUcGgtt ggtt;
    Reader r{ggtt};
    const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200, 1200);
    UcAdsEngine engines[3];
    engines[0].guc_class = 0, engines[0].mmio_base = 0x2000;
    engines[1].guc_class = 1, engines[1].physical = 2, engines[1].logical = 0, engines[1].mmio_base = 0x1C8000;
    engines[2].guc_class = 1, engines[2].physical = 0, engines[2].logical = 1, engines[2].mmio_base = 0x1C0000;
    UcAdsConfig config;
    config.platform = &tgl;
    config.engines = ArrayView<const UcAdsEngine>(engines, 3);
    UcAds ads;
    CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::Ok);
    UcAdsFill fill;
    fill.guc_release = UcVersion{70, 44, 0, 0};
    fill.slice_count = 1;
    fill.dist_dbs_populated = 0x00070000;
    CHECK(ads.fill(fill) == UcAdsStatus::Ok);
    const uint64_t a = ads.ggtt();
    const auto render = r.regset(a, 0, 0);
    CHECK(render.size() == 34 && sorted_unique(render));   // HWS_PGA, IMR and 32 LNCFCMOCS (Wa_1607983814); no IDLEDLY on 12.00
    CHECK(has(render, 0xB020) && has(render, 0xB09C) && !has(render, 0x223C));
    CHECK(r.regset(a, 1, 2).size() == 2 && has(r.regset(a, 1, 2), 0x1C8080));
    CHECK(has(r.regset(a, 1, 0), 0x1C00A8));
    const uint64_t si = a + 0x123C;
    CHECK(r.byte(si + 32 + 0) == 2 && r.byte(si + 32 + 1) == 0 && r.byte(si + 32 + 2) == 32);
    CHECK(r.at(si + 0x200 + 4) == 0x5);
    CHECK(r.at(si + 0x240) == 0 && r.at(si + 0x248) == 8);
    // No golden contexts, no private data, no page faults.
    CHECK(r.at(a + 0x1014) == 0 && r.at(a + 0x1094) == 0 && r.at(a + 0x1098) == 0 && ads.um_queue_ggtt() == 0);
    // Xe-LP render class capture list: RCU_MODE and the three SC_INSTDONE registers; video class list empty but not null.
    const auto render_class = r.capture(r.at(a + 0x111C));
    CHECK(render_class.size() == 4 && render_class[1].offset == 0x7100 && render_class[3].offset == 0x7108);
    // 0x9002 and 0x900B apply on 12.00 with GuC 70.44.
    CHECK(r.at(a + 0x11AC) == 8);
    const uint64_t klv = r.at(a + 0x11A4);
    CHECK(r.at(klv) == 0x90020000 && r.at(klv + 4) == 0x900B0000);
    CHECK(ggtt.violations().empty());
  }
  {
    // Ice Lake: i915 platform, generic sysinfo [0] and [1] written; discrete flag irrelevant below 12.00 for [2].
    FakeIntelUcGgtt ggtt;
    Reader r{ggtt};
    const UcPlatform icl = platform(UcPlatformId::IceLake, 1100, 1100);
    UcAdsEngine engines[1];
    engines[0].mmio_base = 0x2000;
    UcAdsConfig config;
    config.platform = &icl;
    config.engines = ArrayView<const UcAdsEngine>(engines, 1);
    UcAds ads;
    CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::Ok);
    UcAdsFill fill;
    fill.slice_count = 1;
    fill.vdbox_sfc_mask = 0x5;
    fill.dist_dbs_populated = 0x00FF0000;
    CHECK(ads.fill(fill) == UcAdsStatus::Ok);
    const uint64_t si = ads.ggtt() + 0x123C;
    CHECK(r.at(si + 0x240) == 1 && r.at(si + 0x244) == 5 && r.at(si + 0x248) == 0);
    CHECK(r.at(ads.ggtt() + 0x11A4) == 0 && r.at(ads.ggtt() + 0x11AC) == 0);   // no workaround KLVs before 12.00
    CHECK(r.regset(ads.ggtt(), 0, 0).size() == 2);
  }
  {
    // A discrete Xe-HPG part: no doorbell count.
    FakeIntelUcGgtt ggtt;
    Reader r{ggtt};
    const UcPlatform dg2 = platform(UcPlatformId::Dg2, 1255, 1255, true);
    UcAdsEngine engines[1];
    engines[0].mmio_base = 0x2000;
    UcAdsConfig config;
    config.platform = &dg2;
    config.engines = ArrayView<const UcAdsEngine>(engines, 1);
    UcAds ads;
    CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::Ok);
    UcAdsFill fill;
    fill.dist_dbs_populated = 0x00FF0000;
    CHECK(ads.fill(fill) == UcAdsStatus::Ok);
    CHECK(r.at(ads.ggtt() + 0x123C + 0x248) == 0);
  }
}

void test_xe3p_capture() {
  const UcPlatform nvl = platform(UcPlatformId::NovaLakeP, 3510, 3500);
  UcMmioReg out[40];
  CHECK(uc_capture_instance_list(nvl, kUcCaptureRenderCompute, ArrayView<UcMmioReg>(out, 40)) == 28 && out[27].offset == 0x2B0);
  CHECK(uc_capture_instance_list(nvl, kUcCaptureBlitter, ArrayView<UcMmioReg>(out, 40)) == 27);
  CHECK(uc_capture_class_list(nvl, kUcCaptureVideoEnhance, ArrayView<const UcMmioReg>(), ArrayView<UcMmioReg>(out, 40)) == 4);
  CHECK(out[0].offset == 0x1CC000 && out[3].offset == 0x1CF000);
  CHECK(uc_capture_class_list(nvl, kUcCaptureRenderCompute, ArrayView<const UcMmioReg>(), ArrayView<UcMmioReg>(out, 40)) == 1);
  // Too short: the count needed, nothing written past the view.
  UcMmioReg one[1] = {};
  CHECK(uc_capture_instance_list(nvl, kUcCaptureRenderCompute, ArrayView<UcMmioReg>(one, 1)) == 28 && one[0].offset == 0x98);
  CHECK(uc_capture_class(0) == 0 && uc_capture_class(4) == 0 && uc_capture_class(5) == 4 && uc_capture_class(6) == 5 && uc_capture_class(7) == 0xFF);
}

void test_sysinfo_helpers() {
  const UcPlatform icl = platform(UcPlatformId::IceLake, 1100, 1100);
  CHECK(uc_vdbox_sfc_mask(icl, 0x5, 0) == 0x1);    // logical 0 = physical 0, logical 1 = physical 2 (odd: no SFC)
  CHECK(uc_vdbox_sfc_mask(icl, 0xF, 0) == 0x5);
  const UcPlatform tgl = platform(UcPlatformId::TigerLake, 1200, 1200);
  CHECK(uc_vdbox_sfc_mask(tgl, 0xE, 0) == 0x6);    // 1 (0 fused off), 2 even; 3 shares with 2
  CHECK(uc_vdbox_sfc_mask(tgl, 0x3, 0) == 0x1);
  const UcPlatform dg2 = platform(UcPlatformId::Dg2, 1255, 1255, true);
  CHECK(uc_vdbox_sfc_mask(dg2, 0xE, 1u << 24) == 0x2);   // pair 1's SFC absent
  CHECK(uc_vdbox_sfc_mask(dg2, 0xF, 3u << 24) == 0x5);
  CHECK(uc_vdbox_sfc_mask(platform(UcPlatformId::Skylake, 900, 900), 0xF, 0) == 0);
  const UcMediaEngineMasks old = uc_media_engine_masks(tgl, 0x000E00FA);   // disable masks
  CHECK(old.vdbox == 0x05 && old.vebox == 0x1);
  const UcMediaEngineMasks fresh = uc_media_engine_masks(dg2, 0x00030005);
  CHECK(fresh.vdbox == 0x05 && fresh.vebox == 0x3);
}

void test_minimal() {
  FakeIntelUcGgtt ggtt;
  Reader r{ggtt};
  const UcPlatform mtl = platform(UcPlatformId::MeteorLake, 1270, 1300);
  UcAdsConfig config;
  config.platform = &mtl;
  config.minimal = true;
  config.private_data_size = 0x5000;
  UcAds ads;
  CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::Ok && ads.minimal());
  UcAdsFill fill;
  fill.dist_dbs_populated = 3u << 16;
  CHECK(ads.fill(fill) == UcAdsStatus::Ok);
  const uint64_t a = ads.ggtt();
  // Policies and system info as the GuC finds them.
  CHECK(r.at(a + 0x1004) == a + 0x11DC && r.at(a + 0x1008) == a + 0x123C && r.at(a + 0x1010) == 0);
  CHECK(r.at(a + 0x11DC + 0x40) == 500000 && r.at(a + 0x11DC + 0x44) == 1 && r.at(a + 0x11DC + 0x48) == 15);   // dpc_promote_time, is_valid, max_num_work_items
  bool invalid = true;
  for (uint32_t i = 0; i < 16 * 32; ++i) invalid = invalid && r.byte(a + 0x123C + i) == 32;
  CHECK(invalid);
  bool no_masks = true;
  for (uint32_t c = 0; c < 16; ++c) no_masks = no_masks && r.at(a + 0x123C + 0x200 + 4 * c) == 0;
  CHECK(no_masks);
  CHECK(r.at(a + 0x123C + 0x240 + 8) == 4);   // doorbells per SQIDI
  // Golden contexts: every class at one zeroed page, engine-state size 0.
  const uint32_t page = r.at(a + 0x1014);
  bool same = page != 0 && page % 4096 == 0 && page >= a && page < a + ads.layout().total;
  for (uint32_t c = 0; c < 16; ++c) same = same && r.at(a + 0x1014 + 4 * c) == page && r.at(a + 0x1054 + 4 * c) == 0;
  CHECK(same);
  bool zero_page = true;
  for (uint32_t i = 0; i < 4096; i += 4) zero_page = zero_page && r.at(page + i) == 0;
  CHECK(zero_page);
  // Private data; no lists, no KLVs, no um data, no capture.
  const uint32_t priv = r.at(a + 0x1094);
  CHECK(priv != 0 && priv % 4096 == 0 && priv + 0x5000 <= a + ads.layout().total);
  CHECK(r.at(a + 0x1098) == 0 && r.at(a + 0x11A4) == 0 && r.at(a + 0x11A8) == 0 && r.at(a + 0x11AC) == 0);
  bool no_regsets = true, no_capture = true;
  for (uint32_t i = 0; i < 16 * 32 * 2; ++i) no_regsets = no_regsets && r.at(a + 4 * i) == 0;
  for (uint32_t i = 0; i < 2 * 16 * 2 + 2; ++i) no_capture = no_capture && r.at(a + 0x109C + 4 * i) == 0;
  CHECK(no_regsets && no_capture);
  CHECK(ads.golden_context(0).empty());
  // Refilling rewrites the same content; release forgets the mode.
  CHECK(ads.fill(fill) == UcAdsStatus::Ok && r.at(a + 0x1014 + 4 * 15) == page);
  ads.release();
  CHECK(!ads.minimal() && !ads.created() && ggtt.live() == 0);

  // A minimal configuration that names engines, golden sizes, page faults or steered registers is refused.
  UcAdsEngine engine;
  UcAdsConfig bad = config;
  bad.engines = ArrayView<const UcAdsEngine>(&engine, 1);
  CHECK(ads.create(ggtt, kFloor, kTop, bad) == UcAdsStatus::BadConfig);
  bad = config;
  bad.golden[2] = UcAdsGolden{0x1000, 0};
  CHECK(ads.create(ggtt, kFloor, kTop, bad) == UcAdsStatus::BadConfig);
  bad = config;
  bad.page_faults = true;
  CHECK(ads.create(ggtt, kFloor, kTop, bad) == UcAdsStatus::BadConfig);
  const UcMmioReg steered[] = {{0xE640, uc_reg_steering(3, 1)}};
  bad = config;
  bad.capture_steered = ArrayView<const UcMmioReg>(steered, 1);
  CHECK(ads.create(ggtt, kFloor, kTop, bad) == UcAdsStatus::BadConfig);
  bad = config;
  bad.private_data_size = 65u * 1024 * 1024;
  CHECK(ads.create(ggtt, kFloor, kTop, bad) == UcAdsStatus::BadConfig);
  // Out of GGTT memory: nothing kept.
  ggtt.fail_after(0);
  CHECK(ads.create(ggtt, kFloor, kTop, config) == UcAdsStatus::OutOfMemory && !ads.created() && !ads.minimal());
  ggtt.fail_after(-1);
  CHECK(ggtt.live() == 0 && ggtt.violations().empty());
}

void test_failures() {
  const UcPlatform lnl = platform(UcPlatformId::LunarLake, 2004, 2000);
  UcAdsEngine render;
  render.mmio_base = 0x2000;
  auto make = [&](ArrayView<const UcAdsEngine> engines) {
    UcAdsConfig c;
    c.platform = &lnl;
    c.engines = engines;
    return c;
  };
  FakeIntelUcGgtt ggtt;
  UcAds ads;
  // Nothing to describe.
  UcAdsConfig empty;
  CHECK(ads.create(ggtt, kFloor, kTop, empty) == UcAdsStatus::BadConfig);
  {
    UcAdsConfig c = make(ArrayView<const UcAdsEngine>(&render, 1));
    c.platform = nullptr;
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::BadConfig);
  }
  // Same physical (or logical) instance twice; class or instance out of range.
  UcAdsEngine twice[2] = {render, render};
  twice[1].logical = 1;
  CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(twice, 2))) == UcAdsStatus::BadConfig);
  twice[1].physical = 1, twice[1].logical = 0;
  CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(twice, 2))) == UcAdsStatus::BadConfig);
  UcAdsEngine bad = render;
  bad.guc_class = 7;
  CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&bad, 1))) == UcAdsStatus::BadConfig);
  bad = render;
  bad.physical = 32;
  CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&bad, 1))) == UcAdsStatus::BadConfig);
  // Golden contexts: for a class without engines, register state larger than the image, register state with no image.
  {
    UcAdsConfig c = make(ArrayView<const UcAdsEngine>(&render, 1));
    c.golden[2] = UcAdsGolden{0x1000, 0};
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::BadConfig);
    c.golden[2] = UcAdsGolden{};
    c.golden[0] = UcAdsGolden{0x1000, 0x1001};
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::BadConfig);
    c.golden[0] = UcAdsGolden{0, 0x10};
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::BadConfig);
  }
  // Too many registers.
  {
    std::vector<UcMmioReg> many(kUcAdsMaxRegsPerEngine);
    UcAdsEngine big = render;
    big.registers = ArrayView<const UcMmioReg>(many.data(), many.size());
    CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&big, 1))) == UcAdsStatus::TooManyRegisters);
  }
  CHECK(ggtt.allocations() == 0);
  // Out of memory: the ADS, then the page-fault queues (the ADS is given back).
  {
    UcAdsConfig c = make(ArrayView<const UcAdsEngine>(&render, 1));
    c.page_faults = true;
    ggtt.fail_after(0);
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::OutOfMemory);
    ggtt.fail_after(1);
    CHECK(ads.create(ggtt, kFloor, kTop, c) == UcAdsStatus::OutOfMemory);
    CHECK(ggtt.live() == 0 && !ads.created());
    ggtt.fail_after(-1);
  }
  // A block below the WOPCM is refused.
  {
    FakeIntelUcGgtt low;
    low.below_floor = true;
    CHECK(ads.create(low, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&render, 1))) == UcAdsStatus::OutOfMemory);
    CHECK(low.live() == 0);
  }
  // fill() before create().
  UcAds fresh;
  CHECK(fresh.fill(UcAdsFill{}) == UcAdsStatus::NotCreated);
  // A register given twice with different flags.
  {
    const UcMmioReg conflict[] = {{0x7004, kUcRegMasked}, {0x7004, 0}};
    UcAdsEngine e = render;
    e.registers = ArrayView<const UcMmioReg>(conflict, 2);
    CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&e, 1))) == UcAdsStatus::Ok);
    CHECK(ads.fill(UcAdsFill{}) == UcAdsStatus::BadConfig);
    const UcMmioReg same[] = {{0x7004, kUcRegMasked}, {0x7004, kUcRegMasked}, {0x2080, 0}};
    e.registers = ArrayView<const UcMmioReg>(same, 3);
    CHECK(ads.create(ggtt, kFloor, kTop, make(ArrayView<const UcAdsEngine>(&e, 1))) == UcAdsStatus::Ok);
    CHECK(ads.fill(UcAdsFill{}) == UcAdsStatus::Ok);
    Reader r{ggtt};
    CHECK(r.regset(ads.ggtt(), 0, 0).size() == 4);
  }
  ads.release();
  CHECK(ggtt.live() == 0 && ggtt.violations().empty());
  CHECK(uc_ads_status_name(UcAdsStatus::KlvListTooLong)[0] != '?');
}

}  // namespace

int main() {
  test_minimal();
  test_lunar_lake();
  test_tiger_lake_and_ice_lake();
  test_xe3p_capture();
  test_sysinfo_helpers();
  test_failures();
  if (g_failed) {
    printf("IntelUcAdsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelUcAdsTest: all passed\n");
  return 0;
}
