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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

using Id = NvFermiChipId;
using Gr = NvFermiGr;

// One row of tables 1.1, 1.4 and 1.5 together.
struct ChipRow {
  uint8_t chipset;
  Id id;
  const char* name;
  Gr gr;
  NvFermiFbImpl fb;
  NvFermiPciImpl pci;
  NvFermiGpioImpl gpio;
  NvFermiI2cImpl i2c;
  NvFermiPrivringImpl privring;
  NvFermiThermImpl therm;
  NvFermiVoltImpl volt;
  NvFermiDisplayStyle display;
  NvFermiPmuImpl pmu;
  uint8_t copy_engines;
  NvFermiDieCounts die;
};

constexpr uint8_t kCe01 = kNvfCopyEngine0 | kNvfCopyEngine1;
constexpr uint8_t kCe0 = kNvfCopyEngine0;

using F = NvFermiFbImpl;
using P = NvFermiPciImpl;
using Gp = NvFermiGpioImpl;
using I = NvFermiI2cImpl;
using Pr = NvFermiPrivringImpl;
using T = NvFermiThermImpl;
using V = NvFermiVoltImpl;
using D = NvFermiDisplayStyle;
using Pm = NvFermiPmuImpl;

// A row of table 1.5 in its column order: GPCs, TPCs per GPC, ROP partitions, memory controllers, ZCULLs per GPC, copy-engine sets,
// heads, PPCs per GPC, subpartitions, PBDMAs, the four "est." marks, the core PCI block (and a second one), the HDA function ID.
constexpr NvFermiDieCounts die(uint8_t g, uint8_t t, uint8_t r, uint8_t mc, uint8_t zc, uint8_t ce, uint8_t hd, uint8_t ppc, uint8_t sub,
                               uint8_t pb, bool mc_e, bool zc_e, bool ce_e, bool hd_e, uint16_t f, uint16_t l, uint16_t f2, uint16_t l2,
                               uint16_t hda) {
  NvFermiDieCounts d;
  d.gpcs = g; d.tpcs_per_gpc = t; d.rop_partitions = r; d.memory_controllers = mc; d.zculls_per_gpc = zc; d.copy_engine_sets = ce;
  d.heads = hd; d.ppcs_per_gpc = ppc; d.subpartitions = sub; d.pbdmas = pb; d.memory_controllers_estimated = mc_e;
  d.zculls_estimated = zc_e; d.copy_engine_sets_estimated = ce_e; d.heads_estimated = hd_e; d.pci_first = f; d.pci_last = l;
  d.pci_first_2 = f2; d.pci_last_2 = l2; d.hda_function = hda;
  return d;
}

constexpr ChipRow kChips[] = {
    {0xc0, Id::Gf100, "GF100", Gr::Gf100, F::Gf100, P::Gf100, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe01,
     die(4, 4, 6, 6, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x06c0, 0x06df, 0, 0, 0x0be5)},
    {0xc4, Id::Gf104, "GF104", Gr::Gf104, F::Gf100, P::Gf100, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe01,
     die(2, 4, 4, 4, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x0e20, 0x0e3f, 0, 0, 0x0beb)},
    {0xc3, Id::Gf106, "GF106", Gr::Gf104, F::Gf100, P::Gf106, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe0,
     die(1, 4, 3, 3, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x0dc0, 0x0ddf, 0, 0, 0x0be9)},
    {0xc1, Id::Gf108, "GF108", Gr::Gf108, F::Gf108, P::Gf106, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe0,
     die(1, 2, 1, 2, 4, 2, 2, 0, 2, 1, false, false, true, true, 0x0de0, 0x0dff, 0x0f00, 0x0f1f, 0x0bea)},
    {0xc8, Id::Gf110, "GF110", Gr::Gf110, F::Gf100, P::Gf100, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe01,
     die(4, 4, 6, 6, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x1080, 0x109f, 0, 0, 0x0e09)},
    {0xce, Id::Gf114, "GF114", Gr::Gf104, F::Gf100, P::Gf100, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe01,
     die(2, 4, 4, 4, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x1200, 0x121f, 0, 0, 0x0e0c)},
    {0xcf, Id::Gf116, "GF116", Gr::Gf104, F::Gf100, P::Gf106, Gp::G94, I::G94, Pr::Gf100, T::Gt215, V::Gf100, D::Gt215, Pm::Gf100, kCe0,
     die(1, 4, 3, 3, 4, 2, 2, 0, 2, 3, true, true, true, true, 0x1240, 0x125f, 0, 0, 0x0bee)},
    {0xd7, Id::Gf117, "GF117", Gr::Gf117, F::Gf100, P::Gf106, Gp::Gf119, I::Gf117, Pr::Gf117, T::Gf119, V::Gf117, D::Gf119, Pm::None, kCe0,
     die(1, 2, 1, 1, 4, 1, 0, 1, 2, 1, false, false, false, false, 0x1140, 0x117f, 0, 0, 0)},
    {0xd9, Id::Gf119, "GF119", Gr::Gf119, F::Gf100, P::Gf106, Gp::Gf119, I::Gf119, Pr::Gf117, T::Gf119, V::Gf100, D::Gf119, Pm::Gf119, kCe0,
     die(1, 1, 1, 1, 4, 1, 2, 0, 1, 1, false, false, false, false, 0x1040, 0x107f, 0, 0, 0x0e08)},
};

NvFermiClasses classes_of(Gr gr) {
  NvFermiClasses c;
  c.three_d[0] = 0x9097;
  c.compute[0] = 0x90c0;
  c.three_d_count = 1;
  c.compute_count = 1;
  if (gr == Gr::Gf108) {
    c.three_d[1] = 0x9197;
    c.three_d_count = 2;
  } else if (gr == Gr::Gf110 || gr == Gr::Gf117 || gr == Gr::Gf119) {
    c.three_d[1] = 0x9197;
    c.three_d[2] = 0x9297;
    c.three_d_count = 3;
    c.compute[1] = 0x91c0;
    c.compute_count = 2;
  }
  return c;
}

const tables::ChipLists* lists_of(uint8_t chipset) {
  for (const tables::ChipLists& lists : tables::kChipLists) {
    if (lists.chipset == chipset) return &lists;
  }
  return nullptr;
}

}  // namespace

bool nvf_describe_chip(uint16_t chipset, uint8_t revision, NvFermiChip* out) {
  for (const ChipRow& row : kChips) {
    if (row.chipset != chipset) continue;
    const tables::ChipLists* lists = lists_of(row.chipset);
    if (!lists) [[unlikely]] return false;
    NvFermiChip c;
    c.chipset = chipset;
    c.revision = revision;
    c.id = row.id;
    c.code_name = row.name;
    c.nvd0 = chipset >= 0xd0;
    c.gr = row.gr;
    c.fb = row.fb;
    c.pci = row.pci;
    c.gpio = row.gpio;
    c.i2c = row.i2c;
    c.privring = row.privring;
    c.therm = row.therm;
    c.volt = row.volt;
    c.display = row.display;
    c.pmu = row.pmu;
    c.video = chipset < 0xd0 ? NvFermiVideo::Vp4 : NvFermiVideo::Vp5;   // Mesa nvc0_video.c (13.3)
    c.copy_engines = row.copy_engines;
    c.classes = classes_of(row.gr);
    c.die = row.die;
    c.msi_rearm = row.pci == NvFermiPciImpl::Gf100 ? 0x704 : 0x068;         // 4.2
    c.lists = lists;
    *out = c;
    return true;
  }
  return false;
}

NvFermiStatus nvf_identify(driver::IRegisterSpace& bar0, NvFermiChip* out) {
  const uint32_t boot0 = bar0.read32(reg::kBoot0);
  if (boot0 == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  const NvFermiBoot0 decoded = nvf_decode_boot0(boot0);
  if (!decoded.valid || !nvf_chipset_in_family(decoded.chipset)) [[unlikely]] return NvFermiStatus::NotFermi;
  if (!nvf_describe_chip(decoded.chipset, decoded.revision, out)) [[unlikely]] return NvFermiStatus::NotFermi;
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_set_byte_order(driver::IRegisterSpace& bar0, bool big_endian_host) {
  const uint32_t now = bar0.read32(reg::kBoot1);
  if (now == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  const uint32_t wanted = big_endian_host ? reg::kBoot1BigEndian : 0u;
  if (now == wanted) return NvFermiStatus::Ok;
  bar0.write32(reg::kBoot1, wanted);
  if (bar0.read32(reg::kBoot1) != wanted) [[unlikely]] return NvFermiStatus::DeviceError;
  return NvFermiStatus::Ok;
}

const tables::PciId* nvf_pci_id(uint16_t device) {
  // The table is in ascending order (checked by the generator): binary search.
  uint64_t low = 0, high = sizeof(tables::kPciIds) / sizeof(tables::kPciIds[0]);
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    const uint16_t here = tables::kPciIds[middle].device;
    if (here == device) return &tables::kPciIds[middle];
    if (here < device) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return nullptr;
}

uint8_t nvf_pci_block_chip(uint16_t device) {
  for (const ChipRow& row : kChips) {
    const bool first = device >= row.die.pci_first && device <= row.die.pci_last;
    const bool second = row.die.pci_first_2 != 0 && device >= row.die.pci_first_2 && device <= row.die.pci_last_2;
    if (first || second) return row.chipset;
  }
  return 0;
}

const char* nvf_pci_name(uint16_t device) {
  if (const tables::PciId* id = nvf_pci_id(device)) return id->name;
  const uint8_t chip = nvf_pci_block_chip(device);
  for (const ChipRow& row : kChips) {
    if (row.chipset == chip) return row.name;
  }
  return "NVIDIA Fermi";
}

}  // namespace hardware::nv_fermi
