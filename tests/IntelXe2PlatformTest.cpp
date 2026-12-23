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

// Identification of Xe2/Xe3 devices (Xe2Xe3.md 1.1 to 1.6, 3.1) and spot checks of the generated register header against the main
// document's text (5, 6, 7, 9).
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Registers.hpp"

using namespace hardware::intel_xe2;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t gmd(uint32_t arch, uint32_t release, uint32_t revision) { return (arch << 22) | (release << 14) | revision; }

Xe2PciId pci(uint16_t device) {
  Xe2PciId id{};
  const PciMatch match = match_pci(kIntelVendor, device, 0x03, 0x00, true, &id);
  CHECK(match == PciMatch::Match);
  return id;
}

void test_pci_table() {
  // 1.2: every ID once, counts per platform.
  uint32_t count[static_cast<uint32_t>(Xe2Platform::Count)] = {};
  uint32_t g21 = 0;
  for (const Xe2PciId& id : pci_ids()) {
    ++count[static_cast<uint32_t>(id.platform)];
    g21 += id.subplatform == Xe2Subplatform::BattlemageG21;
    uint32_t seen = 0;
    for (const Xe2PciId& other : pci_ids()) seen += other.device == id.device;
    CHECK(seen == 1);
  }
  CHECK(count[0] == 3);    // LNL
  CHECK(count[1] == 13);   // BMG: 9 G21 + 4 G31
  CHECK(g21 == 9);
  CHECK(count[2] == 13);   // PTL: B080-B087, B08F, B090, B0A0, B0A1, B0B0
  CHECK(count[3] == 2);    // WCL
  CHECK(count[4] == 7);    // NVL-S
  CHECK(count[5] == 9);    // NVL-P
  CHECK(count[6] == 5);    // CRI
  CHECK(pci(0xE20B).subplatform == Xe2Subplatform::BattlemageG21);
  CHECK(pci(0xE220).subplatform == Xe2Subplatform::None);
  CHECK(pci(0xB0B0).platform == Xe2Platform::PantherLake);
  CHECK(pci(0xD75F).platform == Xe2Platform::NovaLakeP);
}

void test_pci_matching() {
  Xe2PciId id{};
  CHECK(match_pci(0x1002, 0x6420, 3, 0, false, &id) == PciMatch::NotIntel);
  CHECK(match_pci(kIntelVendor, 0xE215, 3, 0, false, &id) == PciMatch::UnknownDevice);   // Mesa's extra Battlemage ID
  CHECK(match_pci(kIntelVendor, 0xD744, 3, 0, false, &id) == PciMatch::UnknownDevice);   // the media driver's extra Nova Lake ID
  CHECK(match_pci(kIntelVendor, 0x56A0, 3, 0, false, &id) == PciMatch::UnknownDevice);   // DG2: another unit
  // Integrated and Battlemage: VGA class only.
  CHECK(match_pci(kIntelVendor, 0x6420, 3, 0x80, false, &id) == PciMatch::WrongClass);
  CHECK(match_pci(kIntelVendor, 0xE20B, 0x12, 0, false, &id) == PciMatch::WrongClass);
  CHECK(match_pci(kIntelVendor, 0x6420, 3, 0, false, &id) == PciMatch::Match);
  CHECK(id.platform == Xe2Platform::LunarLake);
  // Crescent Island: any class, but only when forced; Nova Lake P only when forced.
  CHECK(match_pci(kIntelVendor, 0x674C, 0x12, 0x00, false, &id) == PciMatch::NeedsForce);
  CHECK(id.platform == Xe2Platform::CrescentIsland);
  CHECK(match_pci(kIntelVendor, 0x674C, 0x12, 0x00, true, &id) == PciMatch::Match);
  CHECK(match_pci(kIntelVendor, 0xD750, 3, 0, false, &id) == PciMatch::NeedsForce);
  CHECK(match_pci(kIntelVendor, 0xD750, 3, 0, true, &id) == PciMatch::Match);
  CHECK(match_pci(kIntelVendor, 0xD750, 3, 1, true, &id) == PciMatch::WrongClass);
  // A null out pointer is allowed.
  CHECK(match_pci(kIntelVendor, 0xFD80, 3, 0, false, nullptr) == PciMatch::Match);
}

void test_properties() {
  const auto& lnl = platform_properties(Xe2Platform::LunarLake);
  const auto& bmg = platform_properties(Xe2Platform::Battlemage);
  const auto& wcl = platform_properties(Xe2Platform::WildcatLake);
  const auto& nvls = platform_properties(Xe2Platform::NovaLakeS);
  const auto& nvlp = platform_properties(Xe2Platform::NovaLakeP);
  const auto& cri = platform_properties(Xe2Platform::CrescentIsland);
  CHECK(!lnl.discrete && bmg.discrete && cri.discrete && !nvlp.discrete);
  CHECK(lnl.dma_address_bits == 46 && cri.dma_address_bits == 52);
  CHECK(bmg.va_bits == 48 && cri.va_bits == 57);
  CHECK(cri.page_table_levels == 5 && lnl.page_table_levels == 5);
  CHECK(!cri.has_display && bmg.has_display && !cri.has_flat_ccs && lnl.has_flat_ccs);
  CHECK(lnl.fault_vm_needs_scratch && wcl.fault_vm_needs_scratch && !nvls.fault_vm_needs_scratch && !cri.fault_vm_needs_scratch);
  CHECK(!lnl.sriov && bmg.sriov && cri.sriov);
  CHECK(lnl.pxp && !bmg.pxp && wcl.pxp && nvls.pxp && !nvlp.pxp && !cri.pxp);
  CHECK(bmg.pcode_power_and_thermal && cri.pcode_power_and_thermal && !lnl.pcode_power_and_thermal);
  CHECK(bmg.late_binding && !cri.late_binding);
  CHECK(bmg.nvm && bmg.csc_heci && cri.nvm && !cri.csc_heci);
  CHECK(bmg.i2c && cri.i2c && !nvlp.i2c);
  CHECK(bmg.soc_remapper_telemetry && !bmg.soc_remapper_sysctrl && cri.soc_remapper_sysctrl && cri.soc_remapper_telemetry);
  CHECK(cri.sysctrl_ras_mert && !bmg.sysctrl_ras_mert);
  CHECK(nvlp.page_reclaim_hw_assist && nvlp.cached_page_tables && !nvls.cached_page_tables);
  CHECK(nvls.driver_pme_wake && nvlp.driver_pme_wake && !cri.driver_pme_wake);
  CHECK(!lnl.preproduction_detection && bmg.preproduction_detection && cri.preproduction_detection);
  CHECK(lnl.gts_per_tile == 2 && lnl.multi_lrc_video && cri.multi_lrc_video);
  CHECK(platform_name(Xe2Platform::Battlemage)[0] == 'B');
  CHECK(platform_name(Xe2Platform::Count)[0] == 'u');
}

void test_ip_tables() {
  CHECK(graphics_ips().size() == 10);
  CHECK(media_ips().size() == 6);
  CHECK(graphics_ip(2004) != nullptr && graphics_ip(2003) == nullptr && graphics_ip(1270) == nullptr);
  CHECK(graphics_ip(3002) == nullptr);
  const Xe2GraphicsIp* xpc = graphics_ip(3511);
  CHECK(xpc != nullptr && !xpc->has_render && !xpc->access_counters && xpc->multi_queue && xpc->xecore_fuse_words == 4);
  const Xe2GraphicsIp* lpg = graphics_ip(3510);
  CHECK(lpg != nullptr && lpg->has_render && lpg->indirect_ring_state && lpg->uncorrectable_error_reporting);
  CHECK(!graphics_ip(3005)->indirect_ring_state && graphics_ip(3005)->xecore_fuse_words == 3);
  CHECK(media_ip(1301) != nullptr && media_ip(1300) == nullptr && media_ip(3503)->uncorrectable_error_reporting);
  CHECK(!media_ip(3500)->uncorrectable_error_reporting);
}

void test_identify() {
  Xe2Identity id;
  const Xe2PciId lnl = pci(0x64A0);
  CHECK(identify(lnl, 0, gmd(20, 4, 4), gmd(20, 0, 1), &id) == IdentifyStatus::Ok);
  CHECK(id.valid() && id.graphics_version() == 2004 && id.media_version() == 2000);
  CHECK(id.graphics_step.letter() == 'B' && id.graphics_step.digit() == 0);
  CHECK(id.media_step.letter() == 'A' && id.media_step.digit() == 1);
  // The sub-IP flags (13:6) do not take part.
  CHECK(identify(lnl, 0, gmd(20, 4, 0) | (0xFFu << 6), gmd(20, 0, 0), &id) == IdentifyStatus::Ok);
  CHECK(id.graphics_step.revision == 0);

  Xe2Identity untouched;
  untouched.device_id = 0x1234;
  CHECK(identify(lnl, 0, 0xFFFFFFFFu, gmd(20, 0, 0), &untouched) == IdentifyStatus::Dead);
  CHECK(identify(lnl, 0, gmd(20, 4, 0), 0xFFFFFFFFu, &untouched) == IdentifyStatus::Dead);
  CHECK(identify(lnl, 0, 0, gmd(20, 0, 0), &untouched) == IdentifyStatus::BadGmdId);
  CHECK(identify(lnl, 0, gmd(20, 4, 0), 0, &untouched) == IdentifyStatus::BadGmdId);
  CHECK(identify(lnl, 0, gmd(20, 3, 0), gmd(20, 0, 0), &untouched) == IdentifyStatus::UnsupportedGraphics);
  CHECK(identify(lnl, 0, gmd(12, 70, 0), gmd(20, 0, 0), &untouched) == IdentifyStatus::UnsupportedGraphics);
  CHECK(identify(lnl, 0, gmd(20, 4, 0), gmd(13, 0, 0), &untouched) == IdentifyStatus::UnsupportedMedia);
  CHECK(identify(lnl, 0, gmd(20, 4, 0), gmd(20, 200, 0), &untouched) == IdentifyStatus::BadGmdId);   // release > 99
  CHECK(untouched.device_id == 0x1234 && !untouched.valid());
  CHECK(identify_status_name(IdentifyStatus::Dead)[0] != '?');

  // Every (graphics, media) pair of 1.1 is accepted for its platform.
  struct Row { uint16_t device; uint32_t ga, gr, ma, mr; } rows[] = {
      {0xE20B, 20, 1, 13, 1}, {0xE211, 20, 2, 13, 1}, {0xB080, 30, 0, 30, 0}, {0xB090, 30, 1, 30, 0}, {0xFD80, 30, 3, 30, 2},
      {0xD740, 30, 4, 35, 0}, {0xD741, 30, 5, 35, 0}, {0xD750, 35, 10, 35, 0}, {0x674C, 35, 11, 35, 3},
  };
  for (const Row& r : rows) {
    Xe2PciId p{};
    (void)match_pci(kIntelVendor, r.device, 3, 0, true, &p);
    CHECK(identify(p, 0, gmd(r.ga, r.gr, 0), gmd(r.ma, r.mr, 0), &id) == IdentifyStatus::Ok);
    CHECK(id.graphics_version() == r.ga * 100 + r.gr && id.media_version() == r.ma * 100 + r.mr);
  }
}

void test_steppings() {
  CHECK(stepping_value('B', 0) == 4 && kStepC0 == 8);
  CHECK(platform_stepping(Xe2Platform::NovaLakeP, 0) == kStepA0);
  CHECK(platform_stepping(Xe2Platform::NovaLakeP, 4) == kStepB0);
  CHECK(platform_stepping(Xe2Platform::LunarLake, 4) == 0);
  CHECK(shader_stepping(Xe2Platform::LunarLake, 1).stepping == 1 && !shader_stepping(Xe2Platform::LunarLake, 1).release);
  CHECK(shader_stepping(Xe2Platform::Battlemage, 4).stepping == kStepB0);
  CHECK(shader_stepping(Xe2Platform::Battlemage, 2).release);
  CHECK(shader_stepping(Xe2Platform::PantherLake, 1).release);
  CHECK(!shader_stepping(Xe2Platform::PantherLake, 4).release);
  CHECK(!shader_stepping(Xe2Platform::NovaLakeP, 0).release && shader_stepping(Xe2Platform::NovaLakeP, 4).release);
  CHECK(shader_stepping(Xe2Platform::CrescentIsland, 0).release);
  CHECK(stepping_in(3, kStepA0, kStepB0) && !stepping_in(4, kStepA0, kStepB0));
  CHECK(version_in(2001, 2001, 2004) && !version_in(3000, 2001, 2004));
}

void test_display() {
  CHECK(decode_display_version(gmd(20, 0, 0)) == 2000);
  CHECK(decode_display_version(gmd(14, 1, 3)) == 1401);
  CHECK(decode_display_version(0) == 0 && decode_display_version(0xFFFFFFFFu) == 0);
  CHECK(expected_display_version(Xe2Platform::WildcatLake) == 3002);
  CHECK(expected_display_version(Xe2Platform::NovaLakeP) == 3500);
  CHECK(expected_display_version(Xe2Platform::CrescentIsland) == 0);
  CHECK(display_version_known(1401) && !display_version_known(1400));
  CHECK(kDisplayGmdId == 0x510A0);
}

void test_engines() {
  CHECK(engines().size() == kEngineCount);
  for (uint32_t i = 0; i < kEngineCount; ++i) CHECK(static_cast<uint32_t>(engines()[i].id) == i);
  CHECK(engine(EngineId::Rcs0).base == 0x2000 && engine(EngineId::Bcs0).base == 0x22000);
  CHECK(engine(EngineId::Bcs1).base == 0x3E0000 && engine(EngineId::Bcs8).base == 0x3EE000);
  CHECK(engine(EngineId::Ccs3).base == 0x26000 && engine(EngineId::Ccs2).base == 0x1E000);
  CHECK(engine(EngineId::Vcs7).base == 0x1F4000 && engine(EngineId::Vecs3).base == 0x1F8000);
  CHECK(engine(EngineId::Gsccs0).instance == 6 && engine(EngineId::Gsccs0).engine_class == EngineClass::Other);
  CHECK(engine_mmio_base(EngineId::Vcs0) == 0x1C0000 + 0x380000);
  CHECK(engine_mmio_base(EngineId::Gsccs0) == 0x11A000 + 0x380000);
  CHECK(engine_mmio_base(EngineId::Bcs8) == 0x3EE000);
  CHECK(engine(EngineId::Ccs1).domain == hardware::intel_mem::Domain::Render);
  CHECK(engine(EngineId::Bcs3).domain == hardware::intel_mem::Domain::Gt);
  CHECK(engine(EngineId::Vecs2).domain == hardware::intel_mem::Domain::Vebox2);
  // Class numbers of 3.1.
  CHECK(guc_class(EngineClass::Render) == 0 && guc_class(EngineClass::Other) == 5 && guc_class(EngineClass::Compute) == 4);
  uint8_t u = 0xEE;
  CHECK(uapi_class(EngineClass::Copy, &u) && u == 1);
  CHECK(uapi_class(EngineClass::Video, &u) && u == 2);
  CHECK(uapi_class(EngineClass::VideoEnhance, &u) && u == 3);
  CHECK(uapi_class(EngineClass::Compute, &u) && u == 4);
  u = 0xEE;
  CHECK(!uapi_class(EngineClass::Other, &u) && u == 0xEE);
  // Engine lists of the IPs.
  const EngineMask xe2 = graphics_ip_engines(2004);
  CHECK(xe2 == (engine_bit(EngineId::Rcs0) | engine_bit(EngineId::Bcs0) | engine_bit(EngineId::Bcs8) | engine_bit(EngineId::Ccs0) |
                engine_bit(EngineId::Ccs1) | engine_bit(EngineId::Ccs2) | engine_bit(EngineId::Ccs3)));
  CHECK(graphics_ip_engines(3510) == xe2);
  const EngineMask xpc = graphics_ip_engines(3511);
  CHECK((xpc & engine_bit(EngineId::Rcs0)) == 0 && (xpc & engine_bit(EngineId::Bcs0)) == 0 && (xpc & engine_bit(EngineId::Bcs1)) != 0);
  CHECK(__builtin_popcount(xpc) == 12);
  CHECK(graphics_ip_engines(1270) == 0 && media_ip_engines(1300) == 0);
  CHECK(__builtin_popcount(media_ip_engines(1301)) == 13);
}

void test_mesa_and_mem_device() {
  Xe2Identity id;
  CHECK(identify(pci(0xD740), 0, gmd(30, 4, 0), gmd(35, 0, 0), &id) == IdentifyStatus::Ok);
  Xe2MesaView v = mesa_view(id);
  CHECK(v.verx10 == 300 && v.ray_tracing == RayTracing::No && v.compute_threads_capped_32 && !v.native_32x32_multiply);
  CHECK(v.slm_largest_kib == 128 && v.slm_preferred_kib == 192 && v.slm_workaround_kib == 0);
  CHECK(v.prefetch_render_bytes == 4096 && v.prefetch_compute_bytes == 1024 && v.prefetch_other_bytes == 512);
  hardware::intel_mem::IntelMemDevice d = mem_device(id);
  CHECK(d.platform == hardware::intel_mem::Platform::PantherLake && d.graphics_version == 3004 && d.media_version == 3500);

  CHECK(identify(pci(0xD741), 0, gmd(30, 5, 0), gmd(35, 0, 0), &id) == IdentifyStatus::Ok);
  CHECK(mesa_view(id).ray_tracing == RayTracing::Yes);
  CHECK(identify(pci(0xFD81), 0, gmd(30, 3, 0), gmd(30, 2, 0), &id) == IdentifyStatus::Ok);
  CHECK(mesa_view(id).ray_tracing == RayTracing::No);
  CHECK(identify(pci(0xB0A1), 0, gmd(30, 0, 0), gmd(30, 0, 0), &id) == IdentifyStatus::Ok);
  CHECK(mesa_view(id).ray_tracing == RayTracing::NotListed);

  CHECK(identify(pci(0xE20B), 0, gmd(20, 1, 0), gmd(13, 1, 0), &id) == IdentifyStatus::Ok);
  v = mesa_view(id);
  CHECK(v.verx10 == 200 && v.ray_tracing == RayTracing::Yes && !v.compute_threads_capped_32 && v.slm_preferred_kib == 160);
  CHECK(v.slm_workaround_kib == 128);
  d = mem_device(id);
  CHECK(d.platform == hardware::intel_mem::Platform::Battlemage && d.graphics_version == 2001 && d.media_version == 1301);

  CHECK(identify(pci(0xD750), 0, gmd(35, 10, 0), gmd(35, 0, 0), &id) == IdentifyStatus::Ok);
  v = mesa_view(id);
  CHECK(v.verx10 == 350 && v.native_32x32_multiply && v.slm_largest_kib == 0);
  CHECK(mem_device(id).platform == hardware::intel_mem::Platform::Xe3pAndLater);
  CHECK(identify(pci(0x674E), 0, gmd(35, 11, 0), gmd(35, 3, 0), &id) == IdentifyStatus::Ok);
  CHECK(mesa_view(id).ray_tracing == RayTracing::NotListed);
}

void test_generated_registers() {
  // Values the main document states in its own text.
  CHECK(reg::kGmdId == 0xD8C && reg::kGmdIdArchMask.shift == 22 && reg::kGmdIdArchMask.bits == 10);
  CHECK(reg::kGmdIdReleaseMask.shift == 14 && reg::kGmdIdReleaseMask.bits == 8 && reg::kGmdIdRevid.bits == 6);
  CHECK(reg::kPcodeMailbox == 0x138124 && reg::kPcodeData0 == 0x138128 && reg::kPcodeData1 == 0x13812C);
  CHECK(reg::kPcodeScratch == 0x138320 && reg::kPcodeScratchStride == 4 && reg::kBmgPcieCap == 0x138340);
  CHECK(reg::kRpmConfig0 == 0xD00 && reg::kRpmConfig0CrystalClockFreqMask.shift == 3);
  CHECK(reg::kXe2FlatCcsBaseRangeLower == 0x8800 && reg::kXe2FlatCcsBaseRangeUpper == 0x8804);
  CHECK(reg::kSgTileAddrRange == 0x1083A0 && reg::kSgTileAddrRangeStride == 4);
  CHECK(reg::kXehpcL3closMask + 3 * reg::kXehpcL3closMaskStride == 0xB1AC);   // 7.2 step 4: XEHPC_L3CLOS_MASK(3)
  CHECK(reg::kCcsMode == 0x14804 && reg::kRcuMode == 0x14800 && reg::kFuse2 == 0x9120 && reg::kProductionHw == 4);
  CHECK(reg::kGunitGscIntrEnable == 0x190044 && reg::kGunitGscIntrMask == 0x1900F4);
  CHECK(reg::kBdsmMask.mask() == 0xFFFFFFFFFFF00000ull);
  CHECK(reg::engine::kRingTail == 0x30);
  CHECK(reg::kDevErrStatReg + reg::kDevErrStatRegStride == 0x100178);
}

}  // namespace

int main() {
  test_pci_table();
  test_pci_matching();
  test_properties();
  test_ip_tables();
  test_identify();
  test_steppings();
  test_display();
  test_engines();
  test_mesa_and_mem_device();
  test_generated_registers();
  if (g_failed) {
    printf("IntelXe2PlatformTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2PlatformTest: all passed\n");
  return 0;
}
