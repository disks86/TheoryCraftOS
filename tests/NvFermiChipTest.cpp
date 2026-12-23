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

// Chip identification against NVC0Fermi.md section 1: BOOT0 decoding and validity, every row of tables 1.1, 1.4 and 1.5, the classes
// per GR implementation, BOOT1 byte order, the crystal straps, the PCI match rules and names.
#include <string.h>
#include "FakeNvFermiCheck.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;

namespace {

void boot0() {
  // GF100 rev a3: chipset 0x0c0 in bits 28:20.
  NvFermiBoot0 b = nvf_decode_boot0(0x0c0000a3);
  CHECK(b.chipset == 0xc0 && b.revision == 0xa3 && b.valid);
  b = nvf_decode_boot0(0x0d9000a1);
  CHECK(b.chipset == 0xd9 && b.valid);
  b = nvf_decode_boot0(0x000000a1);   // bits 28:24 all zero: not valid
  CHECK(!b.valid);
  b = nvf_decode_boot0(0x10c00000);   // bit 28 is part of the chipset: 0x10c is not Fermi
  CHECK(b.chipset == 0x10c && !nvf_chipset_in_family(b.chipset));
  CHECK(nvf_chipset_in_family(0xc0) && nvf_chipset_in_family(0xdf) && !nvf_chipset_in_family(0xbf) && !nvf_chipset_in_family(0xe0));
}

void rows() {
  struct Row {
    uint8_t chipset;
    const char* name;
    NvFermiGr gr;
    uint8_t copy;
    NvFermiDisplayStyle display;
    NvFermiPmuImpl pmu;
    uint32_t msi;
    uint8_t three_d;
    uint8_t compute;
    uint8_t gpcs, tpcs, rops, pbdmas;
  };
  using G = NvFermiGr;
  using D = NvFermiDisplayStyle;
  using P = NvFermiPmuImpl;
  static const Row expect[] = {
      {0xc0, "GF100", G::Gf100, 3, D::Gt215, P::Gf100, 0x704, 1, 1, 4, 4, 6, 3},
      {0xc4, "GF104", G::Gf104, 3, D::Gt215, P::Gf100, 0x704, 1, 1, 2, 4, 4, 3},
      {0xc3, "GF106", G::Gf104, 1, D::Gt215, P::Gf100, 0x068, 1, 1, 1, 4, 3, 3},
      {0xc1, "GF108", G::Gf108, 1, D::Gt215, P::Gf100, 0x068, 2, 1, 1, 2, 1, 1},
      {0xc8, "GF110", G::Gf110, 3, D::Gt215, P::Gf100, 0x704, 3, 2, 4, 4, 6, 3},
      {0xce, "GF114", G::Gf104, 3, D::Gt215, P::Gf100, 0x704, 1, 1, 2, 4, 4, 3},
      {0xcf, "GF116", G::Gf104, 1, D::Gt215, P::Gf100, 0x068, 1, 1, 1, 4, 3, 3},
      {0xd7, "GF117", G::Gf117, 1, D::Gf119, P::None, 0x068, 3, 2, 1, 2, 1, 1},
      {0xd9, "GF119", G::Gf119, 1, D::Gf119, P::Gf119, 0x068, 3, 2, 1, 1, 1, 1},
  };
  for (const Row& e : expect) {
    NvFermiChip c;
    CHECK(nvf_describe_chip(e.chipset, 0xa2, &c));
    CHECK(c.chipset == e.chipset && c.revision == 0xa2);
    CHECK(strcmp(c.code_name, e.name) == 0);
    CHECK(c.gr == e.gr);
    CHECK(c.copy_engines == e.copy);
    CHECK(c.display == e.display);
    CHECK(c.pmu == e.pmu);
    CHECK(c.has_pmu() == (e.pmu != P::None));
    CHECK(c.msi_rearm == e.msi);
    CHECK(c.classes.three_d_count == e.three_d && c.classes.compute_count == e.compute);
    CHECK(c.classes.three_d[0] == 0x9097 && c.classes.compute[0] == 0x90c0 && c.classes.twod == 0x902d && c.classes.m2mf == 0x9039);
    CHECK(c.die.gpcs == e.gpcs && c.die.tpcs_per_gpc == e.tpcs && c.die.rop_partitions == e.rops && c.die.pbdmas == e.pbdmas);
    CHECK(c.nvd0 == (e.chipset >= 0xd0));
    CHECK(c.video == (e.chipset < 0xd0 ? NvFermiVideo::Vp4 : NvFermiVideo::Vp5));
    CHECK(c.lists && c.lists->chipset == e.chipset);
    CHECK(c.has_copy_engine(0) && c.has_copy_engine(1) == ((e.copy & 2) != 0) && !c.has_copy_engine(2));
  }
  // Table 1.4 details.
  NvFermiChip c;
  CHECK(nvf_describe_chip(0xc1, 0, &c) && c.fb == NvFermiFbImpl::Gf108 && c.pci == NvFermiPciImpl::Gf106);
  CHECK(nvf_describe_chip(0xd7, 0, &c) && c.i2c == NvFermiI2cImpl::Gf117 && c.volt == NvFermiVoltImpl::Gf117 &&
        c.privring == NvFermiPrivringImpl::Gf117 && c.gpio == NvFermiGpioImpl::Gf119 && c.therm == NvFermiThermImpl::Gf119);
  CHECK(c.die.heads == 0 && c.die.hda_function == 0 && c.die.ppcs_per_gpc == 1);
  CHECK(nvf_describe_chip(0xd9, 0, &c) && c.i2c == NvFermiI2cImpl::Gf119 && c.volt == NvFermiVoltImpl::Gf100 && c.die.hda_function == 0x0e08);
  CHECK(nvf_describe_chip(0xc0, 0, &c) && c.die.memory_controllers_estimated && c.die.heads_estimated && c.die.hda_function == 0x0be5);
  CHECK(c.classes.three_d[1] == 0 && c.classes.compute[1] == 0);
  CHECK(nvf_describe_chip(0xc8, 0, &c) && c.classes.three_d[1] == 0x9197 && c.classes.three_d[2] == 0x9297 && c.classes.compute[1] == 0x91c0);
  CHECK(nvf_describe_chip(0xc1, 0, &c) && c.classes.three_d[1] == 0x9197 && c.classes.three_d[2] == 0 && c.classes.compute_count == 1);
  // Chips not in table 1.1 are refused, even inside the family range.
  for (uint16_t chipset : {0xc2, 0xc5, 0xcd, 0xd0, 0xd8, 0xdf, 0xe4, 0x50, 0x00}) {
    NvFermiChip untouched;
    untouched.chipset = 0x1234;
    CHECK(!nvf_describe_chip(chipset, 0, &untouched));
    CHECK(untouched.chipset == 0x1234);
  }
}

void identify() {
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  NvFermiChip c;
  bar0.poke(0x000000, 0x0c8000a1);   // GF110
  CHECK(nvf_identify(bar0, &c) == NvFermiStatus::Ok && c.id == NvFermiChipId::Gf110 && c.revision == 0xa1);
  CHECK(bar0.write_count() == 0);
  bar0.poke(0x000000, 0x0e4000a1);   // GK104
  CHECK(nvf_identify(bar0, &c) == NvFermiStatus::NotFermi);
  bar0.poke(0x000000, 0x00c000a1);   // chipset bits say 0x00c, validity bits 0
  CHECK(nvf_identify(bar0, &c) == NvFermiStatus::NotFermi);
  bar0.poke(0x000000, 0x0cd000a1);   // in range, not in table 1.1
  CHECK(nvf_identify(bar0, &c) == NvFermiStatus::NotFermi);
  bar0.set_dead(true);
  CHECK(nvf_identify(bar0, &c) == NvFermiStatus::NoDevice);
}

void byte_order() {
  drivertest::RegisterModel bar0("bar0", 0x1000000);
  // Little-endian host, BOOT1 already 0: nothing is written.
  CHECK(nvf_set_byte_order(bar0, false) == NvFermiStatus::Ok);
  CHECK(bar0.write_count() == 0);
  // Big-endian host: 0x01000001 written and read back.
  CHECK(nvf_set_byte_order(bar0, true) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x000004, 0x01000001}}));
  CHECK(bar0.read_count(0x000004) == 3);   // one by the first call, two by this one
  // Back to little-endian.
  bar0.clear_log();
  CHECK(nvf_set_byte_order(bar0, false) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_exactly({{0x000004, 0}}));
  // A BOOT1 that does not take the write.
  drivertest::RegisterModel stuck("bar0", 0x1000000);
  stuck.define(0x000004).read_only();
  CHECK(nvf_set_byte_order(stuck, true) == NvFermiStatus::DeviceError);
  stuck.set_dead(true);
  CHECK(nvf_set_byte_order(stuck, true) == NvFermiStatus::NoDevice);
}

void crystal() {
  CHECK(nvf_crystal_khz(0x00000000) == 13500);
  CHECK(nvf_crystal_khz(0x00000040) == 14318);
  CHECK(nvf_crystal_khz(0x00400000) == 27000);
  CHECK(nvf_crystal_khz(0x00400040) == 25000);
  CHECK(nvf_crystal_khz(0xffbfffbf) == 13500);   // only bits 22 and 6 count
  CHECK(nvf_crystal_khz(0xffffffff) == 25000);
}

void pci() {
  CHECK(kNvfPciVendor == 0x10de);
  CHECK(nvf_pci_class_matches(0x03, 0x00) && nvf_pci_class_matches(0x03, 0x02));
  CHECK(!nvf_pci_class_matches(0x03, 0x80) && !nvf_pci_class_matches(0x04, 0x00) && !nvf_pci_class_matches(0x03, 0x01));
  CHECK(nvf_pci_block_chip(0x06c0) == 0xc0 && nvf_pci_block_chip(0x06df) == 0xc0 && nvf_pci_block_chip(0x06e0) == 0);
  CHECK(nvf_pci_block_chip(0x0f1f) == 0xc1 && nvf_pci_block_chip(0x0de0) == 0xc1);
  CHECK(nvf_pci_block_chip(0x1140) == 0xd7 && nvf_pci_block_chip(0x117f) == 0xd7 && nvf_pci_block_chip(0x1180) == 0);
  CHECK(nvf_pci_block_chip(0x1040) == 0xd9 && nvf_pci_block_chip(0x1080) == 0xc8 && nvf_pci_block_chip(0x1200) == 0xce);
  CHECK(nvf_pci_block_chip(0x1240) == 0xcf && nvf_pci_block_chip(0x0e20) == 0xc4 && nvf_pci_block_chip(0x0dc0) == 0xc3);
  CHECK(strcmp(nvf_pci_name(0x06c0), "GeForce GTX 480") == 0);
  CHECK(strcmp(nvf_pci_name(0x06c1), "GF100") == 0);           // in the block, not in Tables 2
  CHECK(strcmp(nvf_pci_name(0x2000), "NVIDIA Fermi") == 0);
}

}  // namespace

int main() {
  boot0();
  rows();
  identify();
  byte_order();
  crystal();
  pci();
  return nvfermitest::report("NvFermiChipTest");
}
