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

// Host test of the amdgpu core's address-space rules (AmdgpuCore.md 4.3 and 9): addressing limits, PCIe atomics and the compute firmware
// thresholds, MC window placement (each GART policy, XGMI, PDB0, AGP, errors), the pre-OS reservation, MC-to-bus and the VA hole, the
// page-table geometry with translate-further, PTE/PDE encodings and the MTYPE choice of each generation, the PRT/no-retry/retry entries,
// the XGMI PDB0, retry-fault and TMZ defaults, reserved VA and the VMID partition. Every expected value is worked out by hand from the
// document in the comment beside it.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

IpVersion gc(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

void test_generation_and_profile() {
  CHECK(gmc_generation(Family::kSi, IpVersion{}) == GmcGeneration::kGmc6);
  CHECK(gmc_generation(Family::kCik, IpVersion{}) == GmcGeneration::kGmc7);
  CHECK(gmc_generation(Family::kVi, IpVersion{}) == GmcGeneration::kGmc8);
  CHECK(gmc_generation(Family::kAi, gc(9, 0, 1)) == GmcGeneration::kGc9);
  CHECK(gmc_generation(Family::kNv, gc(10, 1, 10)) == GmcGeneration::kGc10);
  CHECK(gmc_generation(Family::kGc11_0_0, gc(11, 0, 0)) == GmcGeneration::kGc11);
  CHECK(gmc_generation(Family::kGc12_0_0, gc(12, 0, 1)) == GmcGeneration::kGc12_0);
  CHECK(gmc_generation(Family::kUnknown, gc(12, 1, 0)) == GmcGeneration::kGc12_1);
  CHECK(gmc_generation(Family::kUnknown, gc(13, 0, 0)) == GmcGeneration::kUnknown);

  AddressingProfile p;
  CHECK(addressing_profile(GmcGeneration::kGmc6, IpVersion{}, &p) && p.dma_mask_bits == 40 && p.va_bits == 40);
  CHECK(addressing_profile(GmcGeneration::kGc9, gc(9, 0, 1), &p) && p.dma_mask_bits == 44 && p.mc_bits == 48 && p.va_bits == 48);
  CHECK(addressing_profile(GmcGeneration::kGc9, gc(9, 4, 1), &p) && p.dma_mask_bits == 44);
  CHECK(addressing_profile(GmcGeneration::kGc9, gc(9, 4, 2), &p) && p.dma_mask_bits == 48);
  CHECK(addressing_profile(GmcGeneration::kGc9, gc(9, 5, 0), &p) && p.dma_mask_bits == 48);
  CHECK(addressing_profile(GmcGeneration::kGc10, gc(10, 3, 0), &p) && p.dma_mask_bits == 44);
  CHECK(addressing_profile(GmcGeneration::kGc11, gc(11, 5, 1), &p) && p.dma_mask_bits == 44 && p.pte_address_mask == 0x0000FFFFFFFFF000ull);
  CHECK(addressing_profile(GmcGeneration::kGc12_0, gc(12, 0, 0), &p) && p.dma_mask_bits == 44);
  CHECK(addressing_profile(GmcGeneration::kGc12_1, gc(12, 1, 0), &p) && p.dma_mask_bits == 52 && p.mc_bits == 57 && p.va_bits == 57 &&
        p.pte_address_mask == 0x000FFFFFFFFFF000ull);
  CHECK(!addressing_profile(GmcGeneration::kUnknown, IpVersion{}, &p));
}

void test_atomics() {
  AtomicsDevice dgpu;
  dgpu.family = Family::kNv;
  dgpu.gc = gc(10, 1, 10);
  AtomicsPlan plan = pcie_atomics_plan(dgpu);
  CHECK(plan.request && !plan.assumed_supported);
  CHECK(pcie_atomics_supported(plan, true) && !pcie_atomics_supported(plan, false));

  AtomicsDevice vf = dgpu;
  vf.virtual_function = true;
  plan = pcie_atomics_plan(vf);
  CHECK(!plan.request && !plan.assumed_supported && !pcie_atomics_supported(plan, true));

  AtomicsDevice apu;
  apu.family = Family::kRv;
  apu.gc = gc(9, 1, 0);
  apu.apu = true;
  plan = pcie_atomics_plan(apu);
  CHECK(!plan.request && plan.assumed_supported);
  apu.gc = gc(9, 0, 0);   // not above 9.0.0: the request is made
  CHECK(pcie_atomics_plan(apu).request);

  AtomicsDevice xgmi;
  xgmi.gc = gc(12, 1, 0);
  xgmi.xgmi_cpu_attached = true;
  CHECK(pcie_atomics_plan(xgmi).assumed_supported);
  xgmi.xgmi_cpu_attached = false;
  CHECK(pcie_atomics_plan(xgmi).request);

  AtomicsDevice hawaii;
  hawaii.family = Family::kCik;
  hawaii.chip = Chip::kHawaii;
  AtomicsLinkFlags links = atomics_link_flags(hawaii, true, true, true, false);
  CHECK(links.gpu_link_no_atomics && !links.cpu_link_no_atomics);
  links = atomics_link_flags(dgpu, true, false, false, false);
  CHECK(!links.gpu_link_no_atomics && links.cpu_link_no_atomics);
  links = atomics_link_flags(dgpu, false, false, true, false);
  CHECK(links.gpu_link_no_atomics && !links.cpu_link_no_atomics);
  links = atomics_link_flags(hawaii, false, false, false, true);   // XGMI: always atomics
  CHECK(!links.gpu_link_no_atomics && !links.cpu_link_no_atomics);

  CHECK(!compute_needs_atomics(hawaii));
  AtomicsDevice tonga;
  tonga.family = Family::kVi;
  tonga.chip = Chip::kTonga;
  CHECK(compute_needs_atomics(tonga));
  tonga.virtual_function = true;
  CHECK(!compute_needs_atomics(tonga));
  tonga.virtual_function = false;
  AtomicsDevice vega;
  vega.family = Family::kAi;
  vega.gc = gc(9, 0, 1);
  CHECK(!compute_needs_atomics(vega));
  vega.gc = gc(10, 1, 0);
  CHECK(!compute_needs_atomics(vega));
  CHECK(compute_needs_atomics(dgpu));   // 10.1.10 >= 10.1.1

  CHECK(mec_atomics_free_version(gc(10, 1, 10), false).value() == 145);
  CHECK(mec_atomics_free_version(gc(10, 1, 1), false).value() == 145);
  CHECK(mec_atomics_free_version(gc(10, 3, 0), false).value() == 92);
  CHECK(mec_atomics_free_version(gc(10, 3, 5), false).value() == 92);
  CHECK(mec_atomics_free_version(gc(10, 3, 6), false).value() == 14);
  CHECK(mec_atomics_free_version(gc(10, 3, 7), false).value() == 3);
  CHECK(mec_atomics_free_version(gc(11, 0, 0), true).value() == 509);
  CHECK(!mec_atomics_free_version(gc(11, 0, 0), false).has_value());
  CHECK(mec_atomics_free_version(gc(12, 0, 1), false).value() == 2090);
  CHECK(!mec_atomics_free_version(gc(13, 0, 0), true).has_value());
  CHECK(!mec_atomics_free_version(gc(10, 1, 0), false).has_value());

  CHECK(!compute_offered(dgpu, false, 144, false));
  CHECK(compute_offered(dgpu, false, 145, false));
  CHECK(compute_offered(dgpu, true, 0, false));
  CHECK(!compute_offered(tonga, false, 9999, false));
  CHECK(compute_offered(hawaii, false, 0, false));
  AtomicsDevice gfx11;
  gfx11.family = Family::kGc11_0_0;
  gfx11.gc = gc(11, 0, 0);
  CHECK(!compute_offered(gfx11, false, 100000, false));   // F32 firmware: never
  CHECK(compute_offered(gfx11, false, 509, true));
}

McLayoutInput layout_input(GmcGeneration generation, IpVersion version, uint64_t fb_base, uint64_t vram, uint64_t gart) {
  McLayoutInput in;
  in.generation = generation;
  in.gc = version;
  in.fb_location_base = fb_base;
  in.vram_bytes = vram;
  in.gart_bytes = gart;
  return in;
}

void test_mc_placement() {
  CHECK(gart_placement(GmcGeneration::kGc11) == GartPlacement::kHigh);
  CHECK(gart_placement(GmcGeneration::kGmc6) == GartPlacement::kLow);
  CHECK(gart_placement(GmcGeneration::kGc12_0) == GartPlacement::kLow);
  CHECK(gart_placement(GmcGeneration::kGc12_1) == GartPlacement::kLow);
  CHECK(gart_placement(GmcGeneration::kGmc7) == GartPlacement::kBestFit);
  CHECK(gart_placement(GmcGeneration::kGmc8) == GartPlacement::kBestFit);
  CHECK(gart_placement(GmcGeneration::kGc9) == GartPlacement::kBestFit);
  CHECK(gart_placement(GmcGeneration::kGc10) == GartPlacement::kBestFit);

  CHECK(default_gart_bytes(GmcGeneration::kGc9, gc(9, 1, 0)).value() == kGiB);
  CHECK(default_gart_bytes(GmcGeneration::kGc10, gc(10, 3, 7)).value() == kGiB);
  CHECK(default_gart_bytes(GmcGeneration::kGc10, gc(10, 3, 0)).value() == 512 * kMiB);
  CHECK(default_gart_bytes(GmcGeneration::kGc11, gc(11, 5, 1)).value() == 512 * kMiB);
  CHECK(!default_gart_bytes(GmcGeneration::kGmc8, IpVersion{}).has_value());

  McLayout l;
  // GC 11 ("high"): max_mc = 0x7FFFFFFFFFFF; start = max_mc - 512 MiB + 1 = 0x7FFFE0000000, rounded down to 4 GiB = 0x7FFF00000000.
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc11, gc(11, 0, 0), 0x8000000000ull, 16 * kGiB, 512 * kMiB), &l) == McLayoutError::kNone);
  CHECK(l.max_mc == 0x7FFFFFFFFFFFull);
  CHECK(l.vram_start == 0x8000000000ull && l.vram_end == 0x83FFFFFFFFull);
  CHECK(l.gart_start == 0x7FFF00000000ull && l.gart_end == 0x7FFF1FFFFFFFull && l.gart_bytes == 512 * kMiB);
  CHECK(!l.agp_enabled() && l.agp_start == kAgpDisabledStart && l.agp_end == 0);
  // GC 10 ("best fit"): 512 GiB below VRAM, the smaller gap, and it fits: GART at 0.
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc10, gc(10, 1, 10), 0x8000000000ull, 16 * kGiB, 512 * kMiB), &l) == McLayoutError::kNone);
  CHECK(l.gart_start == 0 && l.gart_end == 0x1FFFFFFFull);
  // VRAM at 0: nothing below, so "high".
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc10, gc(10, 3, 1), 0, 2 * kGiB, kGiB), &l) == McLayoutError::kNone);
  CHECK(l.gart_start == 0x7FFF00000000ull && l.gart_end == 0x7FFF3FFFFFFFull);
  // GC 12 ("low"): fits below VRAM -> 0; VRAM at 0 -> align_up(fb_end, 4 GiB) = 0x200000000.
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc12_0, gc(12, 0, 0), 0x8000000000ull, 16 * kGiB, 512 * kMiB), &l) == McLayoutError::kNone);
  CHECK(l.gart_start == 0);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc12_0, gc(12, 0, 0), 0, 8 * kGiB, 512 * kMiB), &l) == McLayoutError::kNone);
  CHECK(l.gart_start == 0x200000000ull && l.gart_end == 0x21FFFFFFFull);
  // GMC 6: a 40-bit MC; VRAM 2 GiB at 0 -> GART at 4 GiB.
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGmc6, IpVersion{}, 0, 2 * kGiB, 512 * kMiB), &l) == McLayoutError::kNone);
  CHECK(l.max_mc == 0xFFFFFFFFFFull && l.gart_start == 0x100000000ull);
  // The size limit: 256 MiB below VRAM, 4 GiB above it. A 1 GiB GART goes "high"; an 8 GiB one is cut to 4 GiB.
  const uint64_t big = 0x7FFF00000000ull - 0x10000000ull;
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc10, gc(10, 1, 10), 0x10000000ull, big, kGiB), &l) == McLayoutError::kNone);
  CHECK(l.vram_end == 0x7FFEFFFFFFFFull && l.gart_start == 0x7FFF00000000ull && l.gart_bytes == kGiB);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc10, gc(10, 1, 10), 0x10000000ull, big, 8 * kGiB), &l) == McLayoutError::kNone);
  CHECK(l.gart_bytes == 4 * kGiB && l.gart_start == 0x7FFF00000000ull && l.gart_end == 0x7FFFFFFFFFFFull);
  // XGMI hive without PDB0: node 2 of a hive with 32 GiB segments.
  McLayoutInput hive = layout_input(GmcGeneration::kGc9, gc(9, 4, 0), 0x8000000000ull, 32 * kGiB, 512 * kMiB);
  hive.xgmi_physical_node = 2;
  hive.xgmi_node_count = 4;
  hive.xgmi_node_segment_bytes = 32 * kGiB;
  CHECK(place_mc_windows(hive, &l) == McLayoutError::kNone);
  CHECK(l.vram_start == 0x8000000000ull + 64 * kGiB);
  // PDB0: node 1 of 4 with 64 GiB segments: VRAM at 64 GiB; GART at the hive's end (256 GiB) rounded up to 8 GiB.
  McLayoutInput pdb0 = layout_input(GmcGeneration::kGc9, gc(9, 4, 3), 0x1234000000ull, 64 * kGiB, 512 * kMiB);
  pdb0.pdb0 = true;
  pdb0.xgmi_physical_node = 1;
  pdb0.xgmi_node_count = 4;
  pdb0.xgmi_node_segment_bytes = 64 * kGiB;
  CHECK(place_mc_windows(pdb0, &l) == McLayoutError::kNone);
  CHECK(l.vram_start == 64 * kGiB && l.gart_start == 256 * kGiB && l.gart_end == 256 * kGiB + 512 * kMiB - 1);
  // AGP on request: VRAM above GART (GART at 0), gaps [16 GiB, 512 GiB) and [528 GiB, max_mc]; the upper one is larger.
  McLayoutInput agp = layout_input(GmcGeneration::kGc10, gc(10, 1, 10), 0x8000000000ull, 16 * kGiB, 512 * kMiB);
  agp.agp_requested = true;
  CHECK(place_mc_windows(agp, &l) == McLayoutError::kNone);
  CHECK(l.agp_enabled() && l.agp_start == 0x8400000000ull && l.agp_end == 0x7FFFFFFFFFFFull);
  agp.virtual_function = true;
  CHECK(place_mc_windows(agp, &l) == McLayoutError::kNone && !l.agp_enabled());
  agp = layout_input(GmcGeneration::kGc11, gc(11, 5, 0), 0x8000000000ull, 16 * kGiB, 512 * kMiB);
  agp.agp_requested = true;
  CHECK(place_mc_windows(agp, &l) == McLayoutError::kNone && !l.agp_enabled());
  agp.gc = gc(11, 0, 0);
  // GC 11 "high": GART at 0x7FFF00000000; gaps below VRAM [0, 512 GiB) and between VRAM and GART [528 GiB, 0x7FFF00000000).
  CHECK(place_mc_windows(agp, &l) == McLayoutError::kNone && l.agp_enabled());
  CHECK(l.agp_start == 0x8400000000ull && l.agp_end == 0x7FFEFFFFFFFFull);
  // Errors.
  CHECK(place_mc_windows(layout_input(GmcGeneration::kUnknown, IpVersion{}, 0, kGiB, kGiB), &l) == McLayoutError::kUnknownGeneration);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc11, gc(11, 0, 0), 0, 0, kGiB), &l) == McLayoutError::kNoVram);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc11, gc(11, 0, 0), 0, kGiB, 0), &l) == McLayoutError::kNoGart);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc11, gc(11, 0, 0), 0x7FFFFF000000ull, kGiB, kGiB), &l) == McLayoutError::kVramOutsideMc);
  CHECK(place_mc_windows(layout_input(GmcGeneration::kGc11, gc(11, 0, 0), 0, 0x800000000000ull, kGiB), &l) == McLayoutError::kNoRoomForGart);
  McLayoutInput overflow = hive;
  overflow.xgmi_physical_node = 0xFFFFFFFF;
  overflow.xgmi_node_segment_bytes = ~uint64_t{0} / 2;
  CHECK(place_mc_windows(overflow, &l) == McLayoutError::kVramOutsideMc);
}

void test_stolen_vram() {
  StolenVramInput in;
  in.vram_bytes = 8 * kGiB;
  in.scanout_bytes = 8 * kMiB;
  StolenVram s = stolen_vram(in);
  CHECK(s.first_bytes == 8 * kMiB && s.rest_bytes == 0);
  in.keep_9mib = true;
  s = stolen_vram(in);
  CHECK(s.first_bytes == 9 * kMiB && s.rest_bytes == 0);
  in.scanout_bytes = 0;
  CHECK(stolen_vram(in).total() == 9 * kMiB);
  in.scanout_bytes = 16 * kMiB;
  s = stolen_vram(in);
  CHECK(s.first_bytes == 9 * kMiB && s.rest_bytes == 7 * kMiB);
  in.virtual_function = true;
  CHECK(stolen_vram(in).total() == 0);
  in.virtual_function = false;
  in.has_display = false;
  CHECK(stolen_vram(in).total() == 0);
  in.has_display = true;
  in.keep_9mib = false;
  in.vram_bytes = 10 * kMiB;
  in.scanout_bytes = 4 * kMiB;   // 6 MiB would be left: no reservation
  CHECK(stolen_vram(in).total() == 0);
  in.vram_bytes = 12 * kMiB;     // exactly 8 MiB left: reserved
  CHECK(stolen_vram(in).total() == 4 * kMiB);
  in.scanout_bytes = 0;
  CHECK(stolen_vram(in).total() == 0);
  CHECK(stolen_vram_keeps_9mib(Chip::kRaven, gc(9, 1, 0), false));
  CHECK(stolen_vram_keeps_9mib(Chip::kIpDiscovery, gc(9, 3, 0), false));
  CHECK(stolen_vram_keeps_9mib(Chip::kVega10, gc(9, 0, 1), false));
  CHECK(!stolen_vram_keeps_9mib(Chip::kNavi10, gc(10, 1, 10), false));
  CHECK(stolen_vram_keeps_9mib(Chip::kNavi10, gc(10, 1, 10), true));
  CHECK(!seamless_boot_allowed(true) && seamless_boot_allowed(false));
  CHECK(user_visible_vram(16 * kGiB) == 16 * kGiB - 8 * kMiB && user_visible_vram(4 * kMiB) == 0);
}

void test_bus_and_va() {
  McLayout l;
  l.vram_start = 0x8000000000ull;
  l.vram_end = 0x83FFFFFFFFull;
  uint64_t bus = 0;
  CHECK(vram_mc_to_bus(l, 0x10, 0x8000001000ull, &bus) && bus == 0x10001000ull);
  CHECK(vram_mc_to_bus(l, 0, 0x83FFFFFFFFull, &bus) && bus == 0x3FFFFFFFFull);
  CHECK(!vram_mc_to_bus(l, 0, 0x7FFFFFFFFFull, &bus));
  CHECK(!vram_mc_to_bus(l, 0, 0x8400000000ull, &bus));

  CHECK(va_hole_start(48) == 0x0000800000000000ull && va_hole_end(48) == 0xFFFF800000000000ull);
  CHECK(va_hole_start(57) == 0x0100000000000000ull && va_hole_end(57) == 0xFF00000000000000ull);
  CHECK(va_fold(0x7FFFFFFFF000ull, 48).value() == 0x7FFFFFFFF000ull);
  CHECK(!va_fold(0x0000800000000000ull, 48).has_value());
  CHECK(!va_fold(0xFFFF7FFFFFFFFFFFull, 48).has_value());
  CHECK(va_fold(0xFFFF800000000000ull, 48).value() == 0x800000000000ull);
  CHECK(va_fold(0xFFFFFFFFFFFFF000ull, 48).value() == 0xFFFFFFFFF000ull);
  CHECK(va_canonical(0x800000000000ull, 48) == 0xFFFF800000000000ull);
  CHECK(va_canonical(0x7FFFFFFFF000ull, 48) == 0x7FFFFFFFF000ull);
  CHECK(!va_fold(0x0100000000000000ull, 57).has_value());
  CHECK(va_fold(0x00FFFFFFFFFFF000ull, 57).value() == 0x00FFFFFFFFFFF000ull);
  CHECK(va_fold(0xFF00000000000000ull, 57).value() == 0x0100000000000000ull);
  CHECK(va_canonical(0x0100000000000000ull, 57) == 0xFF00000000000000ull);
  CHECK(!va_fold(0, 20).has_value());
}

void test_geometry() {
  PageTableGeometry g;
  CHECK(page_table_geometry(GmcGeneration::kGc11, gc(11, 0, 0), 0, &g));
  CHECK(g.levels == 4 && g.root_level() == PtLevel::kPdb2 && g.root_index_bits == 9 && !g.translate_further);
  CHECK(g.page_table_depth == 3 && g.page_table_block_size == 0 && g.bank_select == 9 && g.bigk_fragment_size == 6);
  CHECK(g.vm_bytes == 256 * kTiB && g.max_pfn == (uint64_t{1} << 36));
  CHECK(g.entry_shift(PtLevel::kPtb) == 12 && g.entry_shift(PtLevel::kPdb0) == 21 && g.entry_shift(PtLevel::kPdb1) == 30 &&
        g.entry_shift(PtLevel::kPdb2) == 39);
  // Raven with PCI revision 2: translate-further, three levels, root PDB1 over 48 - 30 = 18 bits.
  CHECK(uses_translate_further(gc(9, 1, 0), 2) && !uses_translate_further(gc(9, 1, 0), 1));
  CHECK(page_table_geometry(GmcGeneration::kGc9, gc(9, 1, 0), 2, &g));
  CHECK(g.levels == 3 && g.translate_further && g.root_index_bits == 18 && g.page_table_depth == 1 && g.page_table_block_size == 9);
  CHECK(g.bank_select == 12 && g.bigk_fragment_size == 9);
  CHECK(page_table_geometry(GmcGeneration::kGc9, gc(9, 2, 2), 1, &g) && g.levels == 4 && !g.translate_further);
  CHECK(page_table_geometry(GmcGeneration::kGc9, gc(9, 4, 2), 0, &g) && g.levels == 4 && g.translate_further && g.page_table_depth == 2 &&
        g.root_index_bits == 9);
  CHECK(!uses_translate_further(gc(9, 4, 0), 0) && uses_translate_further(gc(9, 4, 4), 0) && uses_translate_further(gc(9, 5, 0), 0));
  CHECK(!uses_translate_further(gc(10, 1, 10), 9) && !uses_translate_further(gc(12, 0, 0), 9) && uses_translate_further(gc(12, 1, 0), 0));
  CHECK(page_table_geometry(GmcGeneration::kGc12_1, gc(12, 1, 0), 0, &g));
  CHECK(g.levels == 5 && g.va_bits == 57 && g.root_index_bits == 9 && g.root_level() == PtLevel::kPdb3 && g.page_table_depth == 3);
  CHECK(g.max_pfn == (uint64_t{1} << 45));
  // GMC 8 with the per-generation block size 9 and a 64 GiB VM: root 36 - 21 = 15 bits.
  CHECK(page_table_geometry(GmcGeneration::kGmc8, IpVersion{}, 0, &g, 9, 64 * kGiB));
  CHECK(g.levels == 2 && g.root_index_bits == 15 && g.page_table_depth == 1 && g.page_table_block_size == 0 && g.max_pfn == (16ull << 20));
  CHECK(!page_table_geometry(GmcGeneration::kGmc8, IpVersion{}, 0, &g));
  CHECK(!page_table_geometry(GmcGeneration::kGmc8, IpVersion{}, 0, &g, 8, 64 * kGiB));
  CHECK(!page_table_geometry(GmcGeneration::kGmc8, IpVersion{}, 0, &g, 9, 48 * kGiB));
  CHECK(!page_table_geometry(GmcGeneration::kGmc8, IpVersion{}, 0, &g, 9, 2 * kTiB));
  CHECK(!page_table_geometry(GmcGeneration::kUnknown, IpVersion{}, 0, &g));
}

void test_mtype_and_user_ptes() {
  CHECK(mtype_bits(GmcGeneration::kGc9, Mtype::kUc).value() == (3ull << 57));
  CHECK(mtype_bits(GmcGeneration::kGc9, Mtype::kRw).value() == (1ull << 57));
  CHECK(mtype_bits(GmcGeneration::kGc10, Mtype::kCc).value() == (2ull << 48));
  CHECK(!mtype_bits(GmcGeneration::kGc10, Mtype::kRw).has_value());
  CHECK(!mtype_bits(GmcGeneration::kGc12_0, Mtype::kWc).has_value());
  CHECK(mtype_bits(GmcGeneration::kGc12_0, Mtype::kUc).value() == (3ull << 54));
  CHECK(mtype_bits(GmcGeneration::kGc12_1, Mtype::kRw).value() == (2ull << 54));
  CHECK(!mtype_bits(GmcGeneration::kGc12_1, Mtype::kCc).has_value());
  CHECK(!mtype_bits(GmcGeneration::kGmc7, Mtype::kNc).has_value());
  CHECK(mtype_of(GmcGeneration::kGc11, 1ull << 48).value() == Mtype::kWc);
  CHECK(!mtype_of(GmcGeneration::kGc11, 5ull << 48).has_value());
  CHECK(mtype_of(GmcGeneration::kGc12_1, 2ull << 54).value() == Mtype::kRw);
  CHECK(!mtype_of(GmcGeneration::kGc12_0, 2ull << 54).has_value());
  CHECK(mtype_of(GmcGeneration::kGc9, 2ull << 57).value() == Mtype::kCc);

  const Gc12_1Policy policy{};
  uint64_t f = 0;
  MappingFlags m;
  m.writeable = true;
  m.system = true;
  m.snooped = true;
  m.fragment = 4;
  BufferKind b;
  CHECK(user_pte_flags(GmcGeneration::kGc11, gc(11, 0, 0), m, b, policy, &f) == PteError::kNone);
  CHECK(f == (pte::kValid | pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable | (4ull << 7)));
  m.mtype = Mtype::kWc;
  b.coherent = true;
  CHECK(user_pte_flags(GmcGeneration::kGc11, gc(11, 0, 0), m, b, policy, &f) == PteError::kNone && (f & (7ull << 48)) == (3ull << 48));
  b.coherent = false;
  CHECK(user_pte_flags(GmcGeneration::kGc11, gc(11, 0, 0), m, b, policy, &f) == PteError::kNone && (f & (7ull << 48)) == (1ull << 48));
  m.mtype = Mtype::kNc;
  m.noalloc = true;
  CHECK(user_pte_flags(GmcGeneration::kGc10, gc(10, 1, 10), m, b, policy, &f) == PteError::kNoallocRefused);
  CHECK(user_pte_flags(GmcGeneration::kGc10, gc(10, 3, 0), m, b, policy, &f) == PteError::kNone && (f & pte::kNoAlloc) != 0);
  CHECK(user_pte_flags(GmcGeneration::kGc12_0, gc(12, 0, 0), m, b, policy, &f) == PteError::kNoallocRefused);
  m.noalloc = false;
  // GC 12.0: CC is not available -> NC; UC kept; an UNCACHED buffer is UC; DCC buffers get bit 58; IS_PTE always.
  m.mtype = Mtype::kCc;
  CHECK(user_pte_flags(GmcGeneration::kGc12_0, gc(12, 0, 0), m, b, policy, &f) == PteError::kNone && (f & (3ull << 54)) == 0 &&
        (f & pte::kIsPteGc12) != 0 && (f & pte::kDccGc12) == 0);
  m.mtype = Mtype::kUc;
  CHECK(user_pte_flags(GmcGeneration::kGc12_0, gc(12, 0, 0), m, b, policy, &f) == PteError::kNone && (f & (3ull << 54)) == (3ull << 54));
  m.mtype = Mtype::kNc;
  b.uncached = true;
  b.gfx12_dcc = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_0, gc(12, 0, 0), m, b, policy, &f) == PteError::kNone && (f & (3ull << 54)) == (3ull << 54) &&
        (f & pte::kDccGc12) != 0);
  b = BufferKind{};
  // GC 12.1 locality.
  b.local_vram = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, policy, &f) == PteError::kNone);
  CHECK((f & (3ull << 54)) == 0 && (f & pte::kSnooped) && (f & pte::kBusAtomicsGc12_1) && (f & pte::kIsPteGc12));
  Gc12_1Policy a1 = policy;
  a1.aid_a1 = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, a1, &f) == PteError::kNone && (f & (3ull << 54)) == (2ull << 54));
  Gc12_1Policy cpx = policy;
  cpx.spx = false;
  b.ext_coherent = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, cpx, &f) == PteError::kNone && (f & (3ull << 54)) == (3ull << 54));
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, policy, &f) == PteError::kNone && (f & (3ull << 54)) == 0);
  b = BufferKind{};
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, policy, &f) == PteError::kNone && (f & (3ull << 54)) == (3ull << 54) &&
        (f & pte::kBusAtomicsGc12_1) == 0);
  Gc12_1Policy remote_nc = policy;
  remote_nc.remote_override = Mtype::kNc;
  remote_nc.root_port_atomics = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, remote_nc, &f) == PteError::kNone && (f & (3ull << 54)) == 0 &&
        (f & pte::kBusAtomicsGc12_1) != 0);
  b.npa = true;
  m.executable = true;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, policy, &f) == PteError::kNone);
  CHECK((f & (pte::kValid | pte::kSystem | pte::kExecutable)) == 0 && (f & pte::kPrtGc12) && (f & pte::kBusAtomicsGc12_1) &&
        (f & (3ull << 54)) == (3ull << 54));
  b = BufferKind{};
  m.executable = false;
  m.mtype = Mtype::kWc;
  CHECK(user_pte_flags(GmcGeneration::kGc12_1, gc(12, 1, 0), m, b, policy, &f) == PteError::kBadMtype);
  // GC 9.
  m.mtype = Mtype::kRw;
  CHECK(user_pte_flags(GmcGeneration::kGc9, gc(9, 4, 2), m, b, policy, &f) == PteError::kGc9_4Locality);
  CHECK(user_pte_flags(GmcGeneration::kGc9, gc(9, 4, 2), m, b, policy, &f, true) == PteError::kNone && (f & (3ull << 57)) == (1ull << 57));
  CHECK(user_pte_flags(GmcGeneration::kGc9, gc(9, 0, 1), m, b, policy, &f) == PteError::kBadMtype);
  m.mtype = Mtype::kCc;
  CHECK(user_pte_flags(GmcGeneration::kGc9, gc(9, 0, 1), m, b, policy, &f) == PteError::kNone && (f & (3ull << 57)) == (2ull << 57));
  // GMC 6 to 8: the default only.
  m.mtype = Mtype::kNc;
  CHECK(user_pte_flags(GmcGeneration::kGmc8, IpVersion{}, m, b, policy, &f) == PteError::kNone &&
        f == (pte::kValid | pte::kSystem | pte::kSnooped | pte::kReadable | pte::kWriteable | (4ull << 7)));
  m.mtype = Mtype::kUc;
  CHECK(user_pte_flags(GmcGeneration::kGmc8, IpVersion{}, m, b, policy, &f) == PteError::kBadMtype);
  m.mtype = Mtype::kNc;
  m.fragment = 32;
  CHECK(user_pte_flags(GmcGeneration::kGc11, gc(11, 0, 0), m, b, policy, &f) == PteError::kBadFragment);
  m.fragment = 0;
  CHECK(user_pte_flags(GmcGeneration::kUnknown, IpVersion{}, m, b, policy, &f) == PteError::kUnknownGeneration);

  CHECK(kernel_pte_flags(GmcGeneration::kGc11, true, true, false, &f));
  CHECK(f == (pte::kValid | pte::kReadable | pte::kWriteable | pte::kSystem | pte::kSnooped | (3ull << 48)));
  CHECK(kernel_pte_flags(GmcGeneration::kGc12_0, false, false, true, &f) && (f & pte::kIsPteGc12) && (f & pte::kExecutable) &&
        (f & (3ull << 54)) == (3ull << 54));
  CHECK(!kernel_pte_flags(GmcGeneration::kGmc6, true, true, false, &f));
}

void test_entries() {
  AddressingProfile p11, p12_1, p9;
  CHECK(addressing_profile(GmcGeneration::kGc11, gc(11, 0, 0), &p11));
  CHECK(addressing_profile(GmcGeneration::kGc12_1, gc(12, 1, 0), &p12_1));
  CHECK(addressing_profile(GmcGeneration::kGc9, gc(9, 4, 2), &p9));
  uint64_t e = 0;
  CHECK(make_pte(p11, 0x123456000ull, pte::kValid, &e) && e == 0x123456001ull);
  CHECK(!make_pte(p11, 0x123456800ull, pte::kValid, &e));
  CHECK(!make_pte(p11, 0x1000000000000ull, pte::kValid, &e));
  CHECK(make_pte(p12_1, 0x000F000000000000ull, pte::kValid, &e));
  CHECK(!make_pte(p11, 0x1000, 1ull << 20, &e));   // a flag inside the address field

  PageTableGeometry g11, g9tf, g12_1;
  CHECK(page_table_geometry(GmcGeneration::kGc11, gc(11, 0, 0), 0, &g11));
  CHECK(page_table_geometry(GmcGeneration::kGc9, gc(9, 4, 2), 0, &g9tf));
  CHECK(page_table_geometry(GmcGeneration::kGc12_1, gc(12, 1, 0), 0, &g12_1));
  PdeRequest r;
  r.table_address = 0x12345000;
  r.level = PtLevel::kPdb2;
  r.system = true;
  r.snooped = true;
  CHECK(make_pde(GmcGeneration::kGc11, p11, g11, r, &e) && e == 0x12345007ull);
  r.bfs = 3;
  CHECK(make_pde(GmcGeneration::kGc11, p11, g11, r, &e) && e == (0x12345007ull | (3ull << 59)));
  CHECK(make_pde(GmcGeneration::kGc12_0, p11, g11, r, &e) && e == (0x12345007ull | (3ull << 58)));
  r.bfs = 32;
  CHECK(!make_pde(GmcGeneration::kGc11, p11, g11, r, &e));
  r.bfs = 0;
  r.table_address = 0x12345020;
  CHECK(!make_pde(GmcGeneration::kGc11, p11, g11, r, &e));
  r.table_address = 0x1000000000000ull;
  CHECK(!make_pde(GmcGeneration::kGc11, p11, g11, r, &e));
  // Translate-further on GC 9: a PDB1 entry gets BFS 9, a PDB0 entry the TF bit.
  r.table_address = 0x40000;
  r.system = r.snooped = false;
  r.level = PtLevel::kPdb1;
  CHECK(make_pde(GmcGeneration::kGc9, p9, g9tf, r, &e) && e == (0x40001ull | (9ull << 59)));
  r.level = PtLevel::kPdb0;
  CHECK(make_pde(GmcGeneration::kGc9, p9, g9tf, r, &e) && e == (0x40001ull | pte::kTranslateFurther));
  // GC 12.1: SNOOPED always, no TF bit, BFS 9 on PDB1, the 52-bit limit.
  CHECK(make_pde(GmcGeneration::kGc12_1, p12_1, g12_1, r, &e) && e == 0x40005ull);
  r.level = PtLevel::kPdb1;
  CHECK(make_pde(GmcGeneration::kGc12_1, p12_1, g12_1, r, &e) && e == (0x40005ull | (9ull << 58)));
  r.table_address = 0x000FFFFFFFFFF000ull;
  CHECK(make_pde(GmcGeneration::kGc12_1, p12_1, g12_1, r, &e));
  r.table_address = 0x0010000000000000ull;
  CHECK(!make_pde(GmcGeneration::kGc12_1, p12_1, g12_1, r, &e));
  r.table_address = 0x40000;
  r.level = PtLevel::kPdb0;
  r.bfs = 1;
  CHECK(!make_pde(GmcGeneration::kGmc8, p11, g11, r, &e));
  r.bfs = 0;
  CHECK(make_pde(GmcGeneration::kGmc8, p11, g11, r, &e) && e == 0x40001ull);

  CHECK(pde_pte_bit(GmcGeneration::kGc10) == (1ull << 54) && pde_pte_bit(GmcGeneration::kGc12_0) == (1ull << 63) &&
        pde_pte_bit(GmcGeneration::kGmc7) == 0);
  CHECK(make_pdb0_large_pte(GmcGeneration::kGc11, p11, g11, 0x200000, pte::kValid | pte::kReadable, &e) &&
        e == (0x200000ull | pte::kValid | pte::kReadable | pte::kPdePte));
  CHECK(!make_pdb0_large_pte(GmcGeneration::kGc11, p11, g11, 0x201000, pte::kValid, &e));
  CHECK(make_pdb0_large_pte(GmcGeneration::kGc12_0, p11, g11, 0x400000, pte::kValid, &e) && e == (0x400001ull | (1ull << 63)));
  CHECK(make_pdb0_large_pte(GmcGeneration::kGc9, p9, g9tf, 0x200000, pte::kValid, &e) && e == 0x200001ull);
  CHECK(make_pdb0_large_pte(GmcGeneration::kGc9, p9, g9tf, 0x200000, pte::kSystem, &e) && e == (0x200000ull | pte::kSystem | 0x1000));
  CHECK(!make_pdb0_large_pte(GmcGeneration::kGmc8, p11, g11, 0x200000, pte::kValid, &e));

  CHECK(prt_entry(GmcGeneration::kGc10).value() == (pte::kPrt | pte::kSnooped | pte::kLog | pte::kSystem));
  CHECK((prt_entry(GmcGeneration::kGc10).value() & pte::kValid) == 0);
  CHECK(prt_entry(GmcGeneration::kGc12_0).value() == ((1ull << 56) | pte::kSnooped | pte::kSystem | (1ull << 63)));
  CHECK(!prt_entry(GmcGeneration::kGmc8).has_value());
  CHECK(no_retry_entry(GmcGeneration::kGc9).value() == (pte::kValid | pte::kSystem | (1ull << 51)));
  CHECK(no_retry_entry(GmcGeneration::kGc11).value() == (pte::kValid | pte::kSystem | (1ull << 51)));
  CHECK(no_retry_entry(GmcGeneration::kGc10).value() == 0);
  CHECK(no_retry_entry(GmcGeneration::kGc12_1).value() == (pte::kSystem | pte::kSnooped));
  CHECK(!no_retry_entry(GmcGeneration::kGmc7).has_value());

  CHECK(retry_resolution_entry(GmcGeneration::kGc11, p11, true, false, 0, &e) && e == (pte::kValid | pte::kSystem | (1ull << 51)));
  CHECK(retry_resolution_entry(GmcGeneration::kGc11, p11, false, true, 0x7000, &e) &&
        e == (0x7000ull | pte::kValid | pte::kSnooped | pte::kSystem | pte::kExecutable | pte::kReadable | pte::kWriteable));
  CHECK(retry_resolution_entry(GmcGeneration::kGc11, p11, false, false, 0x7000, &e) && e == (pte::kValid | pte::kSnooped | pte::kSystem));
  CHECK(retry_resolution_entry(GmcGeneration::kGc12_0, p11, false, false, 0x7000, &e) &&
        e == (pte::kValid | pte::kSnooped | pte::kSystem | (1ull << 63)));
  CHECK(!retry_resolution_entry(GmcGeneration::kGc11, p11, false, true, 0x7800, &e));
  CHECK(!retry_resolution_entry(GmcGeneration::kGmc6, p11, true, false, 0, &e));

  // XGMI PDB0 (9.11): block 9 -> each entry covers 1 GiB; 2.5 GiB of hive VRAM -> 3 large-page entries and the GART pointer.
  uint64_t pdb0[8] = {};
  uint32_t used = 0;
  CHECK(fill_xgmi_pdb0(GmcGeneration::kGc9, p9, 9, 0, 2 * kGiB + 512 * kMiB, 0x5000000, ArrayView<uint64_t>(pdb0), &used));
  CHECK(used == 4);
  const uint64_t large = pte::kValid | pte::kReadable | pte::kWriteable | pte::kSnooped | (18ull << 7) | pte::kPdePte | (3ull << 57);
  CHECK(pdb0[0] == large && pdb0[1] == (kGiB | large) && pdb0[2] == (2 * kGiB | large));
  CHECK(pdb0[3] == (0x5000000ull | pte::kValid | pte::kSnooped));
  CHECK(pdb0[4] == 0);
  CHECK(!fill_xgmi_pdb0(GmcGeneration::kGc9, p9, 9, 0, 2 * kGiB + 512 * kMiB, 0x5000000, ArrayView<uint64_t>(pdb0, 3)));
  CHECK(!fill_xgmi_pdb0(GmcGeneration::kGc9, p9, 23, 0, kGiB, 0x5000000, ArrayView<uint64_t>(pdb0)));
  CHECK(!fill_xgmi_pdb0(GmcGeneration::kGc11, p11, 9, 0, kGiB, 0x5000000, ArrayView<uint64_t>(pdb0)));
  CHECK(!fill_xgmi_pdb0(GmcGeneration::kGc9, p9, 9, 0, 0, 0x5000000, ArrayView<uint64_t>(pdb0)));
  CHECK(!fill_xgmi_pdb0(GmcGeneration::kGc9, p9, 9, 0, kGiB, 0x5000010, ArrayView<uint64_t>(pdb0)));
}

void test_retry_tmz_va_vmids() {
  CHECK(!retry_faults_default_off(gc(9, 1, 0)) && !retry_faults_default_off(gc(9, 2, 1)) && !retry_faults_default_off(gc(9, 3, 0)));
  CHECK(retry_faults_default_off(gc(9, 0, 1)) && retry_faults_default_off(gc(9, 4, 2)) && retry_faults_default_off(gc(10, 1, 10)));
  CHECK(retry_faults_enabled(gc(9, 2, 2), RetryRequest::kDefault, false));
  CHECK(!retry_faults_enabled(gc(9, 2, 2), RetryRequest::kDisable, false));
  CHECK(!retry_faults_enabled(gc(9, 2, 2), RetryRequest::kDefault, true));
  CHECK(!retry_faults_enabled(gc(11, 0, 0), RetryRequest::kDefault, false));
  CHECK(retry_faults_enabled(gc(11, 0, 0), RetryRequest::kEnable, false));
  CHECK(!retry_faults_enabled(gc(12, 1, 0), RetryRequest::kEnable, false));

  CHECK(tmz_support(gc(9, 1, 0)) == TmzSupport::kDefaultOn && tmz_support(gc(11, 0, 1)) == TmzSupport::kDefaultOn);
  CHECK(tmz_support(gc(10, 3, 7)) == TmzSupport::kDefaultOn);
  CHECK(tmz_support(gc(10, 1, 10)) == TmzSupport::kExperimental && tmz_support(gc(10, 3, 4)) == TmzSupport::kExperimental);
  CHECK(tmz_support(gc(11, 5, 6)) == TmzSupport::kExperimental && tmz_support(gc(11, 7, 1)) == TmzSupport::kExperimental);
  CHECK(tmz_support(gc(11, 5, 5)) == TmzSupport::kNone && tmz_support(gc(11, 0, 0)) == TmzSupport::kNone);
  CHECK(tmz_support(gc(9, 0, 1)) == TmzSupport::kNone && tmz_support(gc(12, 0, 0)) == TmzSupport::kNone);

  const ReservedVa r = reserved_va(48);
  CHECK(r.null_start == 0 && r.null_bytes == 64 * kKiB);
  CHECK(r.csa_start == 0x7FFFFFE00000ull && r.seq64_start == 0x7FFFFFC00000ull && r.trap_start == 0x7FFFFFBF0000ull);

  VmidPolicy policy;
  CHECK(first_kfd_vmid(gc(11, 0, 0), policy) == 8 && first_kfd_vmid(gc(9, 4, 1), policy) == 3 && first_kfd_vmid(gc(9, 5, 0), policy) == 3);
  CHECK(first_kfd_vmid(gc(9, 4, 0), policy) == 8 && first_kfd_vmid(gc(12, 1, 0), policy) == 3);
  VmidPartition part = vmid_partition(gc(11, 0, 0), policy);
  CHECK(part.graphics_mask == 0x00FE && part.compute_mask == 0xFF00 && part.mmhub_user_mask == 0xFF00 && part.npa_vmid == 0);
  part = vmid_partition(gc(9, 4, 2), policy);
  CHECK(part.graphics_mask == 0x0006 && part.compute_mask == 0xFFF8);
  part = vmid_partition(gc(12, 1, 0), policy);
  CHECK(part.npa_vmid == 15 && part.mmhub_user_mask == 0x7F00);
  policy.kernel_queues_disabled = true;
  part = vmid_partition(gc(11, 0, 0), policy);
  CHECK(part.graphics_mask == 0 && part.compute_mask == 0xFFFE);
}

}  // namespace

int main() {
  test_generation_and_profile();
  test_atomics();
  test_mc_placement();
  test_stolen_vram();
  test_bus_and_va();
  test_geometry();
  test_mtype_and_user_ptes();
  test_entries();
  test_retry_tmz_va_vmids();
  if (g_failed) {
    printf("AmdCoreMemoryTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreMemoryTest: all passed\n");
  return 0;
}
