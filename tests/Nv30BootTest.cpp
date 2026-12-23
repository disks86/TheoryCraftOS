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

// The first bring-up steps of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md section 7 steps 2-5, 7 and 11) against a BAR0 model:
// the endian switch and its failure, identification and the crystal, the PMC writes of both chip classes, the pre-POST check with the
// CRTC save and restore, memory detection, the NV30/NV31/NV35 timing words and the per-chip PFB step.
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Boot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

using namespace hardware::nv_nv30;
using drivertest::RegisterModel;

namespace {

void endianness() {
  {  // Already little-endian on a little-endian host: no write.
    nv30test::Bar0Model bar0;
    Nv30Endian e;
    CHECK(nv30_set_endianness(bar0, false, &e) == Nv30Status::Ok);
    CHECK(!e.switched && e.switch_works && !e.mmio_big_endian);
    CHECK(bar0.registers.write_count() == 0);
  }
  {  // Big-endian host: write the swap value, read BOOT0 once, check BOOT1.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot0).reset_value(0x046000a1);
    Nv30Endian e;
    CHECK(nv30_set_endianness(bar0, true, &e) == Nv30Status::Ok);
    CHECK(e.switched);
    CHECK(bar0.registers.wrote_exactly({{reg::kBoot1, reg::kBoot1Swap}}));
    CHECK(bar0.registers.read_count(reg::kBoot0) == 1);
    CHECK(bar0.registers.read_count(reg::kBoot1) == 2);
  }
  {  // Left swapped by the firmware, little-endian host: switch back to 0.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot1).reset_value(reg::kBoot1Swap);
    Nv30Endian e;
    CHECK(nv30_set_endianness(bar0, false, &e) == Nv30Status::Ok);
    CHECK(e.switched && e.mmio_big_endian);
    CHECK(bar0.registers.writes_to(reg::kBoot1) == std::vector<uint64_t>{0});
  }
  {  // The switch does not take: give up.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot1).read_only();
    CHECK(nv30_set_endianness(bar0, true, nullptr) == Nv30Status::NoDevice);
  }
  {  // A value that is neither: a broken switch, taken as little-endian.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot1).reset_value(0x00000100);
    Nv30Endian e;
    CHECK(nv30_set_endianness(bar0, false, &e) == Nv30Status::Ok);
    CHECK(!e.switch_works && !e.switched);
  }
  {  // Dead device.
    nv30test::Bar0Model bar0;
    bar0.set_dead(true);
    CHECK(nv30_set_endianness(bar0, false, nullptr) == Nv30Status::NoDevice);
  }
}

void identify() {
  CHECK(nv30_crystal_khz(0) == 13500);
  CHECK(nv30_crystal_khz(0x40) == 14318);
  CHECK(nv30_crystal_khz(0x00400000) == 27000);
  CHECK(nv30_crystal_khz(0x00400040) == 25000);
  CHECK(nv30_crystal_khz(0xffbfffbf) == 13500);   // only the two strap bits count
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot0).reset_value(0x046000a1);   // NV46 rev a1
    bar0.registers.define(reg::kPextdevBoot0).reset_value(0x00000040);
    Nv30Identity id;
    CHECK(nv30_identify(bar0, &id) == Nv30Status::Ok);
    CHECK(id.chipset == 0x46 && id.revision == 0xa1 && id.crystal_khz == 14318);
  }
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot0).reset_value(0x063000a2);   // 0x63 (bit 28 set: the 9-bit field)
    Nv30Identity id;
    CHECK(nv30_identify(bar0, &id) == Nv30Status::Ok);
    CHECK(id.chipset == 0x63);
  }
  {  // NV50 and NV20 are refused.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kBoot0).reset_value(0x050000a2);
    Nv30Identity id;
    CHECK(nv30_identify(bar0, &id) == Nv30Status::Unsupported);
    bar0.registers.define(reg::kBoot0).reset_value(0x020200a5);
    CHECK(nv30_identify(bar0, &id) == Nv30Status::Unsupported);
    bar0.registers.define(reg::kBoot0).reset_value(0x1ff00000);   // 0x1ff: outside 8 bits
    CHECK(nv30_identify(bar0, &id) == Nv30Status::Unsupported);
  }
  {
    nv30test::Bar0Model bar0;
    bar0.set_dead(true);
    Nv30Identity id;
    CHECK(nv30_identify(bar0, &id) == Nv30Status::NoDevice);
    CHECK(nv30_identify(bar0, nullptr) == Nv30Status::BadArgument);
  }
}

void pmc() {
  {  // NV44-class: the host-memory window from the VRAM size word.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbVramSize).reset_value(0x10000000);
    nv30_pmc_init(nv30test::chip(0x44), bar0);
    CHECK(bar0.registers.wrote_exactly({{reg::kPmcEnable, 0xffffffffu},
                                        {0x001700, 0x10000000},
                                        {0x001704, 0},
                                        {0x001708, 0},
                                        {0x00170c, 0x10000000}}));
  }
  for (uint8_t chipset : {0x30, 0x34, 0x40, 0x43, 0x45, 0x47, 0x4b}) {
    nv30test::Bar0Model bar0;
    nv30_pmc_init(nv30test::chip(chipset), bar0);
    CHECK(bar0.registers.wrote_exactly({{reg::kPmcEnable, 0xffffffffu}, {reg::kRomShadowEnable, 1}}));
  }
  for (uint8_t chipset : {0x46, 0x4a, 0x4c, 0x4e, 0x63, 0x67, 0x68}) {
    nv30test::Bar0Model bar0;
    nv30_pmc_init(nv30test::chip(chipset), bar0);
    CHECK(bar0.registers.writes_to(reg::kRomShadowEnable).empty());
    CHECK(bar0.registers.writes_to(0x00170c).size() == 1);
  }
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPmcEnable).reset_value(0xffffffff);
    CHECK(nv30_reset_engine(bar0, reg::kEnablePgraph) == Nv30Status::Ok);
    CHECK(bar0.registers.wrote_exactly({{reg::kPmcEnable, 0xffffefffu}, {reg::kPmcEnable, 0xffffffffu}}));
    CHECK(nv30_reset_engine(bar0, reg::kEnablePgraph | reg::kEnablePfifo) == Nv30Status::BadArgument);
    CHECK(nv30_reset_engine(bar0, 0) == Nv30Status::BadArgument);
  }
}

hardware::nv_evo::NvEvoNv04Config vga_config(uint8_t chipset, uint8_t heads) {
  hardware::nv_evo::NvEvoNv04Config c;
  c.chipset = chipset;
  c.heads = heads;
  c.gf4 = heads == 2;
  return c;
}

void pre_post() {
  drivertest::FakeDriverTime time;
  {  // A POSTed card: htotal from all five fields; owner and lock saved and restored.
    nv30test::Bar0Model bar0;
    bar0.set_cr(0, 0x1f, 0x99);
    bar0.set_cr(0, 0x44, 0x03);
    bar0.set_cr(0, 0x06, 0x5f);
    bar0.set_cr(0, 0x07, 0x21);   // bit 0 -> 8, bit 5 -> 9
    bar0.set_cr(0, 0x25, 0x01);   // -> 10
    bar0.set_cr(0, 0x41, 0x01);   // -> 11
    hardware::nv_evo::NvEvoNv04Vga vga(bar0, time, vga_config(0x43, 2));
    Nv30PostCheck check;
    CHECK(nv30_pre_post_check(bar0, vga, &check) == Nv30Status::Ok);
    CHECK(check.htotal == (0x5fu | 0x100u | 0x200u | 0x400u | 0x800u));
    CHECK(check.posted);
    CHECK(check.saved.lock == 0x99 && check.saved.owner == 0x03);
    CHECK((bar0.registers.peek(reg::kPmcEnable) & 1u) == 1u);
    CHECK(bar0.cr(0, 0x1f) == 0x57);
    CHECK(bar0.cr(0, 0x44) == 0x00);
    // Unlock comes before the owner write.
    const auto writes = bar0.cr_writes(0);
    CHECK(writes.size() == 2 && writes[0].index == 0x1f && writes[1].index == 0x44 && writes[1].value == 0);
    nv30_vga_restore(vga, check.saved);
    CHECK(bar0.cr(0, 0x44) == 0x03);
    CHECK(bar0.cr(0, 0x1f) == 0x99);
  }
  {  // Not POSTed: every total 0; a lock that was open stays open at restore.
    nv30test::Bar0Model bar0;
    bar0.set_cr(0, 0x1f, 0x57);
    hardware::nv_evo::NvEvoNv04Vga vga(bar0, time, vga_config(0x34, 1));
    Nv30PostCheck check;
    CHECK(nv30_pre_post_check(bar0, vga, &check) == Nv30Status::Ok);
    CHECK(!check.posted && check.htotal == 0);
    CHECK(bar0.cr(0, 0x44) == 0);   // owner 0 written on a one-head chip too
    nv30_vga_restore(vga, check.saved);
    CHECK(bar0.cr(0, 0x1f) == 0x57);
  }
  {  // Only the documented bits of CR07/CR25/CR41 count.
    nv30test::Bar0Model bar0;
    bar0.set_cr(0, 0x07, 0xde);
    bar0.set_cr(0, 0x25, 0xfe);
    bar0.set_cr(0, 0x41, 0xfe);
    hardware::nv_evo::NvEvoNv04Vga vga(bar0, time, vga_config(0x40, 2));
    CHECK(nv30_head0_htotal(vga) == 0);
  }
  {  // A CRTC block that answers all-ones.
    nv30test::Bar0Model bar0;
    bar0.set_dead(true);
    hardware::nv_evo::NvEvoNv04Vga vga(bar0, time, vga_config(0x40, 2));
    Nv30PostCheck check;
    CHECK(nv30_pre_post_check(bar0, vga, &check) == Nv30Status::NoDevice);
    CHECK(nv30_pre_post_check(bar0, vga, nullptr) == Nv30Status::BadArgument);
  }
}

void memory() {
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbVramSize).reset_value(0x08000123);
    bar0.registers.define(reg::kPfbCfg0).reset_value(0x00000003);
    bar0.registers.define(0x001218).reset_value(0x00000200);
    Nv30Memory m;
    CHECK(nv30_detect_memory(nv30test::chip(0x35), bar0, &m) == Nv30Status::Ok);
    CHECK(m.vram_bytes == 0x08000000u && m.partitions == 4 && m.type == Nv30RamType::Gddr3);
    bar0.registers.define(0x001218).reset_value(0x00000300);
    CHECK(nv30_detect_memory(nv30test::chip(0x31), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Gddr2);
    CHECK(nv30_detect_memory(nv30test::chip(0x40), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Ddr2);
    CHECK(nv30_detect_memory(nv30test::chip(0x45), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Ddr2);
  }
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbVramSize).reset_value(0x10000000);
    bar0.registers.define(0x100474).reset_value(0x00000004);
    Nv30Memory m;
    CHECK(nv30_detect_memory(nv30test::chip(0x43), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Gddr3);
    bar0.registers.define(0x100474).reset_value(0x00000006);
    CHECK(nv30_detect_memory(nv30test::chip(0x46), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Ddr2);
    bar0.registers.define(0x100474).reset_value(0x00000000);
    CHECK(nv30_detect_memory(nv30test::chip(0x47), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Unknown);
    bar0.registers.define(0x100914).reset_value(0x00000001);
    CHECK(nv30_detect_memory(nv30test::chip(0x49), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Ddr2);
    CHECK(nv30_detect_memory(nv30test::chip(0x4c), bar0, &m) == Nv30Status::Ok && m.type == Nv30RamType::Unknown);
    CHECK(bar0.registers.read_count(0x100914) == 1);
  }
  {
    nv30test::Bar0Model bar0;
    Nv30Memory m;
    CHECK(nv30_detect_memory(nv30test::chip(0x43), bar0, &m) == Nv30Status::BadArgument);   // size 0
    bar0.registers.define(reg::kPfbVramSize).reset_value(0x00ffffff);
    CHECK(nv30_detect_memory(nv30test::chip(0x43), bar0, &m) == Nv30Status::BadArgument);   // below 16 MiB: the masked size is 0
    bar0.set_dead(true);
    CHECK(nv30_detect_memory(nv30test::chip(0x43), bar0, &m) == Nv30Status::NoDevice);
    CHECK(nv30_detect_memory(nv30test::chip(0x43), bar0, nullptr) == Nv30Status::BadArgument);
  }
  CHECK(nv30_ram_type_name(Nv30RamType::Gddr3)[0] == 'G');
}

void timing() {
  {  // NV30: no bias; the input bytes clamp to 0x1f.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbTimingInput).reset_value(0x00ff1005);
    CHECK(nv30_memory_timing(nv30test::chip(0x30), bar0) == Nv30Status::Ok);
    const uint32_t ref0 = 0x85858585u, ref1 = 0x90909090u, ref2 = 0x9f9f9f9fu;
    for (uint32_t s = 0; s < 4; ++s) {
      CHECK(bar0.registers.peek(0x10037c + 0xc * s + 0) == ref0);
      CHECK(bar0.registers.peek(0x10037c + 0xc * s + 4) == ref1);
      CHECK(bar0.registers.peek(0x10037c + 0xc * s + 8) == ref2);
      CHECK(bar0.registers.peek(0x1003ac + 8 * s + 0) == ref0);
      CHECK(bar0.registers.peek(0x1003ac + 8 * s + 4) == ref1);
    }
    CHECK(bar0.registers.write_count() == 4 * 5);
    CHECK(bar0.registers.read_count(0x00122c) == 0);   // NV30 reads no bias
  }
  {  // NV31: two sets; bias nibble per (k, i, j), sign-extended and doubled.
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbTimingInput).reset_value(0x00000010);   // byte 0 = 0x10, byte 1 = 0
    // k = 0, j = 0: i = 0 uses bits 7:4 (i ^ 1 = 1), i = 1 uses bits 3:0.  0x3 -> +6 for i = 0, 0xf -> -2 for i = 1.
    bar0.registers.define(0x00122c + 0).reset_value(0x0000003f);
    // k = 0, j = 1: i = 0 nibble 0x8 -> -16 (clamps to 0).
    bar0.registers.define(0x00122c + 4).reset_value(0x00000080);
    // k = 0, j = 2: i = 0 nibble 0x7 -> +14.
    bar0.registers.define(0x00122c + 8).reset_value(0x00000070);
    // k = 1, j = 0: i = 1 nibble 0x5 -> +10.
    bar0.registers.define(0x00123c + 0).reset_value(0x00000005);
    CHECK(nv30_memory_timing(nv30test::chip(0x31), bar0) == Nv30Status::Ok);
    const Nv30Chip nv31 = nv30test::chip(0x31);
    // ref(0, 0): bytes j=0: 0x10+6 = 0x16; j=1: 0x10-16 = 0; j=2: 0x10+14 = 0x1e; j=3: 0x10.
    CHECK(nv30_timing_reference(nv31, bar0, 0x10, 0, 0) == 0x909e8096u);
    CHECK(bar0.registers.peek(0x10037c) == 0x909e8096u);
    // ref(0, 1): input byte 1 = 0, j=0 nibble 0xf -> -2 -> clamp 0.
    CHECK((bar0.registers.peek(0x100380) & 0xffu) == 0x80u);
    // ref(1, 1): j = 0 nibble 0x5 -> +10.
    CHECK((bar0.registers.peek(0x1003b0) & 0xffu) == 0x8au);
    // Only two sets.
    CHECK(bar0.registers.writes_to(0x10037c + 0xc * 2).empty());
    CHECK(bar0.registers.writes_to(0x1003ac + 8 * 1).size() == 1);
    CHECK(bar0.registers.write_count() == 2 * 5);
  }
  for (uint8_t chipset : {0x34, 0x36, 0x40, 0x4e}) {
    nv30test::Bar0Model bar0;
    CHECK(nv30_memory_timing(nv30test::chip(chipset), bar0) == Nv30Status::Unsupported);
    CHECK(bar0.registers.write_count() == 0);
  }
}

void pfb() {
  {
    nv30test::Bar0Model bar0;
    bar0.registers.define(reg::kPfbNv40Unknown33c).reset_value(0xffffffff);
    nv30_pfb_init(nv30test::chip(0x45), bar0);
    CHECK(bar0.registers.wrote_exactly({{reg::kPfbNv40Unknown33c, 0xffff7fffu}}));
  }
  for (uint8_t chipset : {0x41, 0x42, 0x43, 0x47, 0x49, 0x4b}) {
    nv30test::Bar0Model bar0;
    nv30_pfb_init(nv30test::chip(chipset), bar0);
    CHECK(bar0.registers.wrote_exactly({{reg::kPfbGartControl, 1}}));
  }
  for (uint8_t chipset : {0x44, 0x46, 0x4a, 0x4c, 0x4e, 0x63, 0x67, 0x68}) {
    nv30test::Bar0Model bar0;
    nv30_pfb_init(nv30test::chip(chipset), bar0);
    CHECK(bar0.registers.wrote_exactly({{reg::kPfbNv44GartControl850, 0x80000000u}, {reg::kPfbGartControl, 1}}));
  }
  for (uint8_t chipset : {0x34, 0x36}) {
    nv30test::Bar0Model bar0;
    nv30_pfb_init(nv30test::chip(chipset), bar0);
    CHECK(bar0.registers.write_count() == 0);
  }
  {
    nv30test::Bar0Model bar0;
    nv30_pfb_init(nv30test::chip(0x35), bar0);
    CHECK(bar0.registers.write_count() == 4 * 5);
  }
}

}  // namespace

int main() {
  endianness();
  identify();
  pmc();
  pre_post();
  memory();
  timing();
  pfb();
  return nv30test::report("Nv30BootTest");
}
