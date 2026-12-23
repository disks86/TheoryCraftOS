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

// Host test of the amdgpu core's identification (AmdgpuCore.md 1.2, 1.3, 4.1) and doorbell layout (4.4, 14.3): the generated tables
// against facts picked by hand from the companion files, PCI matching, the GC-version family and APU tables, the IP version encoding, the
// BAR layout, the fixed doorbell assignments and the kernel doorbell area.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDoorbells.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"

using namespace hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

PciIdentity amd(uint16_t device, uint8_t revision = 0, uint8_t class_code = 0x03, uint8_t subclass = 0x00) {
  PciIdentity id;
  id.vendor = 0x1002;
  id.device = device;
  id.revision = revision;
  id.class_code = class_code;
  id.subclass = subclass;
  return id;
}

void test_generated_tables() {
  // Counts from the companion file (312 IDs in 35 chips; 702 refused IDs listed, one of them, 793F, twice).
  CHECK(kPciEntryCount == 312);
  CHECK(kRefusedDeviceCount == 701);
  CHECK(kChipCount == 37);
  for (uint32_t i = 1; i < kPciEntryCount; ++i) CHECK(kPciEntries[i - 1].device < kPciEntries[i].device);
  for (uint32_t i = 1; i < kRefusedDeviceCount; ++i) CHECK(kRefusedDevices[i - 1] < kRefusedDevices[i]);
  // Every table ID is found, and none is refused.
  for (uint32_t i = 0; i < kPciEntryCount; ++i) {
    const PciEntry* e = find_pci_entry(kPciEntries[i].device);
    CHECK(e == &kPciEntries[i]);
    CHECK(!is_refused_device(kPciEntries[i].device));
  }
  for (uint32_t i = 0; i < kRefusedDeviceCount; ++i) CHECK(is_refused_device(kRefusedDevices[i]));
  // Hand-picked rows.
  CHECK(find_pci_entry(0x6780)->chip == Chip::kTahiti);
  CHECK(find_pci_entry(0x6800)->chip == Chip::kPitcairn && find_pci_entry(0x6800)->flags == kPciIsMobility);
  CHECK(find_pci_entry(0x1304)->chip == Chip::kKaveri && find_pci_entry(0x1304)->flags == (kPciIsMobility | kPciIsApu));
  CHECK(find_pci_entry(0x1305)->flags == kPciIsApu);
  CHECK(find_pci_entry(0x98E4)->chip == Chip::kStoney);
  CHECK(find_pci_entry(0x6FDF)->chip == Chip::kPolaris10);
  CHECK(find_pci_entry(0x15DD)->chip == Chip::kRaven && find_pci_entry(0x15D8)->chip == Chip::kRaven);
  CHECK(find_pci_entry(0x743F)->chip == Chip::kBeigeGoby);
  CHECK(find_pci_entry(0x143F)->chip == Chip::kCyanSkillfish && find_pci_entry(0x143F)->flags == kPciIsApu);
  CHECK(find_pci_entry(0x7300)->chip == Chip::kFiji);
  CHECK(find_pci_entry(0x744C) == nullptr);   // Navi 31: not in the table (class match)
  CHECK(is_refused_device(0x4354) && is_refused_device(0x793F) && is_refused_device(0x72B3) && is_refused_device(0x9400));
  CHECK(!is_refused_device(0x0000) && !is_refused_device(0xFFFF));
  // Hardware IDs and slots.
  CHECK(hwid::kGc == 11 && hwid::kUvd == 12 && hwid::kMp0 == 255 && hwid::kDmu == 271 && hwid::kNbif == 108 && hwid::kAigc == 295);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kNbio)] == hwid::kNbif);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kNbif)] == hwid::kNbif);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kDce)] == hwid::kDmu);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kClk)] == hwid::kClka);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kVcn)] == hwid::kUvd);
  CHECK(kIpHardwareId[static_cast<uint32_t>(Ip::kRsmu)] == 0);
  // Implementation rows.
  bool found_mes = false, found_vcn = false;
  for (uint32_t i = 0; i < kImplementationCount; ++i) {
    const ImplementationRow& r = kImplementations[i];
    if (r.group == BlockGroup::kMes && r.version == ip_version(11, 5, 6)) found_mes = r.ip == Ip::kGc;
    if (r.group == BlockGroup::kMm && r.version == ip_version(4, 0, 5) && r.ip == Ip::kVcn) found_vcn = true;
  }
  CHECK(found_mes && found_vcn);
}

void test_ip_version() {
  IpVersion v{11, 5, 6, 2, 3};
  CHECK(v.encoded() == 0x0B050623u);
  CHECK(v.base() == ip_version(11, 5, 6));
  const IpVersion d = IpVersion::decode(0x0A010A00u + 0x45u);
  CHECK(d.major == 10 && d.minor == 1 && d.revision == 10 && d.variant == 4 && d.subrevision == 5);
  CHECK(ip_version(10, 1, 10) > ip_version(10, 1, 1));   // Navi 10 is numerically after GC 10.1.1
  CHECK(!IpVersion{}.present());
}

void test_match() {
  PciMatch m = match_pci(amd(0x73BF));
  CHECK(m.kind == MatchKind::kTable && m.chip == Chip::kSiennaCichlid && m.accepted());
  m = match_pci(amd(0x744C, 0xC8, 0x03, 0x00));
  CHECK(m.kind == MatchKind::kClass && m.chip == Chip::kIpDiscovery && m.accepted());
  CHECK(match_pci(amd(0x744C, 0, 0x03, 0x80)).kind == MatchKind::kClass);
  CHECK(match_pci(amd(0x74A1, 0, 0x12, 0x00)).kind == MatchKind::kClass);
  CHECK(match_pci(amd(0x744C, 0, 0x04, 0x00)).kind == MatchKind::kWrongClass);
  CHECK(match_pci(amd(0x744C, 0, 0x03, 0x02)).kind == MatchKind::kWrongClass);   // 3D controller: not in the list
  CHECK(match_pci(amd(0x744C, 0, 0x12, 0x01)).kind == MatchKind::kWrongClass);
  m = match_pci(amd(0x9400));   // R600: refused even though it is a VGA function
  CHECK(m.kind == MatchKind::kRefused && !m.accepted());
  PciIdentity other = amd(0x73BF);
  other.vendor = 0x10DE;
  CHECK(match_pci(other).kind == MatchKind::kNotAmd);
}

void test_family() {
  CHECK(family_of_chip(Chip::kHainan) == Family::kSi);
  CHECK(family_of_chip(Chip::kMullins) == Family::kCik);
  CHECK(family_of_chip(Chip::kVegam) == Family::kVi);
  CHECK(family_of_chip(Chip::kAldebaran) == Family::kAi);
  CHECK(family_of_chip(Chip::kRenoir) == Family::kRv);
  CHECK(family_of_chip(Chip::kCyanSkillfish) == Family::kNv);
  CHECK(family_of_chip(Chip::kYellowCarp) == Family::kYc);
  CHECK(family_of_chip(Chip::kIpDiscovery) == Family::kUnknown);
  struct Row {
    uint8_t ma, mi, rv;
    Family family;
    bool apu;
  };
  const Row rows[] = {
      {9, 0, 1, Family::kAi, false},       {9, 1, 0, Family::kRv, true},        {9, 2, 1, Family::kAi, false},
      {9, 2, 2, Family::kRv, true},        {9, 3, 0, Family::kRv, true},        {9, 4, 0, Family::kAi, false},
      {9, 4, 4, Family::kAi, false},       {9, 5, 0, Family::kAi, false},       {10, 1, 10, Family::kNv, false},
      {10, 1, 3, Family::kNv, true},       {10, 1, 4, Family::kNv, true},       {10, 3, 0, Family::kNv, false},
      {10, 3, 1, Family::kVgh, true},      {10, 3, 2, Family::kNv, false},      {10, 3, 3, Family::kYc, true},
      {10, 3, 4, Family::kNv, false},      {10, 3, 5, Family::kNv, false},      {10, 3, 6, Family::kGc10_3_6, true},
      {10, 3, 7, Family::kGc10_3_7, true}, {11, 0, 0, Family::kGc11_0_0, false}, {11, 0, 1, Family::kGc11_0_1, true},
      {11, 0, 2, Family::kGc11_0_0, false}, {11, 0, 3, Family::kGc11_0_0, false}, {11, 0, 4, Family::kGc11_0_1, true},
      {11, 5, 0, Family::kGc11_5_0, true}, {11, 5, 4, Family::kGc11_5_0, true}, {11, 5, 6, Family::kGc11_5_0, true},
      {11, 7, 0, Family::kGc11_5_4, true}, {11, 7, 1, Family::kGc11_5_4, true}, {12, 0, 0, Family::kGc12_0_0, false},
      {12, 0, 1, Family::kGc12_0_0, false}, {12, 1, 0, Family::kGc12_0_0, false},
  };
  for (const Row& r : rows) {
    const IpVersion v{r.ma, r.mi, r.rv, 3, 1};   // variant and sub-revision do not matter
    CHECK(family_of_gc(v) == r.family);
    CHECK(gc_is_apu(v) == r.apu);
  }
  CHECK(family_of_gc(IpVersion{11, 5, 5}) == Family::kUnknown);
  CHECK(family_of_gc(IpVersion{9, 0, 0}) == Family::kUnknown);
  CHECK(family_of_gc(IpVersion{13, 0, 0}) == Family::kUnknown);
  CHECK(!gc_is_apu(IpVersion{11, 5, 5}));
  CHECK(family_name(Family::kGc11_5_4)[0] == 'G');
  CHECK(raven_is_raven2(amd(0x15DD, 0x08)) && !raven_is_raven2(amd(0x15DD, 0x07)));
  CHECK(raven_is_picasso(amd(0x15D8)) && !raven_is_picasso(amd(0x15DD)));
  CHECK(cyan_skillfish_is_v2(amd(0x13FE)) && cyan_skillfish_is_v2(amd(0x143F)) && !cyan_skillfish_is_v2(amd(0x13DB)));
  CHECK(family_is_legacy(Family::kVi) && !family_is_legacy(Family::kAi));
}

void test_bars() {
  BarLayout si = bar_layout(Family::kSi);
  CHECK(si.framebuffer == 0 && si.registers == 2 && si.doorbells == -1);
  BarLayout cik = bar_layout(Family::kCik);
  CHECK(cik.registers == 5 && cik.doorbells == 2);
  BarLayout nv = bar_layout(Family::kGc11_0_0);
  CHECK(nv.registers == 5 && nv.doorbells == 2 && nv.framebuffer == 0);
}

void test_doorbells() {
  CHECK(doorbell_layout_for(Family::kSi, {}) == DoorbellLayout::kNone);
  CHECK(doorbell_layout_for(Family::kCik, {}) == DoorbellLayout::kLegacy);
  CHECK(doorbell_layout_for(Family::kVi, {}) == DoorbellLayout::kLegacy);
  CHECK(doorbell_layout_for(Family::kAi, {9, 0, 1}) == DoorbellLayout::kVega10);
  CHECK(doorbell_layout_for(Family::kRv, {9, 3, 0}) == DoorbellLayout::kVega10);
  CHECK(doorbell_layout_for(Family::kAi, {9, 4, 0}) == DoorbellLayout::kVega20);
  CHECK(doorbell_layout_for(Family::kAi, {9, 4, 2}) == DoorbellLayout::kVega20);
  CHECK(doorbell_layout_for(Family::kAi, {9, 4, 3}) == DoorbellLayout::kLayout1);
  CHECK(doorbell_layout_for(Family::kAi, {9, 5, 0}) == DoorbellLayout::kLayout1);
  CHECK(doorbell_layout_for(Family::kNv, {10, 1, 10}) == DoorbellLayout::kNavi10);
  CHECK(doorbell_layout_for(Family::kGc11_0_0, {11, 0, 0}) == DoorbellLayout::kNavi10);
  CHECK(doorbell_layout_for(Family::kGc12_0_0, {12, 0, 1}) == DoorbellLayout::kNavi10);
  CHECK(doorbell_layout_for(Family::kGc12_0_0, {12, 1, 0}) == DoorbellLayout::kSocV1);

  // The IH ring-0 doorbell of a Navi device is slot 0x2F0, byte offset 0xBC0 (4.4).
  const DoorbellAssignment& navi = doorbell_assignment(DoorbellLayout::kNavi10);
  CHECK(navi.ih_ring0 == 0x178 && doorbell_slot(DoorbellLayout::kNavi10, navi.ih_ring0) == 0x2F0);
  CHECK(doorbell_byte_offset(DoorbellLayout::kNavi10, navi.ih_ring0) == 0xBC0);
  CHECK(navi.mes_ring0 == 0x00B && navi.mes_ring1 == 0x00C && navi.gfx_ring1 == 0x08C && navi.vpe == 0x190 && navi.highest == 0x190);
  uint16_t sdma = 0;
  CHECK(sdma_doorbell(DoorbellLayout::kNavi10, 3, &sdma) && sdma == 0x11E);
  CHECK(!sdma_doorbell(DoorbellLayout::kNavi10, 4, &sdma));
  CHECK(sdma_doorbell(DoorbellLayout::kVega20, 7, &sdma) && sdma == 0x100 + 0x0A * 7);
  CHECK(sdma_doorbell(DoorbellLayout::kVega10, 1, &sdma) && sdma == 0xF2);
  CHECK(doorbell_assignment(DoorbellLayout::kVega10).sdma_high_priority_offset == 1);
  CHECK(sdma_doorbell(DoorbellLayout::kLegacy, 1, &sdma) && sdma == 0x1E1);
  CHECK(!sdma_doorbell(DoorbellLayout::kLayout1, 0, &sdma));   // only the range is documented
  const DoorbellAssignment& legacy = doorbell_assignment(DoorbellLayout::kLegacy);
  CHECK(!legacy.is_64bit && doorbell_slot(DoorbellLayout::kLegacy, legacy.ih_ring0) == 0x1E8 && legacy.gfx_ring0 == 0x020);
  CHECK(doorbell_assignment(DoorbellLayout::kLayout1).compute_first == 0x008);
  CHECK(doorbell_assignment(DoorbellLayout::kSocV1).vcn_last == 0x1EF);
  CHECK(doorbell_assignment(DoorbellLayout::kVega20).second_aid_sdma == 0x1D0);

  IhDoorbells ih = ih_doorbells(DoorbellLayout::kNavi10);
  CHECK(ih.ring0 == 0x2F0 && ih.ring1 == 0x2F2 && ih.retry_cam == 0x2F4);
  ih = ih_doorbells(DoorbellLayout::kLegacy);
  CHECK(ih.ring0 == 0x1E8 && ih.ring1 == 0xFFFFFFFFu);

  // Kernel area: Navi, an 8 MiB BAR, 4 KiB pages: min(2M slots, 2 * 0x190 + 1 = 0x321) + 0x400 = 0x721, rounded to 0x800; MES page next.
  DoorbellArea area;
  CHECK(doorbell_area(DoorbellLayout::kNavi10, 8 << 20, 4096, &area));
  CHECK(area.kernel_slots == 0x800 && area.mes_first_slot == 0x800 && area.user_first_slot == 0xC00 && area.total_slots == (8u << 20) / 4);
  // Legacy: highest + 1 = 0x400 slots, no extra page for SDMA page queues.
  CHECK(doorbell_area(DoorbellLayout::kLegacy, 8 << 20, 4096, &area));
  CHECK(area.kernel_slots == 0x400 && area.user_first_slot == 0x800);
  // A BAR smaller than the assignments: the min() takes the BAR, and then nothing is left for the kernel's extra pages.
  CHECK(!doorbell_area(DoorbellLayout::kNavi10, 4096, 4096, &area));
  // 64 KiB CPU pages.
  CHECK(doorbell_area(DoorbellLayout::kVega10, 2 << 20, 65536, &area));
  CHECK(area.kernel_slots == 0x4000 && area.user_first_slot == 0x8000);
  CHECK(!doorbell_area(DoorbellLayout::kNone, 8 << 20, 4096, &area));
  CHECK(!doorbell_area(DoorbellLayout::kNavi10, 8 << 20, 6, &area));
}

}  // namespace

int main() {
  test_generated_tables();
  test_ip_version();
  test_match();
  test_family();
  test_bars();
  test_doorbells();
  if (g_failed) {
    printf("AmdCoreIdentifyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdCoreIdentifyTest: all passed\n");
  return 0;
}
