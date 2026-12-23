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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Resources.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

static_assert(kGmchControl == intel_mem::kSnbGmchControl && kBsm == intel_mem::kBsm);
static_assert(reg::kGen6StolenReserved == intel_mem::kStolenReserved);

namespace {

constexpr uint64_t kAllOnes32 = 0xFFFFFFFFu;

// The width mask of a 1, 2 or 4 byte access.
constexpr uint32_t width_mask(uint8_t bytes) { return bytes >= 4 ? 0xFFFFFFFFu : ((1u << (8u * bytes)) - 1u); }

constexpr bool valid_access(uint64_t offset, uint8_t bytes) {
  return (bytes == 1 || bytes == 2 || bytes == 4) && offset < 256 && offset + bytes <= 256 && (offset & (bytes - 1u)) == 0;
}

}  // namespace

uint64_t IntelGen7PciConfig::read(uint64_t offset, uint8_t bytes) {
  if (!valid_access(offset, bytes)) [[unlikely]] return bytes >= 8 ? ~uint64_t{0} : width_mask(bytes);
  const uint16_t dword = static_cast<uint16_t>(offset & ~uint64_t{3});
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  return (bus_.read32(address_, dword) >> shift) & width_mask(bytes);
}

void IntelGen7PciConfig::write(uint64_t offset, uint8_t bytes, uint64_t value) {
  if (!valid_access(offset, bytes)) [[unlikely]] return;
  const uint16_t dword = static_cast<uint16_t>(offset & ~uint64_t{3});
  if (bytes == 4) {
    bus_.write32(address_, dword, static_cast<uint32_t>(value));
    return;
  }
  const uint32_t shift = static_cast<uint32_t>(offset & 3u) * 8u;
  const uint32_t mask = width_mask(bytes) << shift;
  uint32_t merged = bus_.read32(address_, dword);
  // The status word (0x06) is write-one-to-clear: a write of the command word must not write its set bits back.
  if (dword == kPciCommand && offset < kPciCommand + 2) merged &= 0x0000FFFFu;
  merged = (merged & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
  bus_.write32(address_, dword, merged);
}

MemStatus size_bar(driver::IRegisterSpace& config, uint32_t offset, BarInfo* out) {
  *out = BarInfo{};
  if (offset < 0x10 || offset > 0x24 || (offset & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t low = config.read32(offset);
  if (low == kAllOnes32) [[unlikely]] return MemStatus::Dead;
  if ((low & 1u) != 0) [[unlikely]] return MemStatus::Invalid;   // an I/O BAR
  const uint32_t type = (low >> 1) & 3u;
  if (type == 1 || type == 3) [[unlikely]] return MemStatus::Invalid;   // reserved types
  const bool is64 = type == 2;
  if (is64 && offset == 0x24) [[unlikely]] return MemStatus::Invalid;
  const uint32_t high = is64 ? config.read32(offset + 4) : 0;
  // Sizing: decoding off, all-ones in, the mask out, everything back.
  const uint16_t command = config.read16(kPciCommand);
  config.write16(kPciCommand, static_cast<uint16_t>(command & ~(kPciCommandIo | kPciCommandMemory)));
  config.write32(offset, 0xFFFFFFFFu);
  const uint32_t low_mask = config.read32(offset);
  uint32_t high_mask = 0xFFFFFFFFu;
  if (is64) {
    config.write32(offset + 4, 0xFFFFFFFFu);
    high_mask = config.read32(offset + 4);
    config.write32(offset + 4, high);
  }
  config.write32(offset, low);
  config.write16(kPciCommand, command);
  const uint64_t mask = (uint64_t{high_mask} << 32) | (low_mask & ~uint64_t{0xF});
  const uint64_t size = ~mask + 1;   // a 32-bit BAR: the upper dword of the mask reads all-ones
  if ((low_mask & ~uint32_t{0xF}) == 0 || size == 0 || (size & (size - 1)) != 0) [[unlikely]] return MemStatus::Invalid;
  out->base = (uint64_t{high} << 32) | (low & ~uint32_t{0xF});
  out->bytes = size;
  out->memory = true;
  out->is64 = is64;
  out->prefetchable = (low & (1u << 3)) != 0;
  return MemStatus::Ok;
}

MemStatus decode_gmch(uint16_t control, uint64_t* gtt_bytes, uint64_t* stolen_bytes) {
  const uint32_t ggms = (control >> 8) & 3u;
  if (ggms != 1 && ggms != 2) [[unlikely]] return MemStatus::Invalid;
  *gtt_bytes = uint64_t{ggms} << 20;
  *stolen_bytes = uint64_t{(control >> 3) & 0x1Fu} * (32ull << 20);
  return MemStatus::Ok;
}

MemStatus probe_resources(const Gen7Variant& variant, driver::IRegisterSpace& config, intel_mem::IntelMemUncore& uncore, bool virtualized,
                          Gen7Resources* out) {
  *out = Gen7Resources{};
  MemStatus st = size_bar(config, kBar0, &out->registers);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (out->registers.bytes != kRegisterBarBytes || !out->registers.is64) [[unlikely]] return MemStatus::Invalid;
  st = size_bar(config, kBar2, &out->aperture);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (!out->aperture.is64 || !out->aperture.prefetchable || out->aperture.bytes < kApertureMinBytes || out->aperture.bytes > kApertureMaxBytes)
      [[unlikely]] {
    return MemStatus::Invalid;
  }
  const uint16_t control = config.read16(kGmchControl);
  if (control == 0xFFFF) [[unlikely]] return MemStatus::Dead;
  out->gmch_control = control;
  out->bsm = config.read32(kBsm);
  if (out->bsm == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  uint64_t stolen_bytes = 0;
  st = decode_gmch(control, &out->gtt_bytes, &stolen_bytes);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  out->ggtt_entries = out->gtt_bytes / 4;
  out->ggtt_bytes = out->ggtt_entries * 4096;
  out->mappable_bytes = out->aperture.bytes;
  if (out->mappable_bytes > out->ggtt_bytes) [[unlikely]] return MemStatus::Invalid;
  // Stolen base, size and the reserved range of the chip (GEN6_STOLEN_RESERVED, section 4).
  intel_mem::StolenSources sources;
  sources.device = &config;
  sources.aperture_bytes = out->aperture.bytes;
  sources.virtualized = virtualized;
  st = intel_mem::probe_stolen(mem_device(variant), uncore, sources, &out->stolen);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  // The wave 1 decode and section 4 must agree on every number this unit hands on.
  if (out->stolen.gtt_bytes != out->gtt_bytes || out->stolen.stolen_bytes != stolen_bytes ||
      out->stolen.stolen_base != (out->bsm & 0xFFF00000u)) [[unlikely]] {
    return MemStatus::Invalid;
  }
  if (variant.hsw()) {
    uint32_t cap = 0;
    if (!uncore.read32(kHswEdramCap, &cap)) [[unlikely]] return MemStatus::NoWake;
    if (cap == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    out->edram = (cap & kHswEdramPresent) != 0;
    out->edram_bytes = out->edram ? kHswEdramBytes : 0;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
