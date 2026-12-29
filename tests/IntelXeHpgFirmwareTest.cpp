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

// Host test of docs/Hardware/Intel/XeHPG.md 8.2 to 8.4 (IntelXeHpgFirmware.cpp): the GuC unit's platform description for each GT of DG2-G10,
// DG2-G11, ATS-M, Meteor Lake and Arrow Lake; the WOPCM plan and its programming on a register model (written, locked, refused); the
// GUC_CTL_WA word and the ADS workaround KLVs of 8.3 against what the GuC unit builds; the hwconfig table decoded, cross-checked with the
// fuses, applied to the steering groups and to the 3D limits; truncated and bit-flipped tables.
#include <stdio.h>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHwconfig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgFirmware.hpp"

using namespace hardware::intel_xehpg;
namespace uc = hardware::intel_uc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity discrete(uint16_t device, uint8_t revision) {
  XeHpgIdentity id;
  if (identify(device, revision, nullptr, &id) != XeHpgStatus::Ok) printf("identify %04x failed\n", device);
  return id;
}

XeHpgIdentity integrated(uint16_t device, uint32_t release) {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl(release);
  XeHpgIdentity id;
  if (identify(device, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify %04x failed\n", device);
  return id;
}

XeHpgTopology dg2_primary(const XeHpgIdentity& id) {
  FuseRegisters f;
  f.vebox_vdbox = 0x000F00FF;   // VCS0-7, VECS0-3
  f.geometry_dss = 0x0000FFFF;
  f.compute_dss = 0xFFFF0000;   // 32 DSS: four compute engines
  f.eu_enable = 0xFF;           // 16 EUs per DSS
  f.mirror_fuse3 = 0xF;
  XeHpgTopology t;
  if (decode_topology(id, GtKind::Primary, f, false, &t) != XeHpgStatus::Ok) printf("decode_topology failed\n");
  return t;
}

XeHpgTopology mtl_gt(const XeHpgIdentity& id, GtKind gt) {
  FuseRegisters f;
  if (gt == GtKind::Primary) {
    f.geometry_dss = 0xFF;
    f.compute_dss = 0xFF;
    f.eu_enable = 0xFF;
    f.mirror_fuse3 = 0x1;
    f.fuse4 = 1u << 4;
  } else {
    f.vebox_vdbox = 0x00010005;
  }
  XeHpgTopology t;
  if (decode_topology(id, gt, f, false, &t) != XeHpgStatus::Ok) printf("decode_topology failed\n");
  return t;
}

// A hwconfig blob from (key, values...) entries.
struct Blob {
  std::vector<uint8_t> bytes;
  Blob& add(uint32_t key, std::initializer_list<uint32_t> values) {
    put(key);
    put(static_cast<uint32_t>(values.size()));
    for (uint32_t v : values) put(v);
    return *this;
  }
  void put(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

// A DG2-G10-like table (values of the shape 8.4 lists; key 70 / key 1 = 32 / 8 = 4 DSS per group).
Blob dg2_table() {
  namespace k = hwconfig_key;
  Blob b;
  b.add(k::kMaxSlices, {8}).add(k::kMaxDualSubslices, {32}).add(k::kMaxEusPerDss, {16}).add(k::kPixelPipes, {8});
  b.add(k::kL3WaySizeBytes, {65536}).add(k::kL3WaysPerSector, {16}).add(k::kLocalMemoryPageSizes, {0x10000 | 0x1000});
  b.add(k::kThreadsPerEu, {8}).add(k::kVsThreads, {546}).add(k::kGsThreads, {336}).add(k::kHsThreads, {336}).add(k::kDsThreads, {546});
  b.add(k::kPsThreads, {64});
  b.add(k::kRenderEngines, {1}).add(k::kComputeEngines, {4}).add(k::kVideoDecodeEngines, {8}).add(k::kVideoEnhanceEngines, {4});
  b.add(k::kCopyEngines, {1});
  b.add(k::kMinVsUrbEntries, {64}).add(k::kMaxVsUrbEntries, {3832}).add(k::kMinHsUrbEntries, {1}).add(k::kMaxHsUrbEntries, {1548});
  b.add(k::kMinGsUrbEntries, {2}).add(k::kMaxGsUrbEntries, {1548}).add(k::kMinDsUrbEntries, {34}).add(k::kMaxDsUrbEntries, {3576});
  b.add(5, {7, 8, 9});   // a key the driver does not use, with three values
  b.add(k::kRtStacksPerDss, {2048}).add(k::kBindlessSurfaceOffsetBits, {26}).add(k::kContextImageMib, {1});
  b.add(k::kGeometryPipesPerSlice, {4}).add(k::kL3BankKib, {512}).add(k::kSlmPerDss, {128}).add(k::kUrbKibPerSlice, {1024});
  b.add(k::kUrbKibPerL3Bank, {64}).add(k::kMaxSubslices, {32}).add(k::kMaxEusPerSubslice, {16});
  return b;
}

void test_uc_platform() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const XeHpgTopology t = dg2_primary(g10);
  uc::UcPlatform p;
  CHECK(uc_platform(g10, t, &p) == XeHpgStatus::Ok);
  CHECK(p.platform == uc::UcPlatformId::Dg2 && p.graphics_ip == 1255 && p.media_ip == 1255);
  CHECK(p.pci_device == 0x56A0 && p.pci_revision == 8);
  CHECK(p.discrete && !p.media_gt && !p.virtual_function && p.has_render && p.compute_engines == 4 && !p.dg2_g11);
  CHECK(p.graphics_stepping == uc_stepping(g10.graphics_stepping));
  CHECK(uc::uc_hwconfig_available(p));

  // Steppings: A0 0x00, A1 0x01, B0 0x10, C0 0x20, a future one after every real stepping.
  CHECK(uc_stepping(Stepping{Stepping::kA0}) == uc::kSteppingA0 && uc_stepping(Stepping{Stepping::kA1}) == 0x01);
  CHECK(uc_stepping(Stepping{Stepping::kB0}) == uc::kSteppingB0 && uc_stepping(Stepping{Stepping::kB1}) == 0x11);
  CHECK(uc_stepping(Stepping{Stepping::kC0}) == uc::kSteppingC0 && uc_stepping(Stepping{Stepping::kFuture}) == uc::kSteppingUnknown);

  const XeHpgIdentity g11 = discrete(0x5693, 5);
  CHECK(uc_platform(g11, dg2_primary(g11), &p) == XeHpgStatus::Ok && p.dg2_g11);
  // ATS-M is the GuC unit's DG2 platform; the Flex 140 is G11 silicon.
  const XeHpgIdentity atsm75 = discrete(0x56C1, 0);
  CHECK(uc_platform(atsm75, dg2_primary(atsm75), &p) == XeHpgStatus::Ok && p.platform == uc::UcPlatformId::Dg2 && p.dg2_g11);

  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  CHECK(uc_platform(mtl, mtl_gt(mtl, GtKind::Primary), &p) == XeHpgStatus::Ok);
  CHECK(p.platform == uc::UcPlatformId::MeteorLake && p.graphics_ip == 1270 && p.media_ip == 1300 && !p.discrete && !p.media_gt);
  CHECK(p.has_render && p.compute_engines == 1);
  CHECK(uc_platform(mtl, mtl_gt(mtl, GtKind::Media), &p) == XeHpgStatus::Ok);
  CHECK(p.media_gt && !p.has_render && p.compute_engines == 0 && !uc::uc_hwconfig_available(p));
  const XeHpgIdentity arl = integrated(0x7D51, 74);
  CHECK(uc_platform(arl, mtl_gt(arl, GtKind::Primary), &p) == XeHpgStatus::Ok && p.platform == uc::UcPlatformId::ArrowLake && p.graphics_ip == 1274);

  // Refusals: no identity, a media GT on DG2.
  CHECK(uc_platform(XeHpgIdentity{}, t, &p) == XeHpgStatus::BadArgument);
  XeHpgTopology media = t;
  media.gt = GtKind::Media;
  CHECK(uc_platform(g10, media, &p) == XeHpgStatus::BadArgument);
}

void test_wopcm_plan() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const XeHpgTopology t = dg2_primary(g10);
  XeHpgWopcmPlan plan;
  CHECK(plan_wopcm(g10, t, 400 * 1024, 0, &plan) == XeHpgStatus::Ok);
  CHECK(plan.layout.wopcm_size == 4u << 20 && plan.ggtt_floor == 4u << 20 && plan.ggtt_top == 0xfee00000u);
  // 16 KiB reserved head, the GuC part ends below the 36 KiB hardware-context area, and holds the image plus 16 + 8 KiB.
  CHECK(plan.layout.guc_base == 16 * 1024 && !plan.layout.huc_loading_agent);
  CHECK(plan.layout.guc_base + plan.layout.guc_size <= (4u << 20) - 36 * 1024);
  CHECK(plan.layout.guc_size >= 400 * 1024 + 24 * 1024);
  // With a HuC image in the WOPCM the GuC moves above it (16 KiB aligned).
  CHECK(plan_wopcm(g10, t, 400 * 1024, 500 * 1024 + 4, &plan) == XeHpgStatus::Ok);
  CHECK(plan.layout.huc_loading_agent && plan.layout.guc_base % (16 * 1024) == 0 && plan.layout.guc_base >= 500 * 1024 + 4 + 16 * 1024);
  // Too large: the GuC image with its reserves does not fit.
  CHECK(plan_wopcm(g10, t, 4u << 20, 0, &plan) == XeHpgStatus::NoSpace && plan.ggtt_floor == 0);
  CHECK(plan_wopcm(g10, t, 0xFFFFFFFFu, 0, &plan) == XeHpgStatus::NoSpace);
  CHECK(plan_wopcm(g10, t, 400 * 1024, 0xFFFFFFFFu, &plan) == XeHpgStatus::NoSpace);
  // Meteor Lake: both GTs, 4 MiB each.
  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  for (GtKind gt : {GtKind::Primary, GtKind::Media}) {
    CHECK(plan_wopcm(mtl, mtl_gt(mtl, gt), 300 * 1024, 0, &plan) == XeHpgStatus::Ok && plan.ggtt_floor == 4u << 20);
  }
  CHECK(plan_wopcm(XeHpgIdentity{}, t, 1, 0, &plan) == XeHpgStatus::BadArgument);

  // The GuC-addressable GGTT range [WOPCM, 0xfee00000).
  CHECK(guc_addressable(4u << 20, 4096, 4u << 20));
  CHECK(!guc_addressable((4u << 20) - 4096, 4096, 4u << 20));
  CHECK(guc_addressable(0xfee00000u - 4096, 4096, 4u << 20));
  CHECK(!guc_addressable(0xfee00000u - 4096, 8192, 4u << 20));
  CHECK(!guc_addressable(0xfee00000u, 4096, 4u << 20));
  CHECK(!guc_addressable(8u << 20, 0, 4u << 20));
  CHECK(!guc_addressable(8u << 20, ~uint64_t{0}, 4u << 20));   // no wrap-around
}

void test_wopcm_program() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const XeHpgTopology t = dg2_primary(g10);
  XeHpgWopcmPlan plan;
  {
    // Write-once registers that keep what is written.
    drivertest::RegisterModel gt("gt", 1u << 20);
    CHECK(program_wopcm(gt, g10, t, 400 * 1024, 0, &plan) == XeHpgStatus::Ok);
    CHECK(!plan.layout.was_locked && plan.ggtt_floor == 4u << 20);
    CHECK(gt.peek(uc::reg::kGucWopcmSize) == (plan.layout.guc_size | 1u));
    CHECK(gt.peek(uc::reg::kDmaGucWopcmOffset) == (plan.layout.guc_base | 1u));
    // A second call finds the layout locked and takes it.
    XeHpgWopcmPlan again;
    CHECK(program_wopcm(gt, g10, t, 400 * 1024, 0, &again) == XeHpgStatus::Ok);
    CHECK(again.layout.was_locked && again.layout.guc_base == plan.layout.guc_base && again.layout.guc_size == plan.layout.guc_size);
    // A locked layout too small for a bigger image.
    CHECK(program_wopcm(gt, g10, t, (4u << 20) - 40 * 1024, 0, &again) == XeHpgStatus::NoSpace);
  }
  {
    // GUC_WOPCM_SIZE that does not take the write.
    drivertest::RegisterModel gt("gt", 1u << 20);
    gt.define(uc::reg::kGucWopcmSize).read_only();
    CHECK(program_wopcm(gt, g10, t, 400 * 1024, 0, &plan) == XeHpgStatus::Invalid && plan.ggtt_floor == 0);
  }
  {
    // DMA_GUC_WOPCM_OFFSET that does not take the write.
    drivertest::RegisterModel gt("gt", 1u << 20);
    gt.define(uc::reg::kDmaGucWopcmOffset).read_only();
    CHECK(program_wopcm(gt, g10, t, 400 * 1024, 0, &plan) == XeHpgStatus::Invalid);
  }
  {
    // A device that does not answer: both registers read all-ones ("locked" and "valid") with a layout that fails the rules.
    drivertest::RegisterModel gt("gt", 1u << 20);
    gt.set_dead(true);
    CHECK(program_wopcm(gt, g10, t, 400 * 1024, 0, &plan) == XeHpgStatus::NoSpace);
  }
  {
    // Nothing written for an identity that was never filled.
    drivertest::RegisterModel gt("gt", 1u << 20);
    CHECK(program_wopcm(gt, XeHpgIdentity{}, t, 400 * 1024, 0, &plan) == XeHpgStatus::BadArgument);
    CHECK(gt.peek(uc::reg::kGucWopcmSize) == 0);
  }
}

void check_parameters(const char* what, const XeHpgIdentity& id, const XeHpgTopology& t, const uc::UcVersion& guc, uint32_t wa,
                      std::initializer_list<uint16_t> klvs) {
  CHECK(expected_guc_wa_flags(id, t) == wa);
  const XeHpgGucKlvKeys keys = expected_guc_klvs(id, t, guc);
  CHECK(keys.count == klvs.size());
  uint32_t i = 0;
  for (uint16_t k : klvs) {
    CHECK(i < keys.count && keys.key[i] == k);
    ++i;
  }
  XeHpgGucParameterCheck check;
  const XeHpgStatus s = check_guc_parameters(id, t, guc, &check);
  if (s != XeHpgStatus::Ok) {
    printf("  %s: expected WA %#x, built %#x; KLVs expected %u, built %u:", what, check.expected_wa, check.built_wa, check.expected_klvs.count,
           check.built_klvs.count);
    for (uint32_t n = 0; n < check.built_klvs.count; ++n) printf(" %#x", check.built_klvs.key[n]);
    printf("\n");
  }
  CHECK(s == XeHpgStatus::Ok && check.matches());
}

void test_guc_parameters() {
  const uc::UcVersion old_guc{70, 40, 0, 0}, guc{70, 53, 0, 0};
  constexpr uint32_t kDg2 = kGucWaDualQueue | kGucWaPreParser | kGucWaHoldCcsSwitchout | kGucWaEnableTscCheckOnRc6;
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  check_parameters("DG2-G10", g10, dg2_primary(g10), guc, kDg2, {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
  check_parameters("DG2-G10 old GuC", g10, dg2_primary(g10), old_guc, kDg2, {kGucKlvBlockInterruptsWhenMgsrBlocked});
  const XeHpgIdentity g11 = discrete(0x5693, 5);
  check_parameters("DG2-G11", g11, dg2_primary(g11), guc, kDg2 | kGucWaContextIsolation,
                   {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
  const XeHpgIdentity atsm150 = discrete(0x56C0, 0);
  check_parameters("ATS-M150", atsm150, dg2_primary(atsm150), guc, kDg2,
                   {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
  const XeHpgIdentity atsm75 = discrete(0x56C1, 0);
  check_parameters("ATS-M75", atsm75, dg2_primary(atsm75), guc, kDg2 | kGucWaContextIsolation,
                   {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
  for (uint16_t device : {uint16_t{0x7D55}, uint16_t{0x7D51}}) {
    const XeHpgIdentity id = integrated(device, device == 0x7D51 ? 74 : 70);
    // Primary GT: a compute engine on 12.70+ (dual queue), the TSC check; the media GT: the TSC check by its media 13.00.
    check_parameters("Meteor/Arrow Lake primary", id, mtl_gt(id, GtKind::Primary), guc, kGucWaDualQueue | kGucWaEnableTscCheckOnRc6,
                     {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
    check_parameters("Meteor/Arrow Lake media", id, mtl_gt(id, GtKind::Media), guc, kGucWaEnableTscCheckOnRc6,
                     {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
    check_parameters("Meteor/Arrow Lake media old GuC", id, mtl_gt(id, GtKind::Media), old_guc, kGucWaEnableTscCheckOnRc6,
                     {kGucKlvBlockInterruptsWhenMgsrBlocked});
  }
  // A primary GT without compute engines on 12.70: no dual queue.
  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  XeHpgTopology no_ccs = mtl_gt(mtl, GtKind::Primary);
  no_ccs.engines.compute = 0;
  check_parameters("Meteor Lake without CCS", mtl, no_ccs, guc, kGucWaEnableTscCheckOnRc6,
                   {kGucKlvBlockInterruptsWhenMgsrBlocked, kGucKlvResetBbStackPtrOnVfSwitch});
  // A difference is reported with both sides.
  XeHpgGucParameterCheck c;
  c.expected_wa = 1;
  c.built_wa = 1;
  CHECK(c.matches());
  c.built_klvs.count = 1;
  CHECK(!c.matches());
  c = XeHpgGucParameterCheck{};
  c.klv_list_overflow = true;
  CHECK(!c.matches());
  // Refused inputs.
  CHECK(check_guc_parameters(XeHpgIdentity{}, no_ccs, guc, &c) == XeHpgStatus::BadArgument);
  CHECK(expected_guc_wa_flags(XeHpgIdentity{}, no_ccs) == 0 && expected_guc_klvs(XeHpgIdentity{}, no_ccs, guc).count == 0);
}

void test_hwconfig_decode() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const Blob b = dg2_table();
  XeHpgHwconfig h;
  CHECK(decode_hwconfig(g10, b.view(), &h) == XeHpgStatus::Ok && h.present);
  CHECK(h.max_slices == 8 && h.max_dual_subslices == 32 && h.max_eus_per_dss == 16 && h.pixel_pipes == 8);
  CHECK(h.l3_way_size_bytes == 65536 && h.l3_ways_per_sector == 16 && h.local_memory_page_sizes == 0x11000);
  CHECK(h.threads_per_eu == 8 && h.vs_threads == 546 && h.gs_threads == 336 && h.hs_threads == 336 && h.ds_threads == 546 && h.ps_threads == 64);
  CHECK(h.render_engines == 1 && h.compute_engines == 4 && h.video_decode_engines == 8 && h.video_enhance_engines == 4 && h.copy_engines == 1);
  CHECK(h.min_vs_urb == 64 && h.max_vs_urb == 3832 && h.min_hs_urb == 1 && h.max_hs_urb == 1548);
  CHECK(h.min_gs_urb == 2 && h.max_gs_urb == 1548 && h.min_ds_urb == 34 && h.max_ds_urb == 3576);
  CHECK(h.rt_stacks_per_dss == 2048 && h.bindless_surface_offset_bits == 26 && h.context_image_mib == 1 && h.geometry_pipes_per_slice == 4);
  CHECK(h.l3_bank_kib == 512 && h.slm_per_dss == 128 && h.urb_kib_per_slice == 1024 && h.urb_kib_per_l3_bank == 64);
  CHECK(h.max_subslices == 32 && h.max_eus_per_subslice == 16 && !h.gs_threads_ignored);

  // Empty: present false, all zero.
  CHECK(decode_hwconfig(g10, ConstByteView(), &h) == XeHpgStatus::Ok && !h.present && h.max_slices == 0);
  // Duplicate key: the first entry counts. A key with no value stays 0.
  Blob dup;
  dup.add(hwconfig_key::kMaxSlices, {2}).add(hwconfig_key::kMaxSlices, {9}).add(hwconfig_key::kPixelPipes, {});
  CHECK(decode_hwconfig(g10, dup.view(), &h) == XeHpgStatus::Ok && h.max_slices == 2 && h.pixel_pipes == 0);
  // Meteor Lake: the GS thread count is ignored (Wa_18040209780).
  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  CHECK(decode_hwconfig(mtl, b.view(), &h) == XeHpgStatus::Ok && h.gs_threads_ignored);
  CHECK(decode_hwconfig(XeHpgIdentity{}, b.view(), &h) == XeHpgStatus::BadArgument);
}

void test_hwconfig_truncation_and_flips() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const Blob b = dg2_table();
  // Entry boundaries of the blob.
  std::vector<size_t> boundaries{0};
  for (size_t at = 0; at < b.bytes.size();) {
    const uint32_t n = b.bytes[at + 4] | (b.bytes[at + 5] << 8) | (b.bytes[at + 6] << 16) | (uint32_t{b.bytes[at + 7]} << 24);
    at += 8 + 4 * n;
    boundaries.push_back(at);
  }
  // Every cut: valid exactly at an entry boundary, Invalid (and nothing decoded) anywhere else.
  for (size_t cut = 0; cut <= b.bytes.size(); ++cut) {
    XeHpgHwconfig h;
    h.max_slices = 77;
    const XeHpgStatus s = decode_hwconfig(g10, ConstByteView(b.bytes.data(), cut), &h);
    bool at_boundary = false;
    for (size_t x : boundaries) at_boundary |= x == cut;
    CHECK(s == (at_boundary ? XeHpgStatus::Ok : XeHpgStatus::Invalid));
    if (s != XeHpgStatus::Ok) CHECK(!h.present && h.max_slices == 0);
  }
  // Every bit of the blob flipped: either a table that walks or Invalid; never a read outside it (ASan).
  uint32_t ok = 0, invalid = 0;
  for (size_t bit = 0; bit < b.bytes.size() * 8; ++bit) {
    std::vector<uint8_t> copy = b.bytes;
    copy[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    XeHpgHwconfig h;
    const XeHpgStatus s = decode_hwconfig(g10, ConstByteView(copy.data(), copy.size()), &h);
    CHECK(s == XeHpgStatus::Ok || s == XeHpgStatus::Invalid);
    ok += s == XeHpgStatus::Ok;
    invalid += s == XeHpgStatus::Invalid;
    if (s == XeHpgStatus::Ok) {
      XeHpgHwconfigCheck c;
      const XeHpgStatus cs = check_hwconfig(h, dg2_primary(g10), &c);
      CHECK(cs == XeHpgStatus::Ok || cs == XeHpgStatus::Invalid);
    }
  }
  CHECK(ok > 0 && invalid > 0);
  // A length word that would run far past the end.
  Blob huge;
  huge.put(1);
  huge.put(0x40000000);
  huge.put(8);
  XeHpgHwconfig h;
  CHECK(decode_hwconfig(g10, huge.view(), &h) == XeHpgStatus::Invalid);
}

void test_hwconfig_check() {
  namespace k = hwconfig_key;
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  const XeHpgTopology t = dg2_primary(g10);
  XeHpgHwconfig h;
  CHECK(decode_hwconfig(g10, dg2_table().view(), &h) == XeHpgStatus::Ok);
  XeHpgHwconfigCheck c;
  CHECK(check_hwconfig(h, t, &c) == XeHpgStatus::Ok && c.checked == 9 && c.mismatch_key == 0);

  // Each maximum one below the fused count fails with that key.
  struct Case {
    uint32_t XeHpgHwconfig::*field;
    uint32_t value, key, fused;
  };
  const Case cases[] = {
      {&XeHpgHwconfig::max_subslices, 31, k::kMaxSubslices, 32},
      {&XeHpgHwconfig::max_eus_per_subslice, 15, k::kMaxEusPerSubslice, 16},
      {&XeHpgHwconfig::render_engines, 0, 0, 0},   // not given: not checked
      {&XeHpgHwconfig::compute_engines, 3, k::kComputeEngines, 4},
      {&XeHpgHwconfig::video_decode_engines, 7, k::kVideoDecodeEngines, 8},
      {&XeHpgHwconfig::video_enhance_engines, 3, k::kVideoEnhanceEngines, 4},
  };
  for (const Case& cs : cases) {
    XeHpgHwconfig bad = h;
    bad.*cs.field = cs.value;
    const XeHpgStatus s = check_hwconfig(bad, t, &c);
    if (cs.key == 0) {
      CHECK(s == XeHpgStatus::Ok && c.checked == 8);
    } else {
      CHECK(s == XeHpgStatus::Invalid && c.mismatch_key == cs.key && c.table_value == cs.value && c.fused_value == cs.fused);
    }
  }
  // Without key 70 / key 71 the dual-subslice and EU keys 2 / 3 are used.
  XeHpgHwconfig older = h;
  older.max_subslices = 0;
  older.max_eus_per_subslice = 0;
  older.max_dual_subslices = 16;
  CHECK(check_hwconfig(older, t, &c) == XeHpgStatus::Invalid && c.mismatch_key == k::kMaxDualSubslices && c.fused_value == 32);
  older.max_dual_subslices = 32;
  older.max_eus_per_dss = 8;
  CHECK(check_hwconfig(older, t, &c) == XeHpgStatus::Invalid && c.mismatch_key == k::kMaxEusPerDss);
  // A live DSS beyond the slices the table counts: 4 slices of 8 DSS hold DSS 0-31, 2 slices of 16 too, but 4 slices of 4 only 0-15.
  XeHpgHwconfig slices = h;
  slices.max_slices = 4;
  slices.max_subslices = 32;
  CHECK(check_hwconfig(slices, t, &c) == XeHpgStatus::Ok);
  XeHpgTopology sparse = t;
  sparse.geometry_dss = 0x1;
  sparse.compute_dss = 0x00010000;   // DSS 0 and 16 only
  sparse.dss_count = 2;
  slices.max_subslices = 16;          // 4 slices of 4: DSS 16 is in a fifth slice
  CHECK(check_hwconfig(slices, sparse, &c) == XeHpgStatus::Invalid && c.mismatch_key == k::kMaxSlices && c.table_value == 4 &&
        c.fused_value == 5);
  // An L3 bank size with every bank fused off.
  XeHpgTopology no_l3 = t;
  no_l3.l3_bank_mask = 0;
  CHECK(check_hwconfig(h, no_l3, &c) == XeHpgStatus::Invalid && c.mismatch_key == k::kL3BankKib);
  // Refusals: no table, the media GT.
  CHECK(check_hwconfig(XeHpgHwconfig{}, t, &c) == XeHpgStatus::BadArgument);
  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  CHECK(check_hwconfig(h, mtl_gt(mtl, GtKind::Media), &c) == XeHpgStatus::BadArgument);
  // Meteor Lake's primary GT against a table of its shape.
  Blob mt;
  mt.add(k::kMaxSlices, {2}).add(k::kMaxSubslices, {8}).add(k::kMaxEusPerSubslice, {16}).add(k::kComputeEngines, {1}).add(k::kCopyEngines, {1});
  XeHpgHwconfig mh;
  CHECK(decode_hwconfig(mtl, mt.view(), &mh) == XeHpgStatus::Ok);
  CHECK(check_hwconfig(mh, mtl_gt(mtl, GtKind::Primary), &c) == XeHpgStatus::Ok && c.checked == 5);
}

void test_hwconfig_apply_and_limits() {
  const XeHpgIdentity g10 = discrete(0x56A0, 8);
  XeHpgTopology t = dg2_primary(g10);
  XeHpgHwconfig h;
  CHECK(decode_hwconfig(g10, dg2_table().view(), &h) == XeHpgStatus::Ok);
  t.dss_per_group = 0;
  apply_hwconfig(h, &t);
  CHECK(t.dss_per_group == 4);   // 32 / 8
  h.max_slices = 2;
  apply_hwconfig(h, &t);
  CHECK(t.dss_per_group == 16);
  h.max_slices = 3;              // does not divide: left as it was
  apply_hwconfig(h, &t);
  CHECK(t.dss_per_group == 16);
  apply_hwconfig(XeHpgHwconfig{}, &t);
  CHECK(t.dss_per_group == 16);

  CHECK(decode_hwconfig(g10, dg2_table().view(), &h) == XeHpgStatus::Ok);
  const XeHpgLimits3d l = limits_3d(g10, h);
  CHECK(l.vs_threads == 546 && l.hs_threads == 336 && l.ds_threads == 546 && l.gs_threads == 336);
  CHECK(l.threads_per_eu == 8 && l.eus_per_dss == 16 && l.urb_kib_per_slice == 1024);
  CHECK(l.min_vs_urb == 64 && l.max_vs_urb == 3832 && l.min_hs_urb == 1 && l.max_hs_urb == 1548 && l.min_ds_urb == 34 && l.max_ds_urb == 3576);
  CHECK(l.min_gs_urb == 2 && l.max_gs_urb == 1548);
  // Without a table: the Mesa limits of 1.4.
  const XeHpgLimits3d d = limits_3d(g10, XeHpgHwconfig{});
  CHECK(d.vs_threads == XeHpgLimits::kMaxThreadsVs && d.gs_threads == XeHpgLimits::kMaxThreadsGs && d.urb_kib_per_slice == 768);
  CHECK(d.min_hs_urb == 0 && d.max_vs_urb == XeHpgLimits::kMaxUrbVs && d.eus_per_dss == 16 && d.threads_per_eu == 8);
  // Meteor Lake: 312 GS threads with or without a table.
  const XeHpgIdentity mtl = integrated(0x7D55, 70);
  XeHpgHwconfig mh;
  CHECK(decode_hwconfig(mtl, dg2_table().view(), &mh) == XeHpgStatus::Ok);
  CHECK(limits_3d(mtl, mh).gs_threads == kMtlMaxGsThreads && limits_3d(mtl, XeHpgHwconfig{}).gs_threads == kMtlMaxGsThreads);
  CHECK(limits_3d(mtl, mh).vs_threads == 546);
}

}  // namespace

int main() {
  test_uc_platform();
  test_wopcm_plan();
  test_wopcm_program();
  test_guc_parameters();
  test_hwconfig_decode();
  test_hwconfig_truncation_and_flips();
  test_hwconfig_check();
  test_hwconfig_apply_and_limits();
  if (g_failed) {
    printf("IntelXeHpgFirmwareTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgFirmwareTest: all passed\n");
  return 0;
}
