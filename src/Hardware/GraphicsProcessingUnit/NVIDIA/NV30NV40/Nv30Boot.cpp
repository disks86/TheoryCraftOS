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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Boot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {
namespace {

// CRTC indices of the pre-POST check and the lock / owner registers (sections 6 and 12).
constexpr uint8_t kCrHTotal = 0x06;
constexpr uint8_t kCrOverflow = 0x07;
constexpr uint8_t kCrLock = 0x1f;
constexpr uint8_t kCrLsr = 0x25;
constexpr uint8_t kCrExtra = 0x41;
constexpr uint8_t kCrOwner = 0x44;
constexpr uint8_t kUnlockKey = 0x57;

}  // namespace

Nv30Status nv30_set_endianness(driver::IRegisterSpace& bar0, bool host_big_endian, Nv30Endian* out) {
  Nv30Endian result;
  result.boot1 = bar0.read32(reg::kBoot1);
  if (result.boot1 == 0xffffffffu) [[unlikely]] return Nv30Status::NoDevice;
  result.switch_works = result.boot1 == 0 || result.boot1 == reg::kBoot1Swap;
  result.mmio_big_endian = result.boot1 == reg::kBoot1Swap;   // a switch that does not work is taken as little-endian
  if (result.mmio_big_endian != host_big_endian) {
    const uint32_t wanted = host_big_endian ? reg::kBoot1Swap : 0u;
    bar0.write32(reg::kBoot1, wanted);
    (void)bar0.read32(reg::kBoot0);
    result.switched = true;
    if (bar0.read32(reg::kBoot1) != wanted) [[unlikely]] {
      if (out) *out = result;
      return Nv30Status::NoDevice;
    }
  }
  if (out) *out = result;
  return Nv30Status::Ok;
}

Nv30Status nv30_identify(driver::IRegisterSpace& bar0, Nv30Identity* out) {
  if (!out) [[unlikely]] return Nv30Status::BadArgument;
  Nv30Identity id;
  id.boot0 = bar0.read32(reg::kBoot0);
  if (id.boot0 == 0xffffffffu) [[unlikely]] return Nv30Status::NoDevice;
  const uint32_t chipset = (id.boot0 & 0x1ff00000u) >> 20;
  if (chipset > 0xffu || !nv30_describe_chip(static_cast<uint8_t>(chipset)).has_value()) [[unlikely]] return Nv30Status::Unsupported;
  id.chipset = static_cast<uint8_t>(chipset);
  id.revision = static_cast<uint8_t>(id.boot0 & 0xffu);
  id.straps = bar0.read32(reg::kPextdevBoot0);
  id.crystal_khz = nv30_crystal_khz(id.straps);
  *out = id;
  return Nv30Status::Ok;
}

void nv30_pmc_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPmcEnable, 0xffffffffu);
  if (chip.nv44_class) {
    const uint32_t vram = bar0.read32(reg::kPfbVramSize);
    bar0.write32(reg::kHostMemWindow + 0x0, vram);
    bar0.write32(reg::kHostMemWindow + 0x4, 0);
    bar0.write32(reg::kHostMemWindow + 0x8, 0);
    bar0.write32(reg::kHostMemWindow + 0xc, vram);
  } else {
    bar0.write32(reg::kRomShadowEnable, 1);
  }
}

Nv30Status nv30_reset_engine(driver::IRegisterSpace& bar0, uint32_t enable_bit) {
  if (enable_bit != reg::kEnablePmpeg && enable_bit != reg::kEnablePfifo && enable_bit != reg::kEnablePgraph) [[unlikely]]
    return Nv30Status::BadArgument;
  bar0.clear_bits32(reg::kPmcEnable, enable_bit);
  bar0.set_bits32(reg::kPmcEnable, enable_bit);
  return Nv30Status::Ok;
}

uint32_t nv30_head0_htotal(nv_evo::NvEvoNv04Vga& vga) {
  const uint32_t cr06 = vga.crtc(0, kCrHTotal);
  const uint32_t cr07 = vga.crtc(0, kCrOverflow);
  const uint32_t cr25 = vga.crtc(0, kCrLsr);
  const uint32_t cr41 = vga.crtc(0, kCrExtra);
  return cr06 | (cr07 & 0x01u) << 8 | (cr07 & 0x20u) << 4 | (cr25 & 0x01u) << 10 | (cr41 & 0x01u) << 11;
}

Nv30Status nv30_pre_post_check(driver::IRegisterSpace& bar0, nv_evo::NvEvoNv04Vga& vga, Nv30PostCheck* out) {
  if (!out) [[unlikely]] return Nv30Status::BadArgument;
  Nv30PostCheck check;
  bar0.set_bits32(reg::kPmcEnable, reg::kEnableI2c);
  check.saved.lock = vga.crtc(0, kCrLock);
  vga.set_locked(0, false);
  check.saved.owner = vga.crtc(0, kCrOwner);
  vga.set_crtc(0, kCrOwner, 0);   // step 5 writes owner 0 on every chip, one head or two
  check.htotal = nv30_head0_htotal(vga);
  // Every port reading all-ones (owner, lock and the totals): the CRTC block does not answer.
  if (check.saved.owner == 0xffu && check.saved.lock == 0xffu && check.htotal == 0xfffu) [[unlikely]] {
    *out = check;
    return Nv30Status::NoDevice;
  }
  check.posted = check.htotal != 0;
  *out = check;
  return Nv30Status::Ok;
}

void nv30_vga_restore(nv_evo::NvEvoNv04Vga& vga, const Nv30VgaSaved& saved) {
  vga.set_crtc(0, kCrOwner, saved.owner);
  if (saved.lock != kUnlockKey) vga.set_locked(0, true);
}

const char* nv30_ram_type_name(Nv30RamType type) {
  switch (type) {
    case Nv30RamType::Unknown: return "unknown";
    case Nv30RamType::Sdram: return "SDRAM";
    case Nv30RamType::Ddr1: return "DDR1";
    case Nv30RamType::Ddr2: return "DDR2";
    case Nv30RamType::Gddr2: return "GDDR2";
    case Nv30RamType::Gddr3: return "GDDR3";
  }
  return "unknown";
}

Nv30Status nv30_detect_memory(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Memory* out) {
  if (!out) [[unlikely]] return Nv30Status::BadArgument;
  const uint32_t size = bar0.read32(reg::kPfbVramSize);
  if (size == 0xffffffffu) [[unlikely]] return Nv30Status::NoDevice;
  Nv30Memory memory;
  memory.vram_bytes = uint64_t{size & 0xff000000u};
  if (memory.vram_bytes == 0) [[unlikely]] return Nv30Status::BadArgument;
  memory.partitions = (bar0.read32(reg::kPfbCfg0) & 3u) + 1u;
  if (chip.igp) {
    memory.type = Nv30RamType::Unknown;   // C51-style IGPs: system memory, type unknown (section 7 step 7)
  } else if (chip.rankine || chip.is(0x40) || chip.is(0x45)) {
    static constexpr Nv30RamType kNv3x[4] = {Nv30RamType::Sdram, Nv30RamType::Ddr1, Nv30RamType::Gddr3, Nv30RamType::Gddr2};
    static constexpr Nv30RamType kNv40[4] = {Nv30RamType::Sdram, Nv30RamType::Ddr1, Nv30RamType::Gddr3, Nv30RamType::Ddr2};
    const uint32_t code = (bar0.read32(0x001218) >> 8) & 3u;
    memory.type = chip.rankine ? kNv3x[code] : kNv40[code];
  } else if (chip.is(0x49) || chip.is(0x4b)) {
    static constexpr Nv30RamType kNv49[4] = {Nv30RamType::Ddr1, Nv30RamType::Ddr2, Nv30RamType::Gddr3, Nv30RamType::Unknown};
    memory.type = kNv49[bar0.read32(0x100914) & 3u];
  } else {
    // 0x100474: bit 0 DDR1, bit 1 DDR2, bit 2 GDDR3; the lowest set bit wins.
    const uint32_t bits = bar0.read32(0x100474) & 7u;
    memory.type = (bits & 1u) ? Nv30RamType::Ddr1 : (bits & 2u) ? Nv30RamType::Ddr2 : (bits & 4u) ? Nv30RamType::Gddr3 : Nv30RamType::Unknown;
  }
  *out = memory;
  return Nv30Status::Ok;
}

uint32_t nv30_timing_reference(const Nv30Chip& chip, driver::IRegisterSpace& bar0, uint32_t input, uint32_t k, uint32_t i) {
  uint32_t word = 0;
  const int32_t base = static_cast<int32_t>((input >> (8u * i)) & 0xffu);
  for (uint32_t j = 0; j < 4; ++j) {
    int32_t bias = 0;
    if (!chip.is(0x30)) {
      const uint32_t raw = (bar0.read32(reg::kPfbTimingBias + 0x10u * k + 4u * j) >> (4u * (i ^ 1u))) & 0xfu;
      bias = (static_cast<int32_t>(raw ^ 0x8u) - 8) * 2;   // sign-extend the 4-bit value, then double it
    }
    int32_t value = base + bias;
    value = value < 0 ? 0 : value;
    value = value > 0x1f ? 0x1f : value;
    word |= (0x80u | static_cast<uint32_t>(value)) << (8u * j);
  }
  return word;
}

Nv30Status nv30_memory_timing(const Nv30Chip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.is(0x30) && !chip.is(0x31) && !chip.is(0x35)) [[unlikely]] return Nv30Status::Unsupported;
  const uint32_t input = bar0.read32(reg::kPfbTimingInput);
  const uint32_t sets = chip.is(0x31) ? 2u : 4u;
  uint32_t a[3];
  uint32_t b[2];
  for (uint32_t j = 0; j < 3; ++j) a[j] = nv30_timing_reference(chip, bar0, input, 0, j);
  for (uint32_t j = 0; j < 2; ++j) b[j] = nv30_timing_reference(chip, bar0, input, 1, j);
  for (uint32_t s = 0; s < sets; ++s) {
    for (uint32_t j = 0; j < 3; ++j) bar0.write32(reg::kPfbTimingSetA + 0xcu * s + 4u * j, a[j]);
    for (uint32_t j = 0; j < 2; ++j) bar0.write32(reg::kPfbTimingSetB + 8u * s + 4u * j, b[j]);
  }
  return Nv30Status::Ok;
}

void nv30_pfb_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0) {
  const uint8_t c = chip.chipset;
  if (c == 0x30 || c == 0x31 || c == 0x35) {
    (void)nv30_memory_timing(chip, bar0);   // cannot fail for these three
  } else if (c == 0x40 || c == 0x45) {
    bar0.clear_bits32(reg::kPfbNv40Unknown33c, 1u << 15);
  } else if (c == 0x41 || c == 0x42 || c == 0x43 || c == 0x47 || c == 0x49 || c == 0x4b) {
    bar0.write32(reg::kPfbGartControl, 1);
  } else if (chip.nv44_class) {
    bar0.write32(reg::kPfbNv44GartControl850, 0x80000000u);
    bar0.write32(reg::kPfbGartControl, 1);
  }
}

}  // namespace hardware::nv_nv30
