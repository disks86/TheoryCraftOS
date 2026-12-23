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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"

namespace hardware::nv_turing {

namespace {

using F = NvTuringFamily;

// Classes per family (11.1, 13.1, 13.2). OFA 0xc6fa for GA100 follows the class-number pattern of 13.5 (the c6 prefix is GA100's, as
// in NVDEC 0xc6b0); no source pairs it with the chip explicitly.
constexpr NvTuringClasses kTuringClasses{0xc46f, 0xc597, 0xc5c0, 0xc5b5, 0xa140, 0xc461, 0x902d, 0xc4b0, 0xc4b7, 0, 0};
constexpr NvTuringClasses kGa100Classes{0xc56f, 0xc697, 0xc6c0, 0xc6b5, 0xa140, 0xc561, 0x902d, 0xc6b0, 0, 0, 0xc6fa};
constexpr NvTuringClasses kGa10xClasses{0xc56f, 0xc797, 0xc7c0, 0xc7b5, 0xa140, 0xc561, 0x902d, 0xc7b0, 0xc7b7, 0, 0xc7fa};
constexpr NvTuringClasses kAd10xClasses{0xc56f, 0xc997, 0xc9c0, 0xc7b5, 0xa140, 0xc561, 0x902d, 0xc9b0, 0xc9b7, 0xc9d1, 0xc9fa};
constexpr NvTuringClasses kGh100Classes{0xc86f, 0xcb97, 0xcbc0, 0xc8b5, 0xa140, 0xc661, 0x902d, 0xb8b0, 0, 0xb8d1, 0xb8fa};
constexpr NvTuringClasses kGb10xClasses{0xc96f, 0xcd97, 0xcdc0, 0xc9b5, 0xcd40, 0xc661, 0x902d, 0xcdb0, 0, 0xcdd1, 0xcdfa};
constexpr NvTuringClasses kGb20xClasses{0xca6f, 0xce97, 0xcec0, 0xcab5, 0xcd40, 0xc761, 0x902d, 0xcfb0, 0xcfb7, 0xcfd1, 0xcffa};

// Display classes (12).
constexpr NvTuringDisplayClasses kNoDisplay{};
constexpr NvTuringDisplayClasses kTu102Display{0xc570, 0xc57d, 0xc57e, 0xc57b, 0xc57a, 0xc373};
constexpr NvTuringDisplayClasses kGa102Display{0xc670, 0xc67d, 0xc67e, 0xc67b, 0xc67a, 0xc373};
constexpr NvTuringDisplayClasses kAd102Display{0xc770, 0xc77d, 0xc67e, 0xc67b, 0xc67a, 0xc373};
constexpr NvTuringDisplayClasses kGb202Display{0xca70, 0xca7d, 0xca7e, 0xca7b, 0xca7a, 0xca73};

// 13.1: the architecture header's engine slots, then RM's copy and graphics object counts for the chip (0: not stated). GA10x uses
// the Ampere (GA100) header row, as the table names one header per architecture.
constexpr NvTuringEngineLimits limits(uint8_t nvdec, uint8_t nvenc, uint8_t nvjpg, uint8_t ofa, uint8_t copy, uint8_t rm_copy, uint8_t rm_gr) {
  return NvTuringEngineLimits{nvdec, nvenc, nvjpg, ofa, copy, rm_copy, rm_gr};
}

constexpr NvTuringChip kChips[] = {
    // chipset, name, family, sm, graphics, display, non-GSP, FSP, CE mask, NVDEC mask, NVENC mask, classes, display, limits, GPC/TPC/PPC
    {0x162, "TU102", F::Tu10x, 75, true, true, true, false, 0x1f, 0x1, 0x1, kTuringClasses, kTu102Display, limits(3, 3, 1, 0, 9, 9, 1), 6, 6, 3},
    {0x164, "TU104", F::Tu10x, 75, true, true, true, false, 0x1f, 0x3, 0x1, kTuringClasses, kTu102Display, limits(3, 3, 1, 0, 9, 9, 1), 6, 6, 3},
    {0x166, "TU106", F::Tu10x, 75, true, true, true, false, 0x1f, 0x7, 0x1, kTuringClasses, kTu102Display, limits(3, 3, 1, 0, 9, 9, 1), 6, 6, 3},
    {0x167, "TU117", F::Tu11x, 75, true, true, true, false, 0x1f, 0x1, 0x1, kTuringClasses, kTu102Display, limits(3, 3, 1, 0, 9, 0, 1), 6, 6, 3},
    {0x168, "TU116", F::Tu11x, 75, true, true, true, false, 0x1f, 0x1, 0x1, kTuringClasses, kTu102Display, limits(3, 3, 1, 0, 9, 0, 1), 6, 6, 3},
    {0x170, "GA100", F::Ga100, 80, false, false, false, false, 0x3ff, 0, 0, kGa100Classes, kNoDisplay, limits(5, 3, 1, 1, 10, 10, 8), 0, 0, 0},
    {0x172, "GA102", F::Ga10x, 86, true, true, true, false, 0x1f, 0x3, 0, kGa10xClasses, kGa102Display, limits(5, 3, 1, 1, 10, 5, 1), 7, 6, 3},
    {0x173, "GA103", F::Ga10x, 86, true, true, true, false, 0x1f, 0x3, 0, kGa10xClasses, kGa102Display, limits(5, 3, 1, 1, 10, 0, 1), 7, 6, 3},
    {0x174, "GA104", F::Ga10x, 86, true, true, true, false, 0x1f, 0x3, 0, kGa10xClasses, kGa102Display, limits(5, 3, 1, 1, 10, 0, 1), 7, 6, 3},
    {0x176, "GA106", F::Ga10x, 86, true, true, true, false, 0x1f, 0x3, 0, kGa10xClasses, kGa102Display, limits(5, 3, 1, 1, 10, 0, 1), 7, 6, 3},
    {0x177, "GA107", F::Ga10x, 86, true, true, true, false, 0x1f, 0x3, 0, kGa10xClasses, kGa102Display, limits(5, 3, 1, 1, 10, 0, 1), 7, 6, 3},
    {0x180, "GH100", F::Gh100, 90, true, false, false, true, 0, 0, 0, kGh100Classes, kNoDisplay, limits(8, 3, 8, 1, 10, 10, 8), 0, 0, 0},
    {0x192, "AD102", F::Ad10x, 89, true, true, false, false, 0x1f, 0, 0, kAd10xClasses, kAd102Display, limits(5, 3, 4, 1, 6, 5, 1), 0, 0, 0},
    {0x193, "AD103", F::Ad10x, 89, true, true, false, false, 0x1f, 0, 0, kAd10xClasses, kAd102Display, limits(5, 3, 4, 1, 6, 0, 1), 0, 0, 0},
    {0x194, "AD104", F::Ad10x, 89, true, true, false, false, 0x1f, 0, 0, kAd10xClasses, kAd102Display, limits(5, 3, 4, 1, 6, 0, 1), 0, 0, 0},
    {0x196, "AD106", F::Ad10x, 89, true, true, false, false, 0x1f, 0, 0, kAd10xClasses, kAd102Display, limits(5, 3, 4, 1, 6, 0, 1), 0, 0, 0},
    {0x197, "AD107", F::Ad10x, 89, true, true, false, false, 0x1f, 0, 0, kAd10xClasses, kAd102Display, limits(5, 3, 4, 1, 6, 0, 1), 0, 0, 0},
    {0x1a0, "GB100", F::Gb10x, 100, true, false, false, true, 0, 0, 0, kGb10xClasses, kNoDisplay, limits(8, 4, 8, 1, 20, 20, 8), 0, 0, 0},
    {0x1a2, "GB102", F::Gb10x, 100, true, false, false, true, 0, 0, 0, kGb10xClasses, kNoDisplay, limits(8, 4, 8, 1, 20, 10, 4), 0, 0, 0},
    {0x1b2, "GB202", F::Gb20x, 120, true, true, false, true, 0, 0, 0, kGb20xClasses, kGb202Display, limits(8, 4, 8, 1, 20, 10, 4), 0, 0, 0},
    {0x1b3, "GB203", F::Gb20x, 120, true, true, false, true, 0, 0, 0, kGb20xClasses, kGb202Display, limits(8, 4, 8, 1, 20, 0, 1), 0, 0, 0},
    {0x1b5, "GB205", F::Gb20x, 120, true, true, false, true, 0, 0, 0, kGb20xClasses, kGb202Display, limits(8, 4, 8, 1, 20, 0, 1), 0, 0, 0},
    {0x1b6, "GB206", F::Gb20x, 120, true, true, false, true, 0, 0, 0, kGb20xClasses, kGb202Display, limits(8, 4, 8, 1, 20, 0, 1), 0, 0, 0},
    {0x1b7, "GB207", F::Gb20x, 120, true, true, false, true, 0, 0, 0, kGb20xClasses, kGb202Display, limits(8, 4, 8, 1, 20, 0, 1), 0, 0, 0},
};

// Section 3: per-SM occupancy. SM 8.7 (Orin, Tegra) is listed because the SM rule of 1.1 produces it.
constexpr NvTuringOccupancy kOccupancy[] = {
    {75, 32, 16, 2, {32, 64}},
    {80, 64, 32, 8, {0, 8, 16, 32, 64, 100, 132, 164}},
    {86, 48, 16, 6, {0, 8, 16, 32, 64, 100}},
    {87, 48, 16, 8, {0, 8, 16, 32, 64, 100, 132, 164}},
    {89, 48, 24, 6, {0, 8, 16, 32, 64, 100}},
    {90, 64, 32, 10, {0, 8, 16, 32, 64, 100, 132, 164, 196, 228}},
    {100, 64, 32, 10, {0, 8, 16, 32, 64, 100, 132, 164, 196, 228}},
    {120, 48, 24, 6, {0, 8, 16, 32, 64, 100}},
};

// Turing device ID blocks (1.2, envytools pciid.rst).
struct DeviceBlock {
  uint16_t first, last, chipset;
};
constexpr DeviceBlock kTuringDeviceBlocks[] = {
    {0x1e00, 0x1e7f, 0x162}, {0x1e80, 0x1eff, 0x164}, {0x1f00, 0x1f7f, 0x166}, {0x1f80, 0x1fff, 0x167}, {0x2180, 0x21ff, 0x168},
};

constexpr uint32_t kBoot0 = 0x000000, kBoot1 = 0x000004, kBoot42 = 0x000a00;

}  // namespace

NvTuringBoot0 nv_turing_decode_boot0(uint32_t boot0) {
  NvTuringBoot0 out;
  out.chipset = static_cast<uint16_t>((boot0 & 0x1ff00000u) >> 20);
  out.chiprev = static_cast<uint8_t>(boot0 & 0xffu);
  const uint32_t architecture0 = (boot0 >> 24) & 0x1fu;
  const bool architecture1 = (boot0 >> 8) & 1u;
  out.pre_nv10 = architecture0 == 0;
  out.pre_fermi = !architecture1 & (architecture0 < 0xc);
  return out;
}

NvTuringBoot42 nv_turing_decode_boot42(uint32_t boot42) {
  NvTuringBoot42 out;
  out.architecture = static_cast<uint8_t>((boot42 >> 24) & 0x3fu);
  out.implementation = static_cast<uint8_t>((boot42 >> 20) & 0xfu);
  out.major_revision = static_cast<uint8_t>((boot42 >> 16) & 0xfu);
  out.minor_revision = static_cast<uint8_t>((boot42 >> 12) & 0xfu);
  out.chipset = static_cast<uint16_t>((uint32_t{out.architecture} << 4) | out.implementation);
  return out;
}

uint8_t nv_turing_sm_version(uint16_t chipset) {
  // 1.1: "0x1b0 and above 12.0, 0x1a0 and above 10.0, 0x190 and above 8.9, 0x180 and above 9.0, 0x17b 8.7, 0x172 and above 8.6,
  // 0x170 and above 8.0, 0x160 and above 7.5", tested in that order.
  if (chipset >= 0x1b0) return 120;
  if (chipset >= 0x1a0) return 100;
  if (chipset >= 0x190) return 89;
  if (chipset >= 0x180) return 90;
  if (chipset == 0x17b) return 87;
  if (chipset >= 0x172) return 86;
  if (chipset >= 0x170) return 80;
  if (chipset >= 0x160) return 75;
  return 0;
}

const NvTuringOccupancy* nv_turing_occupancy(uint8_t sm) {
  for (const NvTuringOccupancy& row : kOccupancy) {
    if (row.sm == sm) return &row;
  }
  return nullptr;
}

ArrayView<const NvTuringChip> nv_turing_chips() { return ArrayView<const NvTuringChip>(kChips); }

const NvTuringChip* nv_turing_find_chip(uint16_t chipset) {
  for (const NvTuringChip& chip : kChips) {
    if (chip.chipset == chipset) return &chip;
  }
  return nullptr;
}

const char* nv_turing_family_name(NvTuringFamily family) {
  switch (family) {
    case F::Tu10x: return "TU10x";
    case F::Tu11x: return "TU11x";
    case F::Ga100: return "GA100";
    case F::Ga10x: return "GA10x";
    case F::Gh100: return "GH100";
    case F::Ad10x: return "AD10x";
    case F::Gb10x: return "GB10x";
    case F::Gb20x: return "GB20x";
  }
  return "unknown";
}

NvTuringPlatform nv_turing_platform(const NvTuringChip& chip) {
  NvTuringPlatform p{};
  const bool hopper = chip.hopper_or_later();
  p.dma_bits = hopper ? 52 : 47;
  p.pci_config_mirror = hopper ? 0x092000 : 0x088000;
  p.pramin_window_register = hopper ? 0x10fd40 : 0x001700;
  p.pramin_base_bits = chip.blackwell() ? 23 : (hopper ? 22 : 24);
  p.pramin_has_target = !hopper;
  p.display_fuse_register = chip.turing() ? 0x021c04 : 0x820c04;
  p.vram_from_usable_size = chip.ga102_or_later();
  // GH100 and GB10x 0x0200bc, GB20x 0xad00bc (TuringAndLater.md 7.1 names GH100 and GB202; GspRm.md 7.3 adds GB10x).
  p.fsp_boot_status = chip.family == F::Gb20x ? 0xad00bc : (chip.hopper_or_later() ? 0x0200bc : 0);
  p.pbdma_stride = chip.turing() ? 0x2000 : 0x800;
  p.pmc_enable = 0x000200;
  p.zbc_index_bits = chip.ga102_or_later() ? 5 : 4;
  return p;
}

uint16_t nv_turing_pick_class(ArrayView<const uint32_t> available, NvTuringClassRole role) {
  // 10.5: per role the numerically highest class whose low byte is 0xb5 (copy), 0x2d (2D), 0x97 (3D), 0x40 or else 0x39 (memory to
  // memory), 0xc0 (compute) or 0xb0 (video decode).
  auto highest = [&](uint32_t low) {
    uint32_t best = 0;
    for (uint32_t c : available) {
      const bool match = (c & 0xffu) == low && c <= 0xffffu;
      best = match && c > best ? c : best;
    }
    return static_cast<uint16_t>(best);
  };
  switch (role) {
    case NvTuringClassRole::Copy: return highest(0xb5);
    case NvTuringClassRole::TwoD: return highest(0x2d);
    case NvTuringClassRole::ThreeD: return highest(0x97);
    case NvTuringClassRole::MemoryToMemory: {
      const uint16_t inline_to_memory = highest(0x40);
      return inline_to_memory != 0 ? inline_to_memory : highest(0x39);
    }
    case NvTuringClassRole::Compute: return highest(0xc0);
    case NvTuringClassRole::VideoDecode: return highest(0xb0);
  }
  return 0;
}

uint16_t nv_turing_chipset_from_device_id(uint16_t device_id) {
  for (const DeviceBlock& block : kTuringDeviceBlocks) {
    if (device_id >= block.first && device_id <= block.last) return block.chipset;
  }
  return 0;
}

NvTuringIdentifyStatus nv_turing_identify(driver::IRegisterSpace& bar0, NvTuringIdentity* out) {
  *out = NvTuringIdentity{};
  // BOOT_1 first (1.2). The document gives no value that marks a big-endian register space, so the read only proves that the GPU
  // answers; the endianness switch is an open gap of the status file.
  out->boot1 = bar0.read32(kBoot1);
  out->boot0 = bar0.read32(kBoot0);
  out->boot42 = bar0.read32(kBoot42);
  if ((out->boot0 == 0xffffffffu) | (out->boot1 == 0xffffffffu) | (out->boot42 == 0xffffffffu)) [[unlikely]] {
    return NvTuringIdentifyStatus::Dead;
  }
  out->decoded0 = nv_turing_decode_boot0(out->boot0);
  if (out->decoded0.pre_nv10) [[unlikely]] return NvTuringIdentifyStatus::PreNv10;
  if (out->decoded0.pre_fermi) [[unlikely]] return NvTuringIdentifyStatus::PreFermi;
  out->decoded42 = nv_turing_decode_boot42(out->boot42);
  if (out->decoded42.chipset != out->decoded0.chipset) [[unlikely]] return NvTuringIdentifyStatus::Mismatch;
  const uint16_t chipset = out->decoded42.chipset;
  if ((chipset < 0x160) | (chipset >= 0x1c0)) [[unlikely]] return NvTuringIdentifyStatus::NotThisFamily;
  out->chip = nv_turing_find_chip(chipset);
  if (!out->chip) [[unlikely]] return NvTuringIdentifyStatus::UnknownChip;
  return NvTuringIdentifyStatus::Ok;
}

const char* nv_turing_identify_status_name(NvTuringIdentifyStatus status) {
  switch (status) {
    case NvTuringIdentifyStatus::Ok: return "ok";
    case NvTuringIdentifyStatus::Dead: return "GPU does not answer (all-ones)";
    case NvTuringIdentifyStatus::PreNv10: return "pre-NV10 chip";
    case NvTuringIdentifyStatus::PreFermi: return "pre-Fermi chip";
    case NvTuringIdentifyStatus::Mismatch: return "BOOT_0 and BOOT_42 disagree";
    case NvTuringIdentifyStatus::NotThisFamily: return "not a Turing-or-later chip";
    case NvTuringIdentifyStatus::UnknownChip: return "unknown Turing-or-later chip";
  }
  return "unknown status";
}

bool nv_turing_display_fused_off(const NvTuringChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.display) return true;
  const uint32_t fuse = bar0.read32(nv_turing_platform(chip).display_fuse_register);
  if (fuse == 0xffffffffu) [[unlikely]] return true;   // a dead GPU: nothing to drive
  return (fuse & 1u) != 0;
}

}  // namespace hardware::nv_turing
