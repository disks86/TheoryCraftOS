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

// Identification of R300-R500 and RS4xx-RS7xx chips (AMD/R300/AmdR300Family) against docs/Hardware/AMD/R300.md 1, 3.2, 4, 7.4, 7.5,
// 8 and 17.3: the generated device table, groups, capabilities, bus and GART choice, pipes, clock force bits, firmware names and the
// safe-register bitmaps.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"

using namespace hardware;
using namespace hardware::amd_r300;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

AmdR300Chip make(uint16_t id, BusFacts bus = {}) {
  AmdR300Chip chip;
  const bool ok = AmdR300Chip::identify(id, bus, &chip);
  CHECK(ok);
  return chip;
}

BusFacts pcie() { BusFacts b; b.pcie_capability = true; return b; }
BusFacts agp(bool requested) { BusFacts b; b.agp_capability = true; b.agp_requested = requested; return b; }

void test_table() {
  CHECK(kDeviceCount == 205);
  DeviceRecord previous{}, record{};
  for (uint32_t i = 0; i < kDeviceCount; ++i) {
    CHECK(device_at(i, &record));
    if (i > 0) CHECK(record.device > previous.device);   // sorted, no duplicates
    Group group;
    CHECK(group_of(static_cast<Family>(record.family), &group));
    CHECK(record.mesa <= static_cast<uint8_t>(MesaFamily::R580));
    CHECK(record.name != nullptr && record.name[0] != 0);
    DeviceRecord found{};
    CHECK(find_device(record.device, &found) && found.family == record.family && found.mesa == record.mesa);
    previous = record;
  }
  CHECK(!device_at(kDeviceCount, &record));
  CHECK(!find_device(0x0000, &record));
  CHECK(!find_device(0x9440, &record));   // an R700 ID: not this unit's
  AmdR300Chip chip;
  CHECK(!AmdR300Chip::identify(0x1234, {}, &chip));
}

void test_families_and_groups() {
  CHECK(make(0x4E44).family() == Family::R300 && make(0x4E44).group() == Group::R300);
  CHECK(make(0x4148).family() == Family::R350);
  CHECK(make(0x5460).family() == Family::RV380 && make(0x5460).mesa_family() == MesaFamily::RV370 && make(0x5460).mobility());
  CHECK(make(0x4A48).group() == Group::R400);
  CHECK(make(0x5548).group() == Group::R400);
  CHECK(make(0x5A41).group() == Group::Rs400 && make(0x5A41).igp());
  CHECK(make(0x5A61).mesa_family() == MesaFamily::RC410 && make(0x5A61).family() == Family::RS400);
  CHECK(make(0x5954).group() == Group::Rs400);
  CHECK(make(0x7941).group() == Group::Rs600);
  CHECK(make(0x791E).group() == Group::Rs690 && make(0x796C).group() == Group::Rs690);
  CHECK(make(0x7140).group() == Group::Rv515);
  CHECK(make(0x7100).group() == Group::R520 && make(0x71C0).group() == Group::R520 && make(0x7240).group() == Group::R520);
  CHECK(make(0x7281).group() == Group::R520);
  CHECK(strcmp(group_name(Group::Rs690), "RS690") == 0 && strcmp(mesa_family_name(MesaFamily::RC410), "RC410") == 0);

  CHECK(make(0x4E44).legacy_display() && !make(0x5A41).avivo() && make(0x7941).avivo() && make(0x7140).avivo());
  CHECK(make(0x4E44).scissor_offset() == 1440 && make(0x791E).scissor_offset() == 1440 && make(0x7140).scissor_offset() == 0);
  CHECK(make(0x7140).pvs_constant_start() == 1024 && make(0x4E44).pvs_constant_start() == 512);
  CHECK(make(0x7140).pvs_max_instructions() == 1024 && make(0x4A48).pvs_max_instructions() == 256);
}

void test_capabilities() {
  const Capabilities r300 = make(0x4E44).capabilities();
  CHECK(r300.vertex_fpus == 4 && r300.cmask && r300.hiz_ram_dwords == 10240 && r300.zmask_ram_dwords == 4096 && r300.second_pipe_bit == 3);
  CHECK(!r300.zcomp_8x8 && !r300.ati2n && r300.max_render_dim == 2560);
  const Capabilities rv370 = make(0x5B60).capabilities();
  CHECK(rv370.vertex_fpus == 2 && !rv370.cmask && rv370.hiz_ram_dwords == 0 && rv370.zmask_ram_dwords == 5120 && rv370.second_pipe_bit == 3);
  CHECK(rv370.zcomp_8x8 && rv370.half_float_vertex);
  const Capabilities rs400 = make(0x5A41).capabilities();
  CHECK(rs400.vertex_fpus == 0 && !make(0x5A41).has_vertex_engine() && rs400.zmask_ram_dwords == 0);
  CHECK(make(0x5A61).capabilities().zmask_ram_dwords == 5120);
  const Capabilities r420 = make(0x4A48).capabilities();
  CHECK(r420.vertex_fpus == 6 && r420.second_pipe_bit == 1 && r420.ati2n && !r420.ati1n && r420.dxtc_swizzle && r420.max_render_dim == 4021);
  const Capabilities rv530 = make(0x71C0).capabilities();
  CHECK(rv530.vertex_fpus == 5 && rv530.hiz_ram_dwords == 15360 && rv530.two_z_pipes_possible && rv530.ati1n && rv530.max_render_dim == 4096);
  CHECK(make(0x7100).capabilities().us_format0 && !make(0x71C0).capabilities().us_format0);
  CHECK(make(0x7941).capabilities().vertex_fpus == 0 && make(0x7941).r400_class_pixels());
  CHECK(make(0x7240).capabilities().vertex_fpus == 8);
}

void test_bus() {
  // 4: AGP only when asked; the fallback GART on an AGP card run without AGP.
  CHECK(make(0x4E44, agp(true)).bus_type() == BusType::Agp && make(0x4E44, agp(true)).gart_kind() == GartKind::Agp);
  CHECK(make(0x4E44, agp(false)).bus_type() == BusType::Pci && make(0x4E44, agp(false)).gart_kind() == GartKind::Pci);
  CHECK(make(0x4A48, agp(false)).gart_kind() == GartKind::Pci);
  CHECK(make(0x5657, agp(false)).gart_kind() == GartKind::Pcie);   // RV410
  CHECK(make(0x3E50, agp(false)).gart_kind() == GartKind::Pcie);   // RV380
  CHECK(make(0x5548, agp(false)).gart_kind() == GartKind::Pcie);   // R423
  CHECK(make(0x7140, agp(false)).gart_kind() == GartKind::Pcie);
  CHECK(make(0x5B60, pcie()).bus_type() == BusType::Pcie && make(0x5B60, pcie()).gart_kind() == GartKind::Pcie);
  CHECK(make(0x4E44).bus_type() == BusType::Pci);
  // IGPs never use AGP; their own GARTs.
  CHECK(make(0x5A41, agp(true)).bus_type() != BusType::Agp && make(0x5A41, agp(true)).gart_kind() == GartKind::Chipset);
  CHECK(make(0x791E, pcie()).gart_kind() == GartKind::Chipset && make(0x7941, pcie()).gart_kind() == GartKind::Rs600);
  CHECK(make(0x5A41).radeon().has(amd_radeon::flag::kIgpGart) && make(0x5A41).radeon().has(amd_radeon::flag::kIgp));
  CHECK(make(0x4E44, agp(true)).radeon().has(amd_radeon::flag::kAgp));
  CHECK(make(0x5B60, pcie()).dma_address_bits() == 40 && make(0x4E44, agp(true)).dma_address_bits() == 32 && make(0x4E44).dma_address_bits() == 32);
  CHECK(make(0x5A41).dma_address_bits() == 40);
  CHECK(make(0x4E44).bus_master_disable_bit() == (1u << 6) && make(0x791E).bus_master_disable_bit() == (1u << 14) &&
        make(0x5A41).bus_master_disable_bit() == (1u << 6));
  CHECK(make(0x4E44).pcie_index_mask() == 0xFF && make(0x7140).pcie_index_mask() == 0x7FF);
}

void test_access_choices() {
  CHECK(make(0x4E44).mc_space() == McSpace::Mmio && make(0x4A48).mc_space() == McSpace::R420 && make(0x5A41).mc_space() == McSpace::Rs400);
  CHECK(make(0x7941).mc_space() == McSpace::Rs600 && make(0x791E).mc_space() == McSpace::Rs690 && make(0x7140).mc_space() == McSpace::Rv515);
  CHECK(make(0x7100).mc_space() == McSpace::Rv515);
  CHECK(make(0x4E44).mc_status_register() == 0x150 && make(0x4E44).mc_idle_mask() == (1u << 4));
  CHECK(make(0x5A41).mc_status_register() == 0x150 && make(0x5A41).mc_idle_mask() == (1u << 2));
  CHECK(make(0x7140).mc_status_register() == 0x08 && make(0x7140).mc_idle_mask() == (1u << 4));
  CHECK(make(0x7100).mc_status_register() == 0x00 && make(0x7100).mc_idle_mask() == (1u << 1));
  CHECK(make(0x7941).mc_status_register() == 0x00 && make(0x7941).mc_idle_mask() == 1u);
  CHECK(make(0x791E).mc_status_register() == 0x90 && make(0x791E).mc_idle_mask() == 1u);
}

void test_pipes_and_clocks() {
  CHECK(make(0x4E44).pipes_from_device_id() == 2 && make(0x4144).pipes_from_device_id() == 1);
  CHECK(make(0x4148).pipes_from_device_id() == 1 && make(0x4E50).pipes_from_device_id() == 1);
  CHECK(make(0x4A48).pipes_from_pipe_select(0x3000) == 4 && make(0x4A48).pipes_from_pipe_select(0x1000) == 2);
  CHECK(make(0x5E4C).pipes_from_pipe_select(0x3000) == 1 && make(0x5E4F).pipes_from_pipe_select(0x2000) == 1);
  CHECK(make(0x71C0).z_pipes_from_pipe_select2(3) == 2 && make(0x71C0).z_pipes_from_pipe_select2(1) == 1);
  CHECK(make(0x7100).z_pipes_from_pipe_select2(3) == 1);
  CHECK(AmdR300Chip::tile_pipe_code(1) == 0 && AmdR300Chip::tile_pipe_code(2) == 3 && AmdR300Chip::tile_pipe_code(3) == 6 &&
        AmdR300Chip::tile_pipe_code(4) == 7);
  CHECK(make(0x4E44).gpu_init_variant() == GpuInitVariant::R300 && make(0x5A41).gpu_init_variant() == GpuInitVariant::R300);
  CHECK(make(0x4A48).gpu_init_variant() == GpuInitVariant::R420Pipes && make(0x7140).gpu_init_variant() == GpuInitVariant::Rv515);
  CHECK(make(0x71C0).gpu_init_variant() == GpuInitVariant::R520 && make(0x791E).gpu_init_variant() == GpuInitVariant::IgpR420);
  constexpr uint32_t cp = 1u << 16, vip = 1u << 23, vap = 1u << 21, px = 1u << 26, tx = 1u << 27;
  CHECK(make(0x4E44).sclk_force_bits() == (cp | vip));
  CHECK(make(0x4E50).sclk_force_bits() == (cp | vip | vap) && make(0x5B60).sclk_force_bits() == (cp | vip | vap));
  CHECK(make(0x4A48).sclk_force_bits() == (cp | vip | px | tx));
  CHECK(make(0x5548).sclk_force_bits() == (cp | vip) && make(0x5A41).sclk_force_bits() == (cp | vip));
  CHECK(!make(0x5A41).uses_dyn_cntl_clock_force() && make(0x7941).uses_dyn_cntl_clock_force() && make(0x7140).uses_dyn_cntl_clock_force());
  CHECK(make(0x4A48).needs_cp_resync() && !make(0x4E44).needs_cp_resync() && make(0x7941).has_hdmi_block() && !make(0x7140).has_hdmi_block());
  CHECK(make(0x5A41).msi_rearm() == AmdR300Chip::MsiRearm::AicCntl && make(0x791E).msi_rearm() == AmdR300Chip::MsiRearm::BusCntl &&
        make(0x7140).msi_rearm() == AmdR300Chip::MsiRearm::MsiRearmEn);
}

bool name_is(StringView view, const char* text) { return view.size() == strlen(text) && memcmp(view.data(), text, view.size()) == 0; }

void test_firmware_and_safe_lists() {
  CHECK(name_is(make(0x4E44).firmware_name(), "radeon/R300_cp.bin") && name_is(make(0x5A41).firmware_name(), "radeon/R300_cp.bin"));
  CHECK(name_is(make(0x5548).firmware_name(), "radeon/R420_cp.bin") && name_is(make(0x7941).firmware_name(), "radeon/RS600_cp.bin"));
  CHECK(name_is(make(0x796C).firmware_name(), "radeon/RS690_cp.bin") && name_is(make(0x7240).firmware_name(), "radeon/R520_cp.bin"));
  CHECK(make(0x4E44).safe_list() == SafeList::R300 && make(0x4A48).safe_list() == SafeList::R420 && make(0x791E).safe_list() == SafeList::Rs600);
  CHECK(make(0x7140).safe_list() == SafeList::Rv515);

  for (SafeList list : {SafeList::R300, SafeList::R420, SafeList::Rs600, SafeList::Rv515}) {
    const SafeBitmap bitmap = safe_bitmap(list);
    CHECK(bitmap.words.size() == (bitmap.limit >> 7) + 1);
    // The count of clear bits up to the limit is the number of listed registers.
    uint32_t safe = 0;
    for (uint32_t offset = 0; offset <= bitmap.limit; offset += 4) safe += register_is_safe(list, offset);
    CHECK(safe == bitmap.safe_count);
    CHECK(!register_is_safe(list, bitmap.limit + 4) && !register_is_safe(list, 0xFFFFFFFCu) && !register_is_safe(list, 0x4002));
  }
  CHECK(safe_bitmap(SafeList::R300).limit == 0x4F60 && safe_bitmap(SafeList::Rv515).limit == 0x6D40);
  CHECK(safe_bitmap(SafeList::R300).safe_count == 713 && safe_bitmap(SafeList::Rv515).safe_count == 495);
  // CP_RB_BASE is never safe; the scratch registers are not either (only the checker may write them).
  CHECK(!register_is_safe(SafeList::R300, 0x0700) && !register_is_safe(SafeList::Rv515, 0x0700));
}

}  // namespace

int main() {
  test_table();
  test_families_and_groups();
  test_capabilities();
  test_bus();
  test_access_choices();
  test_pipes_and_clocks();
  test_firmware_and_safe_lists();
  if (g_failed) {
    printf("AmdR300FamilyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300FamilyTest: all passed\n");
  return 0;
}
