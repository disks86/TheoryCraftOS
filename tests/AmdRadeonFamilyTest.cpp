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

// Radeon KMS core identification and configuration rules (RadeonKmsCore/AmdRadeonFamily) against docs/Hardware/AMD/RadeonKmsCore.md
// sections 1, 4, 7.1, 7.4, 14, 15.2 and 16, value by value as the document states them.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"

using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdRadeonChip chip_of(uint16_t device, bool agp = false, bool pcie = true) {
  ProbeFacts facts;
  facts.device_id = device;
  facts.agp_capability = agp;
  facts.pcie_capability = pcie;
  AmdRadeonChip chip;
  if (!AmdRadeonChip::identify(facts, &chip)) printf("FAILED: device 0x%04x not identified\n", device), ++g_failed;
  return chip;
}

AmdRadeonChip of(Family family, uint32_t flags = flag::kPcie) { return AmdRadeonChip(family, flags, 0x1234); }

void table() {
  DeviceEntry entry{};
  uint32_t count = 0;
  uint32_t previous = 0;
  for (uint32_t i = 0; device_at(i, &entry); ++i) {
    CHECK(i == 0 || entry.device > previous);
    previous = entry.device;
    DeviceEntry found{};
    CHECK(find_device(entry.device, &found) && found.family == entry.family && found.flags == entry.flags);
    ++count;
  }
  CHECK(count == kDeviceCount);
  CHECK(!device_at(kDeviceCount, &entry));
  // Rows taken from the companion table.
  CHECK(find_device(0x5144, &entry) && entry.family == static_cast<uint8_t>(Family::R100) && entry.flags == flag::kSingleCrtc);
  CHECK(find_device(0x1304, &entry) && entry.family == static_cast<uint8_t>(Family::Kaveri) &&
        entry.flags == (flag::kMobility | flag::kNewMemoryMap | flag::kIgp));
  CHECK(find_device(0x3150, &entry) && entry.family == static_cast<uint8_t>(Family::RV380) && entry.flags == flag::kMobility);
  CHECK(find_device(0x6798, &entry) && entry.family == static_cast<uint8_t>(Family::Tahiti));
  CHECK(find_device(0x67B9, &entry) && entry.family == static_cast<uint8_t>(Family::Hawaii));
  CHECK(find_device(0x9999, &entry) && entry.family == static_cast<uint8_t>(Family::Aruba));
  CHECK(find_device(0x983f, &entry) && entry.family == static_cast<uint8_t>(Family::Kabini));
  // Not a Radeon of this range: the lowest and highest neighbours, an amdgpu-only part, and the ends of the ID space.
  CHECK(!find_device(0x1303, &entry));
  CHECK(!find_device(0x0000, &entry));
  CHECK(!find_device(0xffff, &entry));
  CHECK(!find_device(0x7300, &entry));
  ProbeFacts facts;
  facts.device_id = 0x7300;
  AmdRadeonChip chip;
  CHECK(!AmdRadeonChip::identify(facts, &chip));
  CHECK(family_name(Family::R100)[0] == 'R' && family_name(Family::Mullins)[0] == 'M');
}

void bus_flags() {
  AmdRadeonChip agp = chip_of(0x5144, true, false);   // R100 on AGP
  CHECK(agp.agp() && !agp.pcie() && !agp.has(flag::kPci));
  AmdRadeonChip pci = chip_of(0x5144, false, false);
  CHECK(pci.has(flag::kPci) && !pci.agp() && !pci.pcie());
  AmdRadeonChip pcie = chip_of(0x6798, false, true);
  CHECK(pcie.pcie() && !pcie.agp());
  // An IGP of RS400 and later is never AGP, even with an AGP capability: then PCIE or PCI.
  AmdRadeonChip igp = chip_of(0x5a41, true, true);    // RS400
  CHECK(igp.igp() && !igp.agp() && igp.pcie());
  AmdRadeonChip igp_pci = chip_of(0x5a41, true, false);
  CHECK(!igp_pci.agp() && igp_pci.has(flag::kPci));
  // An IGP before RS400 keeps it.
  AmdRadeonChip rs300 = chip_of(0x5834, true, false);
  CHECK(rs300.igp() && rs300.agp());
  // AGP capability wins over PCIE.
  AmdRadeonChip both = chip_of(0x4144, true, true);   // R300
  CHECK(both.agp() && !both.pcie());
  // 7.1 step 7: dropping AGP.
  both.drop_agp(true);
  CHECK(!both.agp() && both.pcie());
  both.drop_agp(false);
  CHECK(both.has(flag::kPci) && !both.pcie());
  // PX: ATPX present unless the board is on the quirk list.
  ProbeFacts facts;
  facts.device_id = 0x6760;
  facts.atpx = true;
  facts.pcie_capability = true;
  AmdRadeonChip px;
  CHECK(AmdRadeonChip::identify(facts, &px) && px.has(flag::kPx));
  facts.subsystem_vendor = 0x1025;
  facts.subsystem_device = 0x0672;
  CHECK(AmdRadeonChip::identify(facts, &px) && !px.has(flag::kPx));
  CHECK(AmdRadeonChip::px_quirk(0x6741, 0x1043, 0x108c) && AmdRadeonChip::px_quirk(0x6840, 0x1043, 0x2123) && !AmdRadeonChip::px_quirk(0x6840, 0x1043, 0x2124));
  facts.atpx = false;
  facts.subsystem_vendor = 0;
  CHECK(AmdRadeonChip::identify(facts, &px) && !px.has(flag::kPx));
}

void predicates() {
  CHECK(of(Family::RS480).legacy_display() && !of(Family::RS480).avivo());
  CHECK(of(Family::RS600).avivo() && !of(Family::RS600).legacy_display());
  CHECK(of(Family::RS600).dce2() && of(Family::RS690).dce2() && of(Family::RS740).dce2() && !of(Family::RV515).dce2() &&
        !of(Family::R580).dce2() && of(Family::R600).dce2() && of(Family::Mullins).dce2());
  CHECK(of(Family::RV635).dce3() && of(Family::RV620).dce3() && !of(Family::RV670).dce3() && !of(Family::R600).dce3());
  CHECK(of(Family::RV730).dce32() && !of(Family::RV770).dce32() && of(Family::RV710).dce32());
  CHECK(of(Family::Cedar).dce4() && !of(Family::RV740).dce4());
  CHECK(of(Family::Palm, flag::kIgp).dce41() && !of(Family::Palm).dce41() && !of(Family::Hemlock, flag::kIgp).dce41());
  CHECK(of(Family::Barts).dce5() && !of(Family::Sumo2).dce5());
  CHECK(of(Family::Aruba).dce6() && !of(Family::Cayman).dce6());
  CHECK(of(Family::Aruba, flag::kIgp).dce61() && !of(Family::Tahiti).dce61());
  CHECK(of(Family::Oland).dce64() && !of(Family::Verde).dce64());
  CHECK(!of(Family::Hainan).has_display() && of(Family::Oland).has_display());
  CHECK(of(Family::Bonaire).dce8() && !of(Family::Hainan).dce8());
  CHECK(of(Family::Kaveri).dce81() && of(Family::Bonaire).dce82() && of(Family::Kabini).dce83() && of(Family::Mullins).dce83() &&
        !of(Family::Hawaii).dce83());
  CHECK(chip_of(0x515e).rn50() && chip_of(0x5969).rn50() && !chip_of(0x5159).rn50());
  for (Family f : {Family::RV100, Family::RV200, Family::RS100, Family::RS200, Family::RV250, Family::RV280, Family::RS300}) CHECK(of(f).rv100_class());
  CHECK(!of(Family::R200).rv100_class() && !of(Family::R100).rv100_class());
  for (Family f : {Family::R300, Family::RV350, Family::R350, Family::RV380, Family::R420, Family::R423, Family::RV410, Family::RS400, Family::RS480})
    CHECK(of(f).r300_class());
  CHECK(!of(Family::RS600).r300_class() && !of(Family::RV280).r300_class());
  for (uint16_t d : {0x9441, 0x9443, 0x944B, 0x9506, 0x9509, 0x950F, 0x689C, 0x689D}) CHECK(AmdRadeonChip(Family::RV770, 0, d).x2_board());
  CHECK(!AmdRadeonChip(Family::RV770, 0, 0x9440).x2_board());
  for (uint16_t d : {0x6849, 0x6850, 0x6858, 0x6859, 0x6840, 0x6841, 0x6842, 0x6843}) CHECK(AmdRadeonChip(Family::Turks, 0, d).lombok());
  CHECK(!AmdRadeonChip(Family::Turks, 0, 0x6849 + 1).lombok());
}

void engines() {
  struct Row {
    Family family;
    uint32_t crtcs;
    bool uvd, vce;
  };
  const Row rows[] = {
      {Family::R100, 2, false, false},   {Family::R600, 2, false, false},    {Family::RV610, 2, true, false},   {Family::RV635, 2, true, false},
      {Family::RV670, 2, true, false},   {Family::RS780, 2, true, false},    {Family::RV770, 2, true, false},   {Family::RV740, 2, true, false},
      {Family::Cedar, 4, true, false},   {Family::Redwood, 6, true, false},  {Family::Hemlock, 6, true, false}, {Family::Palm, 2, true, false},
      {Family::Sumo2, 2, true, false},   {Family::Caicos, 4, true, false},   {Family::Barts, 6, true, false},   {Family::Turks, 6, true, false},
      {Family::Cayman, 6, true, false},  {Family::Aruba, 4, true, true},     {Family::Tahiti, 6, true, true},   {Family::Verde, 6, true, true},
      {Family::Oland, 2, true, false},   {Family::Hainan, 0, false, false},  {Family::Bonaire, 6, true, true},  {Family::Hawaii, 6, true, true},
      {Family::Kaveri, 4, true, true},   {Family::Kabini, 2, true, true},    {Family::Mullins, 2, true, true},
  };
  for (const Row& row : rows) {
    const AmdRadeonChip chip = of(row.family);
    CHECK(chip.crtc_count() == row.crtcs);
    CHECK(chip.has_uvd() == row.uvd);
    CHECK(chip.has_vce() == row.vce);
  }
  CHECK(of(Family::Tahiti, flag::kSingleCrtc).crtc_count() == 1);
  for (uint16_t d : {0x9616, 0x9611, 0x9613, 0x9711, 0x9713}) CHECK(!AmdRadeonChip(Family::RS780, flag::kIgp, d).has_uvd());
  CHECK(AmdRadeonChip(Family::RS880, flag::kIgp, 0x9710).has_uvd());
}

void resources() {
  CHECK(of(Family::Hawaii).register_bar() == 5 && of(Family::Oland).register_bar() == 2 && of(Family::Bonaire).has_doorbells() &&
        !of(Family::Hainan).has_doorbells());
  CHECK(of(Family::RS740, flag::kPci).dma_address_bits() == 32);
  CHECK(of(Family::R600, flag::kPci).dma_address_bits() == 40);
  CHECK(of(Family::R300, flag::kAgp).dma_address_bits() == 32);
  CHECK(of(Family::RV770, flag::kAgp).dma_address_bits() == 32);
  CHECK(of(Family::R300, flag::kPcie).dma_address_bits() == 40);
  CHECK(of(Family::Cayman).gpu_address_bits() == 40 && of(Family::Barts).gpu_address_bits() == 36 && of(Family::Cedar).gpu_address_bits() == 36 &&
        of(Family::RV740).gpu_address_bits() == 32);
  CHECK(of(Family::Cedar).gpu_address_mask() == 0xFFFFFFFFFull);
  CHECK(of(Family::R100).scratch_register_count() == 5 && of(Family::R300).scratch_register_count() == 7);
  CHECK(of(Family::R420).max_framebuffer_dimension() == 4096 && of(Family::RS600).max_framebuffer_dimension() == 8192 &&
        of(Family::Barts).max_framebuffer_dimension() == 16384);
  CHECK(of(Family::Hawaii).max_cursor_size() == 128 && of(Family::Oland).max_cursor_size() == 64);
  CHECK(of(Family::R420).vblank_counter_bits() == 21 && of(Family::RS600).vblank_counter_bits() == 24);
}

void configuration() {
  CHECK(gart_size_mib(of(Family::Tahiti), 0) == 2048 && gart_size_mib(of(Family::RV770), 0) == 1024 && gart_size_mib(of(Family::RV740), 0) == 1024 &&
        gart_size_mib(of(Family::RV635), 0) == 512);
  CHECK(gart_size_mib(of(Family::R100), 64) == 64 && gart_size_mib(of(Family::R100), 32) == 32);
  CHECK(gart_size_mib(of(Family::R100), 16) == 512 && gart_size_mib(of(Family::R100), 48) == 512);

  VmGeometry vm = vm_geometry(0, -1);
  CHECK(vm.size_gib == 8 && vm.block_size == 12 && vm.max_pfn == (8ull << 18));
  vm = vm_geometry(16, -1);
  CHECK(vm.size_gib == 16 && vm.block_size == 12);   // bits 22: (22 + 3) / 2
  vm = vm_geometry(1024, -1);
  CHECK(vm.size_gib == 1024 && vm.block_size == 15 && vm.max_pfn == (1024ull << 18));
  vm = vm_geometry(1, -1);
  CHECK(vm.block_size == 9);
  vm = vm_geometry(4, -1);
  CHECK(vm.block_size == 11);
  vm = vm_geometry(3, -1);                           // invalid: 4 GiB
  CHECK(vm.size_gib == 4 && vm.block_size == 11);
  vm = vm_geometry(2048, -1);
  CHECK(vm.size_gib == 4);
  CHECK(vm_geometry(8, 5).block_size == 9);
  CHECK(vm_geometry(8, 25).block_size == 9);
  CHECK(vm_geometry(8, 13).block_size == 13);
  CHECK(vm_geometry(1, 10).block_size == 10);        // 2^10 == 1 * 1024: allowed
  CHECK(vm_geometry(1, 11).block_size == 9);         // 2^11 > 1024: falls back
  CHECK(vm_geometry(1024, 20).block_size == 20);
  CHECK(vm_geometry(1024, 24).block_size == 9);   // 2^24 > 1024 * 1024

  // MSI (section 14).
  CHECK(of(Family::RV350).interrupt_mode() == InterruptMode::Legacy);
  CHECK(of(Family::RV380).interrupt_mode() == InterruptMode::Msi);
  CHECK(of(Family::RV380, flag::kAgp).interrupt_mode() == InterruptMode::Legacy);
  CHECK(of(Family::RS690, flag::kIgp).interrupt_mode() == InterruptMode::Msi);
  CHECK(of(Family::RV515).interrupt_mode() == InterruptMode::Legacy);
  CHECK(of(Family::RS780, flag::kIgp).interrupt_mode() == InterruptMode::Legacy);
  CHECK(of(Family::Palm, flag::kIgp).interrupt_mode() == InterruptMode::Msi);
  CHECK(of(Family::RS740, flag::kIgp).interrupt_mode() == InterruptMode::Legacy);
  CHECK(AmdRadeonChip(Family::RS740, flag::kIgp, 0x791f, 0x103c, 0x30c2).interrupt_mode() == InterruptMode::Msi);
  CHECK(AmdRadeonChip(Family::RS740, flag::kIgp, 0x791f, 0x1028, 0x01fd).interrupt_mode() == InterruptMode::Msi);
  CHECK(AmdRadeonChip(Family::RS740, flag::kIgp, 0x791f, 0x1028, 0x01fe).interrupt_mode() == InterruptMode::Legacy);

  // Power method (section 15.2).
  CHECK(of(Family::R600).power_method(DpmRequest::On, true, true) == PowerMethod::Profile);
  CHECK(of(Family::R420).power_method(DpmRequest::On, true, true, true) == PowerMethod::DynamicProfile);
  CHECK(of(Family::RV610).power_method(DpmRequest::Automatic, true, true) == PowerMethod::Profile);
  CHECK(of(Family::RV610).power_method(DpmRequest::On, true, true) == PowerMethod::Dpm);
  CHECK(of(Family::RV770).power_method(DpmRequest::On, true, false) == PowerMethod::Profile);   // discrete RV770 needs SMC
  CHECK(of(Family::RS780, flag::kIgp).power_method(DpmRequest::On, true, false) == PowerMethod::Dpm);
  CHECK(of(Family::RV730).power_method(DpmRequest::Automatic, true, true) == PowerMethod::Dpm);
  CHECK(of(Family::RV730).power_method(DpmRequest::Off, true, true) == PowerMethod::Profile);
  CHECK(of(Family::RV730).power_method(DpmRequest::Automatic, false, true) == PowerMethod::Profile);
  CHECK(of(Family::Tahiti).power_method(DpmRequest::Automatic, true, false) == PowerMethod::Profile);
  CHECK(of(Family::Kaveri, flag::kIgp).power_method(DpmRequest::Automatic, true, false) == PowerMethod::Dpm);
  CHECK(AmdRadeonChip(Family::Caicos, 0, 0x6759, 0x1682, 0x3195).power_method(DpmRequest::Automatic, true, true) == PowerMethod::Profile);
  CHECK(AmdRadeonChip(Family::Caicos, 0, 0x6759, 0x1682, 0x3195).power_method(DpmRequest::On, true, true) == PowerMethod::Dpm);
  CHECK(AmdRadeonChip::dpm_quirk(0x6840, 0x1179, 0xfb81));

  // Write-back (7.4).
  CHECK(!of(Family::RV280).writeback_enabled() && of(Family::R300).writeback_enabled() && !of(Family::R300, flag::kAgp).writeback_enabled());
  CHECK(!of(Family::R420).writeback_events() && of(Family::R600).writeback_events() && !of(Family::RV770, flag::kAgp).writeback_events());
  CHECK(of(Family::Palm, flag::kAgp | flag::kIgp).writeback_enabled() && of(Family::Palm, flag::kAgp | flag::kIgp).writeback_events());

  CHECK(of(Family::Turks, flag::kMobility).needs_dpm_restart() && !of(Family::Turks).needs_dpm_restart() &&
        !of(Family::Caicos, flag::kMobility).needs_dpm_restart());
  CHECK(of(Family::Cedar).accel_working_query_answers_no() && of(Family::Hemlock).accel_working_query_answers_no() &&
        !of(Family::Palm).accel_working_query_answers_no() && !of(Family::RV740).accel_working_query_answers_no());
  CHECK(of(Family::RV200).pll_dummy_reads() && of(Family::RS200).pll_dummy_reads() && !of(Family::RV100).pll_dummy_reads());
  CHECK(of(Family::RV100).pll_delay() && of(Family::RS100).pll_delay() && of(Family::RS200).pll_delay() && !of(Family::RV200).pll_delay());
}

}  // namespace

int main() {
  table();
  bus_flags();
  predicates();
  engines();
  resources();
  configuration();
  if (g_failed) {
    printf("AmdRadeonFamilyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonFamilyTest: all passed\n");
  return 0;
}
