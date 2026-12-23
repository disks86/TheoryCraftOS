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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

intel_mem::CacheLevel gtt_cache_level(Group group, bool snooped, bool* granted) {
  const bool yes = snooped && supports_snooped_gtt(group);
  if (granted) *granted = yes;
  return yes ? intel_mem::CacheLevel::Cached : intel_mem::CacheLevel::Uncached;
}

MemStatus firmware_stolen_range(const intel_mem::IntelMemDevice& device, driver::IRegisterSpace& bridge, driver::IRegisterSpace& device_config,
                                StolenRange* out) {
  *out = StolenRange{};
  const uint16_t control = bridge.read16(reg::kBridgeGmchCtrl);
  const uint32_t bsm = device_config.read32(reg::kConfigBsm);
  if (control == 0xFFFFu || bsm == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  uint64_t bytes = 0;
  const MemStatus size = intel_mem::decode_stolen_size(device, control, &bytes);
  if (size != MemStatus::Ok) [[unlikely]] return size;
  out->base = bsm & 0xFFF00000u;
  out->bytes = bytes;
  return MemStatus::Ok;
}

bool decode_stolen_reserved(uint32_t value, uint64_t* hole_base) {
  *hole_base = 0;
  if ((value & 1u) == 0 || (value & 0xFFF0u) == 0) return false;
  *hole_base = uint64_t{value & 0xFFF0u} << 16;
  return true;
}

MemStatus apply_ironlake_stolen_hole(IntelGen4Mmio& mmio, Group group, intel_mem::StolenLayout* layout) {
  if (group != Group::Ironlake) return MemStatus::Ok;
  const uint32_t value = mmio.read32(reg::kElkStolenReserved);
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  uint64_t hole = 0;
  if (!decode_stolen_reserved(value, &hole) || layout->stolen_bytes == 0) return MemStatus::Ok;
  if (hole < layout->stolen_base || hole >= layout->stolen_end()) [[unlikely]] {
    layout->stolen_usable = false;   // a hole that is not inside stolen memory: do not trust either
    return MemStatus::Ok;
  }
  // Keep the lower of two holes if the library already found one.
  if (layout->reserved_bytes == 0 || hole < layout->reserved_base) {
    layout->reserved_base = hole;
    layout->reserved_bytes = layout->stolen_end() - hole;
  }
  return MemStatus::Ok;
}

void find_firmware_mappings(driver::IRegisterSpace& gtt, uint64_t entries, const StolenRange& stolen, uint64_t* start, uint64_t* bytes) {
  *start = 0;
  *bytes = 0;
  const uint64_t limit = gtt.length() / 4;
  if (entries > limit) entries = limit;
  bool found = false;
  uint64_t first = 0, last = 0;
  for (uint64_t index = 0; index < entries; ++index) {
    const uint32_t entry = gtt.read32(index * 4);
    const bool ours = (entry & 1u) != 0 && entry != 0xFFFFFFFFu && stolen.contains(gtt_entry_address(entry));
    if (!ours) continue;
    if (!found) first = index;
    last = index;
    found = true;
  }
  if (!found) return;
  *start = first * 4096;
  *bytes = (last - first + 1) * 4096;
}

MemStatus detect_swizzle(IntelGen4Mmio& mmio, Group group, bool mobile, SwizzleModes* out) {
  const SwizzleModes k910{Swizzle::Bit9_10, Swizzle::Bit9};
  const SwizzleModes kUnknown{Swizzle::Unknown, Swizzle::Unknown};
  *out = SwizzleModes{};
  if (group == Group::Ironlake) {
    *out = k910;
    return MemStatus::Ok;
  }
  if (!mobile) {   // 965G group and the desktop G45 group
    const uint16_t c0 = mmio.read16(reg::kC0Drb3), c1 = mmio.read16(reg::kC1Drb3);
    if (c0 == 0xFFFFu && c1 == 0xFFFFu) [[unlikely]] return MemStatus::Dead;
    *out = c0 == c1 ? k910 : kUnknown;
    return MemStatus::Ok;
  }
  const uint32_t dcc = mmio.read32(reg::kDcc);
  if (dcc == 0xFFFFFFFFu) {   // the MCHBAR mirror is not readable
    *out = kUnknown;
    return MemStatus::Ok;
  }
  switch (dcc & 3u) {
    case 0:
    case 1: *out = SwizzleModes{}; break;   // single channel, dual asymmetric
    case 2:
      if ((dcc & (1u << 10)) != 0) *out = k910;
      else if ((dcc & (1u << 9)) == 0) *out = {Swizzle::Bit9_10_11, Swizzle::Bit9_11};
      else *out = {Swizzle::Bit9_10_17, Swizzle::Bit9_17};
      break;
    default: *out = kUnknown; break;   // mode 3 is not in the table
  }
  if ((mmio.read32(reg::kDcc2) & (1u << 20)) == 0) *out = kUnknown;   // "L-shaped" memory, whatever DCC said
  return MemStatus::Ok;
}

MemStatus program_swizzle_bit(IntelGen4Mmio& mmio, Group group) {
  if (group != Group::Ironlake) return MemStatus::Ok;
  const uint32_t value = mmio.read32(kDispArbCtl);
  if (value == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
  if ((value & kDispTileSurfaceSwizzling) == 0) mmio.write32(kDispArbCtl, value | kDispTileSurfaceSwizzling);
  return MemStatus::Ok;
}

uint64_t swizzle_offset(Swizzle swizzle, uint64_t offset, uint64_t physical) {
  const uint64_t b9 = (offset >> 9) & 1u, b10 = (offset >> 10) & 1u, b11 = (offset >> 11) & 1u, b17 = (physical >> 17) & 1u;
  uint64_t flip = 0;
  switch (swizzle) {
    case Swizzle::None:
    case Swizzle::Unknown: return offset;
    case Swizzle::Bit9: flip = b9; break;
    case Swizzle::Bit9_10: flip = b9 ^ b10; break;
    case Swizzle::Bit9_11: flip = b9 ^ b11; break;
    case Swizzle::Bit9_10_11: flip = b9 ^ b10 ^ b11; break;
    case Swizzle::Bit9_17: flip = b9 ^ b17; break;
    case Swizzle::Bit9_10_17: flip = b9 ^ b10 ^ b17; break;
  }
  return offset ^ (flip << 6);
}

bool swizzle_needs_pinning(const SwizzleModes& modes) {
  auto pin = [](Swizzle s) { return s == Swizzle::Unknown || s == Swizzle::Bit9_17 || s == Swizzle::Bit9_10_17; };
  return pin(modes.x) || pin(modes.y);
}

uint32_t kept_pgtbl_ctl(Group group, uint32_t pgtbl_ctl) { return is_gen4(group) ? (pgtbl_ctl | reg::kPgtblEnable) : (pgtbl_ctl & ~reg::kPgtblEnable); }

MemStatus resume_gtt_enable(IntelGen4Mmio& mmio, Group group, uint32_t kept) {
  mmio.write32(reg::kGfxFlshCntl, 0);
  mmio.write32(reg::kPgtblCtl, kept);
  if (is_gen4(group)) {
    const uint32_t check = mmio.read32(reg::kPgtblCtl);
    if (check == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if ((check & reg::kPgtblEnable) == 0) [[unlikely]] return MemStatus::Invalid;
  }
  mmio.write32(reg::kGfxFlshCntl, 0);
  return MemStatus::Ok;
}

uint32_t state_alignment(StateKind kind) {
  constexpr uint32_t kAlignments[] = {32, 64, 32, 32, 32, 32, 64, 32};
  const uint32_t index = static_cast<uint32_t>(kind);
  return index < sizeof(kAlignments) / sizeof(kAlignments[0]) ? kAlignments[index] : 64;
}

MemStatus IntelGen4StateBuffer::init(ArrayView<uint8_t> memory, uint64_t gpu_base) {
  memory_ = ArrayView<uint8_t>();
  used_ = 0;
  if (memory.size() == 0 || memory.size() > kStateBufferMax || (gpu_base & 63u) != 0) [[unlikely]] return MemStatus::BadArgument;
  memory_ = memory;
  gpu_base_ = gpu_base;
  return MemStatus::Ok;
}

MemStatus IntelGen4StateBuffer::allocate(StateKind kind, uint32_t bytes, uint32_t* offset, ArrayView<uint8_t>* view) {
  *offset = 0;
  *view = ArrayView<uint8_t>();
  if (bytes == 0 || memory_.size() == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t align = state_alignment(kind);
  const uint64_t at = (uint64_t{used_} + align - 1) & ~uint64_t{align - 1};
  if (at > memory_.size() || bytes > memory_.size() - at) return MemStatus::NoSpace;   // full: an ordinary outcome
  *view = memory_.subview(Slice(at, bytes));
  view->fill(0);
  *offset = static_cast<uint32_t>(at);
  used_ = static_cast<uint32_t>(at + bytes);
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
