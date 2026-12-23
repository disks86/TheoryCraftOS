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

// The NvTuring chip table against docs/Hardware/Nvidia/TuringAndLater.md sections 1.1 to 1.3, 3, 4, 5.6, 7.3, 10.5, 11.1, 12 and 13.1,
// the BOOT_0 / BOOT_42 decoders and the identification sequence against a register model, and the agreement of the table with the
// chip tables of the two wave 1 units it sits beside (MemoryAndFifo's channel classes and generations, GspRm's chip list and display flag).
#include "FakeNvTuringCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"

using namespace hardware::nv_turing;

namespace {

// BOOT_0 as a Turing-or-later chip reports it: bits 28:24 and 8 the architecture, 23:20 the implementation.
uint32_t boot0_for(uint16_t chipset, uint8_t rev) {
  const uint32_t arch = chipset >> 4;
  return ((arch & 0x1f) << 24) | (((arch >> 5) & 1) << 8) | ((chipset & 0xf) << 20) | rev;
}
uint32_t boot42_for(uint16_t chipset) { return (uint32_t{chipset} << 20) | (0xa << 16) | (0x1 << 12); }

void decoders() {
  // nouveau's formula: (BOOT_0 & 0x1ff00000) >> 20.
  const NvTuringBoot0 b = nv_turing_decode_boot0(0x164000a1);
  CHECK(b.chipset == 0x164);
  CHECK(b.chiprev == 0xa1);
  CHECK(!b.pre_nv10);
  CHECK(!b.pre_fermi);
  CHECK(nv_turing_decode_boot0(0x000000ff).pre_nv10);
  CHECK(nv_turing_decode_boot0(0x0b000000).pre_fermi);     // ARCHITECTURE_0 0xb, ARCHITECTURE_1 0
  CHECK(!nv_turing_decode_boot0(0x0b000100).pre_fermi);    // ARCHITECTURE_1 set
  CHECK(!nv_turing_decode_boot0(0x0c000000).pre_fermi);
  // nova-core: chipset = ARCHITECTURE << 4 | IMPLEMENTATION; revisions in 19:16 and 15:12.
  const NvTuringBoot42 b42 = nv_turing_decode_boot42(0x1b2a5000 | (0x3fu << 30));
  CHECK(b42.architecture == 0x1b);
  CHECK(b42.implementation == 0x2);
  CHECK(b42.major_revision == 0xa);
  CHECK(b42.minor_revision == 0x5);
  CHECK(b42.chipset == 0x1b2);
}

void sm_rule() {
  struct Row {
    uint16_t chipset;
    uint8_t sm;
  };
  static const Row rows[] = {{0x15f, 0}, {0x160, 75}, {0x168, 75}, {0x16f, 75}, {0x170, 80}, {0x171, 80}, {0x172, 86}, {0x177, 86},
                             {0x17b, 87}, {0x17f, 86}, {0x180, 90}, {0x18f, 90}, {0x190, 89}, {0x197, 89}, {0x1a0, 100}, {0x1af, 100},
                             {0x1b0, 120}, {0x1b7, 120}};
  for (const Row& r : rows) CHECK(nv_turing_sm_version(r.chipset) == r.sm);
  for (const NvTuringChip& c : nv_turing_chips()) CHECK(c.sm == nv_turing_sm_version(c.chipset));
}

void occupancy() {
  const NvTuringOccupancy* o75 = nv_turing_occupancy(75);
  CHECK(o75 && o75->max_warps_per_sm == 32 && o75->max_workgroups_per_sm == 16 && o75->max_shared_bytes_per_workgroup() == 64 * 1024);
  const NvTuringOccupancy* o86 = nv_turing_occupancy(86);
  CHECK(o86 && o86->max_warps_per_sm == 48 && o86->shared_config_count == 6 && o86->shared_kib[0] == 0 && o86->shared_kib[5] == 100);
  const NvTuringOccupancy* o87 = nv_turing_occupancy(87);
  CHECK(o87 && o87->max_warps_per_sm == 48 && o87->max_workgroups_per_sm == 16 && o87->max_shared_bytes_per_workgroup() == 164 * 1024);
  const NvTuringOccupancy* o89 = nv_turing_occupancy(89);
  CHECK(o89 && o89->max_workgroups_per_sm == 24);
  const NvTuringOccupancy* o90 = nv_turing_occupancy(90);
  CHECK(o90 && o90->max_warps_per_sm == 64 && o90->max_shared_bytes_per_workgroup() == 228 * 1024);
  const NvTuringOccupancy* o100 = nv_turing_occupancy(100);
  CHECK(o100 && o100->shared_config_count == 10);
  const NvTuringOccupancy* o120 = nv_turing_occupancy(120);
  CHECK(o120 && o120->max_warps_per_sm == 48 && o120->max_workgroups_per_sm == 24 && o120->max_shared_bytes_per_workgroup() == 100 * 1024);
  CHECK(nv_turing_occupancy(70) == nullptr);
  // Every chip has its row, and the configurations ascend.
  for (const NvTuringChip& c : nv_turing_chips()) {
    const NvTuringOccupancy* o = nv_turing_occupancy(c.sm);
    CHECK(o != nullptr);
    if (!o) continue;
    for (uint32_t i = 1; i < o->shared_config_count; ++i) CHECK(o->shared_kib[i] > o->shared_kib[i - 1]);
  }
}

void table_rows() {
  CHECK(nv_turing_chips().size() == 24);   // the 24 rows of 1.1
  const NvTuringChip* tu104 = nv_turing_find_chip(0x164);
  CHECK(tu104 && StringView(tu104->name) == StringView("TU104"));
  CHECK(tu104 && tu104->copy_mask == 0x1f && tu104->nvdec_mask == 0x3 && tu104->nvenc_mask == 0x1 && tu104->display && tu104->non_gsp_path);
  const NvTuringChip* tu106 = nv_turing_find_chip(0x166);
  CHECK(tu106 && tu106->nvdec_mask == 0x7);
  const NvTuringChip* tu117 = nv_turing_find_chip(0x167);
  CHECK(tu117 && tu117->family == NvTuringFamily::Tu11x);   // "GSP falcon handled like TU116"
  const NvTuringChip* ga100 = nv_turing_find_chip(0x170);
  CHECK(ga100 && !ga100->graphics && !ga100->display && ga100->copy_mask == 0x3ff && ga100->gsp_only());
  CHECK(ga100 && ga100->limits.rm_graphics_objects == 8 && ga100->limits.rm_copy_objects == 10);
  const NvTuringChip* ga102 = nv_turing_find_chip(0x172);
  CHECK(ga102 && ga102->nvdec_mask == 0x3 && ga102->non_gsp_path && ga102->max_gpcs == 7 && ga102->limits.rm_copy_objects == 5);
  const NvTuringChip* gh100 = nv_turing_find_chip(0x180);
  CHECK(gh100 && gh100->fsp_boot && !gh100->display && gh100->gsp_only() && gh100->limits.copy == 10 && gh100->limits.nvdec == 8);
  const NvTuringChip* ad104 = nv_turing_find_chip(0x194);
  CHECK(ad104 && ad104->gsp_only() && !ad104->fsp_boot && ad104->display && ad104->limits.nvjpg == 4 && ad104->limits.copy == 6);
  const NvTuringChip* gb100 = nv_turing_find_chip(0x1a0);
  CHECK(gb100 && gb100->limits.copy == 20 && gb100->limits.nvenc == 4 && gb100->limits.rm_copy_objects == 20 && !gb100->display);
  const NvTuringChip* gb202 = nv_turing_find_chip(0x1b2);
  CHECK(gb202 && gb202->display && gb202->limits.rm_graphics_objects == 4);
  CHECK(nv_turing_find_chip(0x165) == nullptr);
  CHECK(nv_turing_find_chip(0x1b4) == nullptr);
  // Family by chipset & 0x1f0 (1.2).
  for (const NvTuringChip& c : nv_turing_chips()) {
    const uint16_t f = c.chipset & 0x1f0;
    switch (c.family) {
      case NvTuringFamily::Tu10x:
      case NvTuringFamily::Tu11x: CHECK(f == 0x160); break;
      case NvTuringFamily::Ga100:
      case NvTuringFamily::Ga10x: CHECK(f == 0x170); break;
      case NvTuringFamily::Gh100: CHECK(f == 0x180); break;
      case NvTuringFamily::Ad10x: CHECK(f == 0x190); break;
      case NvTuringFamily::Gb10x: CHECK(f == 0x1a0); break;
      case NvTuringFamily::Gb20x: CHECK(f == 0x1b0); break;
    }
    // 1.4: GA100, Ada, Hopper and Blackwell have no non-GSP path.
    const bool non_gsp = c.turing() || c.family == NvTuringFamily::Ga10x;
    CHECK(c.non_gsp_path == non_gsp);
    // 7.3 maxima only for the non-GSP chips.
    CHECK((c.max_gpcs != 0) == non_gsp);
    // Display classes present exactly when the chip has a display (12).
    CHECK(c.display_classes.present() == c.display);
    CHECK(c.classes.twod == 0x902d);
    CHECK(StringView(nv_turing_family_name(c.family)) != StringView("unknown"));
  }
}

void classes() {
  const NvTuringChip* tu = nv_turing_find_chip(0x162);
  CHECK(tu && tu->classes.channel == 0xc46f && tu->classes.threed == 0xc597 && tu->classes.compute == 0xc5c0 && tu->classes.copy == 0xc5b5);
  CHECK(tu && tu->classes.inline_to_memory == 0xa140 && tu->classes.usermode == 0xc461 && tu->classes.nvdec == 0xc4b0 && tu->classes.nvenc == 0xc4b7);
  CHECK(tu && tu->display_classes.display == 0xc570 && tu->display_classes.window == 0xc57e && tu->display_classes.caps == 0xc373);
  const NvTuringChip* ad = nv_turing_find_chip(0x192);
  CHECK(ad && ad->classes.copy == 0xc7b5 && ad->classes.threed == 0xc997);
  CHECK(ad && ad->display_classes.core == 0xc77d && ad->display_classes.window == 0xc67e);   // GA102 window class on Ada
  const NvTuringChip* gb = nv_turing_find_chip(0x1b6);
  CHECK(gb && gb->classes.channel == 0xca6f && gb->classes.threed == 0xce97 && gb->classes.usermode == 0xc761 && gb->classes.inline_to_memory == 0xcd40);
  CHECK(gb && gb->display_classes.caps == 0xca73 && gb->classes.nvdec == 0xcfb0);
  const NvTuringChip* gb10 = nv_turing_find_chip(0x1a2);
  CHECK(gb10 && gb10->classes.channel == 0xc96f && gb10->classes.usermode == 0xc661 && gb10->classes.copy == 0xc9b5);
  // Every class of the chip table that the Commands companion covers is in that family's class list.
  for (const NvTuringChip& c : nv_turing_chips()) {
    CHECK(mthd::defined_in(mthd::host::kClasses, mthd::host::kSetObjectClasses, c.classes.channel) || c.classes.channel == 0xc56f);
    CHECK(mthd::defined_in(mthd::threed::kClasses, mthd::threed::kSetObjectClasses, c.classes.threed));
    CHECK(mthd::defined_in(mthd::compute::kClasses, mthd::compute::kSetObjectClasses, c.classes.compute));
  }
  // The host class list of the companion includes AMPERE_CHANNEL_GPFIFO_A.
  CHECK(mthd::defined_in(mthd::host::kClasses, mthd::host::kSemExecuteClasses, 0xc56f));
  // Methods the companion lists for part of the classes only.
  CHECK(!mthd::defined_in(mthd::host::kClasses, mthd::host::kSemaphoreaClasses, 0xc96f));   // no SEMAPHOREA on Blackwell
  CHECK(mthd::defined_in(mthd::host::kClasses, mthd::host::kMemOpAClasses, 0xc96f));
  CHECK(!mthd::defined_in(mthd::host::kClasses, mthd::host::kMemOpAClasses, 0xca6f));
  CHECK(mthd::defined_in(mthd::compute::kClasses, mthd::compute::kCallMmeMacroClasses, 0xc7c0));
  CHECK(!mthd::defined_in(mthd::compute::kClasses, mthd::compute::kCallMmeMacroClasses, 0xc6c0));
}

void class_pick() {
  // 10.5: highest class per low byte; 0x40 before 0x39 for memory to memory.
  static const uint32_t available[] = {0xc597, 0xc5c0, 0xc5b5, 0xa140, 0x902d, 0x9039, 0xc4b0, 0xc797, 0x1c0c0};
  const ArrayView<const uint32_t> list(available);
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::ThreeD) == 0xc797);
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::Compute) == 0xc5c0);   // 0x1c0c0 is not a 16-bit class
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::Copy) == 0xc5b5);
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::TwoD) == 0x902d);
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::MemoryToMemory) == 0xa140);
  CHECK(nv_turing_pick_class(list, NvTuringClassRole::VideoDecode) == 0xc4b0);
  static const uint32_t old[] = {0x9039};
  CHECK(nv_turing_pick_class(ArrayView<const uint32_t>(old), NvTuringClassRole::MemoryToMemory) == 0x9039);
  CHECK(nv_turing_pick_class(ArrayView<const uint32_t>(old), NvTuringClassRole::ThreeD) == 0);
}

void platform() {
  const NvTuringPlatform tu = nv_turing_platform(*nv_turing_find_chip(0x164));
  CHECK(tu.dma_bits == 47 && tu.pci_config_mirror == 0x088000 && tu.pramin_window_register == 0x001700 && tu.pramin_base_bits == 24);
  CHECK(tu.pramin_has_target && tu.display_fuse_register == 0x021c04 && !tu.vram_from_usable_size && tu.pbdma_stride == 0x2000);
  CHECK(tu.zbc_index_bits == 4 && tu.fsp_boot_status == 0);
  const NvTuringPlatform ga100 = nv_turing_platform(*nv_turing_find_chip(0x170));
  CHECK(ga100.display_fuse_register == 0x820c04 && !ga100.vram_from_usable_size && ga100.pbdma_stride == 0x800);
  const NvTuringPlatform ga102 = nv_turing_platform(*nv_turing_find_chip(0x172));
  CHECK(ga102.vram_from_usable_size && ga102.zbc_index_bits == 5 && ga102.dma_bits == 47);
  const NvTuringPlatform gh = nv_turing_platform(*nv_turing_find_chip(0x180));
  CHECK(gh.dma_bits == 52 && gh.pci_config_mirror == 0x092000 && gh.pramin_window_register == 0x10fd40 && gh.pramin_base_bits == 22);
  CHECK(!gh.pramin_has_target && gh.fsp_boot_status == 0x0200bc);
  const NvTuringPlatform gb = nv_turing_platform(*nv_turing_find_chip(0x1b2));
  CHECK(gb.pramin_base_bits == 23 && gb.fsp_boot_status == 0xad00bc);
  const NvTuringPlatform gb10 = nv_turing_platform(*nv_turing_find_chip(0x1a0));
  CHECK(gb10.fsp_boot_status == 0x0200bc);   // GspRm.md 7.3: GH100 and GB10x
}

void device_ids() {
  CHECK(nv_turing_chipset_from_device_id(0x1e00) == 0x162);
  CHECK(nv_turing_chipset_from_device_id(0x1e7f) == 0x162);
  CHECK(nv_turing_chipset_from_device_id(0x1e80) == 0x164);
  CHECK(nv_turing_chipset_from_device_id(0x1f7f) == 0x166);
  CHECK(nv_turing_chipset_from_device_id(0x1f80) == 0x167);
  CHECK(nv_turing_chipset_from_device_id(0x2184) == 0x168);
  CHECK(nv_turing_chipset_from_device_id(0x2200) == 0);
  CHECK(nv_turing_chipset_from_device_id(0x1dff) == 0);
}

void identify() {
  for (const NvTuringChip& c : nv_turing_chips()) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(boot0_for(c.chipset, 0xa1)).read_only();
    bar0.define(0x000004).reset_value(0);
    bar0.define(0x000a00).reset_value(boot42_for(c.chipset)).read_only();
    NvTuringIdentity id;
    CHECK(nv_turing_identify(bar0, &id) == NvTuringIdentifyStatus::Ok);
    CHECK(id.chip == &c);
    CHECK(id.decoded0.chiprev == 0xa1);
    // BOOT_1 is read before anything else (1.2).
    const auto accesses = bar0.accesses();
    CHECK(!accesses.empty() && accesses[0].offset == 0x000004);
    CHECK(bar0.writes().empty());
  }
  struct Case {
    uint32_t boot0, boot1, boot42;
    NvTuringIdentifyStatus status;
  };
  const Case cases[] = {
      {0xffffffffu, 0, boot42_for(0x164), NvTuringIdentifyStatus::Dead},
      {boot0_for(0x164, 0), 0xffffffffu, boot42_for(0x164), NvTuringIdentifyStatus::Dead},
      {boot0_for(0x164, 0), 0, 0xffffffffu, NvTuringIdentifyStatus::Dead},
      {0x00000011, 0, 0, NvTuringIdentifyStatus::PreNv10},
      {0x04000000, 0, 0, NvTuringIdentifyStatus::PreFermi},
      {boot0_for(0x164, 0), 0, boot42_for(0x166), NvTuringIdentifyStatus::Mismatch},
      {boot0_for(0x140, 0), 0, boot42_for(0x140), NvTuringIdentifyStatus::NotThisFamily},   // GV100
      {boot0_for(0x1c0, 0), 0, boot42_for(0x1c0), NvTuringIdentifyStatus::NotThisFamily},
      {boot0_for(0x165, 0), 0, boot42_for(0x165), NvTuringIdentifyStatus::UnknownChip},
      {boot0_for(0x17b, 0), 0, boot42_for(0x17b), NvTuringIdentifyStatus::UnknownChip},   // Orin is the Tegra unit's
  };
  for (const Case& k : cases) {
    drivertest::RegisterModel bar0("bar0", 0x1000000);
    bar0.define(0x000000).reset_value(k.boot0);
    bar0.define(0x000004).reset_value(k.boot1);
    bar0.define(0x000a00).reset_value(k.boot42);
    NvTuringIdentity id;
    CHECK(nv_turing_identify(bar0, &id) == k.status);
    CHECK(id.chip == nullptr);
    CHECK(StringView(nv_turing_identify_status_name(k.status)).size() > 0);
  }
  drivertest::RegisterModel dead("bar0", 0x1000000);
  dead.set_dead(true);
  NvTuringIdentity id;
  CHECK(nv_turing_identify(dead, &id) == NvTuringIdentifyStatus::Dead);
}

void display_fuse() {
  const NvTuringChip& tu = *nv_turing_find_chip(0x164);
  const NvTuringChip& ga = *nv_turing_find_chip(0x174);
  const NvTuringChip& ga100 = *nv_turing_find_chip(0x170);
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  bar0.define(0x021c04).reset_value(0);
  bar0.define(0x820c04).reset_value(1);
  CHECK(!nv_turing_display_fused_off(tu, bar0));
  CHECK(nv_turing_display_fused_off(ga, bar0));
  bar0.poke(0x021c04, 1);
  bar0.poke(0x820c04, 0);
  CHECK(nv_turing_display_fused_off(tu, bar0));
  CHECK(!nv_turing_display_fused_off(ga, bar0));
  const uint64_t reads = bar0.read_count(0x820c04);
  CHECK(nv_turing_display_fused_off(ga100, bar0));   // no display unit: no read
  CHECK(bar0.read_count(0x820c04) == reads);
  bar0.set_dead(true);
  CHECK(nv_turing_display_fused_off(ga, bar0));
}

// The neighbouring wave 1 tables name the same chips the same way.
void wave1_agreement() {
  using hardware::nv_memfifo::NvMemFifoChip;
  using hardware::nv_memfifo::NvMemFifoGeneration;
  for (const NvTuringChip& c : nv_turing_chips()) {
    NvMemFifoChip m;
    CHECK(hardware::nv_memfifo::nvmf_describe_chip(c.chipset, &m));
    CHECK(m.channel_class == c.classes.channel);
    CHECK(m.gsp_only == c.hopper_or_later());
    CHECK(m.usermode_base == 0 || m.usermode_base == 0xbb0000);
    const NvMemFifoGeneration g = m.generation;
    CHECK(c.turing() == (g == NvMemFifoGeneration::Turing));
    CHECK(c.hopper_or_later() == (g == NvMemFifoGeneration::Hopper || g == NvMemFifoGeneration::Blackwell));
    const hardware::nv_gsp::NvGspChip* gsp = hardware::nv_gsp::nv_gsp_chip_by_id(c.chipset);
    CHECK(gsp != nullptr);
    if (!gsp) continue;
    CHECK(gsp->has_display == c.display);
    CHECK(gsp->turing() == c.turing());
    CHECK(!gsp->booter() == c.fsp_boot);
  }
  CHECK(hardware::nv_gsp::nv_gsp_chips().size() == nv_turing_chips().size());
}

}  // namespace

int main() {
  decoders();
  sm_rule();
  occupancy();
  table_rows();
  classes();
  class_pick();
  platform();
  device_ids();
  identify();
  display_fuse();
  wave1_agreement();
  return nvturingtest::report("NvTuringChipTest");
}
