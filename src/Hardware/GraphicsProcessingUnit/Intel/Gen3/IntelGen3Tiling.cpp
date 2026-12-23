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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kMaxTiledPitch = 8192;

bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
uint32_t log2_of(uint64_t v) { return 63u - static_cast<uint32_t>(__builtin_clzll(v)); }   // v != 0
// The smallest power of two >= v (v <= 2^63).
uint64_t round_up_pow2(uint64_t v) { return v <= 1 ? 1 : uint64_t{1} << (64 - __builtin_clzll(v - 1)); }

uint64_t fence_range(const Chip& chip) { return chip.gen2() ? 128 * kMiB : 256 * kMiB; }   // the start fields: 8 bits of 512 KiB / 1 MiB

}  // namespace

TileShape tile_shape(const Chip& chip, Tiling tiling) {
  if (tiling == Tiling::None) return {64, 2, 0};
  if (chip.gen2()) return {128, 16, 2048};
  if (tiling == Tiling::X || chip.i915_class()) return {512, 8, 4096};
  return {128, 32, 4096};
}

uint64_t fence_region_bytes(const Chip& chip, uint64_t bytes) {
  if (bytes == 0 || bytes > fence_range(chip)) [[unlikely]] return 0;
  const uint64_t region = round_up_pow2(bytes);
  return region < chip.min_fence_bytes() ? chip.min_fence_bytes() : region;
}

bool surface_layout(const Chip& chip, Tiling tiling, uint32_t pitch, uint32_t height, bool relaxed_fencing, SurfaceLayout* out) {
  *out = SurfaceLayout{};
  if (pitch == 0 || height == 0) [[unlikely]] return false;
  if (tiling != Tiling::None) {
    const TileShape tile = tile_shape(chip, tiling);
    uint64_t tiled_pitch = round_up_pow2(pitch);
    if (tiled_pitch < tile.width) tiled_pitch = tile.width;
    const uint64_t rows = (uint64_t{height} + tile.height - 1) / tile.height * tile.height;
    const uint64_t size = tiled_pitch * rows;
    uint64_t object = (size + 4095) & ~uint64_t{4095};
    if (!relaxed_fencing) object = round_up_pow2(size) < chip.min_fence_bytes() ? chip.min_fence_bytes() : round_up_pow2(size);
    if (tiled_pitch <= kMaxTiledPitch && object <= chip.max_fence_bytes()) {
      out->tiling = tiling;
      out->pitch = static_cast<uint32_t>(tiled_pitch);
      out->height = static_cast<uint32_t>(rows);
      out->bytes = object;
      out->fence_bytes = fence_region_bytes(chip, object);
      return out->fence_bytes != 0;
    }
    // 9.3 rules 2 and 5: too wide or too large for a fence: untiled instead.
  }
  if (pitch > UINT32_MAX - 63) [[unlikely]] return false;
  const uint64_t linear_pitch = (uint64_t{pitch} + 63) & ~uint64_t{63};
  const uint64_t rows = (uint64_t{height} + 1) & ~uint64_t{1};
  out->tiling = Tiling::None;
  out->pitch = static_cast<uint32_t>(linear_pitch);
  out->height = static_cast<uint32_t>(rows);
  out->bytes = (linear_pitch * rows + 4095) & ~uint64_t{4095};
  return true;
}

bool fence_encode(const Chip& chip, uint64_t start, uint64_t bytes, Tiling tiling, uint32_t pitch, uint32_t* value) {
  *value = 0;
  if (tiling == Tiling::None) [[unlikely]] return false;
  if (!power_of_two(bytes) || bytes < chip.min_fence_bytes() || (start & (bytes - 1)) != 0) [[unlikely]] return false;
  if (bytes > fence_range(chip) || start > fence_range(chip) - bytes) [[unlikely]] return false;
  const uint32_t width = tile_shape(chip, tiling).width;
  if (!power_of_two(pitch) || pitch < width || pitch > kMaxTiledPitch) [[unlikely]] return false;
  const uint32_t pitch_field = log2_of(pitch / width);
  if (pitch_field > (chip.gen2() ? 6u : 4u)) [[unlikely]] return false;
  const uint32_t size_field = log2_of(bytes / chip.min_fence_bytes());
  const uint32_t start_field = static_cast<uint32_t>(start) & (chip.gen2() ? 0x07f80000u : 0x0ff00000u);
  *value = start_field | (tiling == Tiling::Y ? 1u << 12 : 0u) | (size_field << 8) | (pitch_field << 4) | 1u;
  return true;
}

// ---------------------------------------------------------------- fence management (9.4)

bool IntelGen3Fences::find(uint32_t owner, uint32_t* index) const {
  for (uint32_t i = 0; i < count(); ++i) {
    if (slots_[i].owner == owner) {
      *index = i;
      return true;
    }
  }
  return false;
}

Status IntelGen3Fences::write(uint32_t index, uint32_t value) {
  mmio_.write32(reg::fence(index), value);
  const uint32_t back = mmio_.read32(reg::fence(index));
  return back == 0xFFFFFFFFu ? Status::Dead : Status::Ok;
}

Status IntelGen3Fences::acquire(uint32_t owner, uint32_t value, uint32_t* index) {
  *index = 0;
  if (owner == kNoOwner || (value & 1u) == 0) [[unlikely]] return Status::BadArgument;
  uint32_t slot = 0;
  bool have = find(owner, &slot);
  if (!have) have = find(kNoOwner, &slot);
  // Steal: least recently used first, pinned fences never; an owner that cannot give its fence up is skipped.
  bool tried[kMaxFences] = {};
  while (!have) {
    uint32_t best = kMaxFences;
    for (uint32_t i = 0; i < count(); ++i) {
      const bool candidate = slots_[i].pins == 0 && !tried[i];
      if (candidate && (best == kMaxFences || slots_[i].used < slots_[best].used)) best = i;
    }
    if (best == kMaxFences) return Status::Busy;   // normal when everything is in use: the caller waits
    tried[best] = true;
    if (owners_.revoke_fence(slots_[best].owner)) {
      slot = best;
      have = true;
    }
  }
  Slot& s = slots_[slot];
  s.owner = owner;
  s.value = value;
  s.used = ++clock_;
  *index = slot;
  return write(slot, value);
}

void IntelGen3Fences::release(uint32_t owner) {
  uint32_t slot = 0;
  if (owner == kNoOwner || !find(owner, &slot)) return;
  slots_[slot] = Slot{};
  (void)write(slot, 0);
}

void IntelGen3Fences::pin(uint32_t index) {
  if (index < count()) ++slots_[index].pins;
}

void IntelGen3Fences::unpin(uint32_t index) {
  if (index < count() && slots_[index].pins > 0) --slots_[index].pins;
}

void IntelGen3Fences::touch(uint32_t owner) {
  uint32_t slot = 0;
  if (find(owner, &slot)) slots_[slot].used = ++clock_;
}

Status IntelGen3Fences::restore() {
  bool dead = false;
  for (uint32_t i = 0; i < count(); ++i) dead |= write(i, slots_[i].value) == Status::Dead;
  return dead ? Status::Dead : Status::Ok;
}

// ---------------------------------------------------------------- swizzle (9.5)

SwizzleModes detect_swizzle(const Chip& chip, driver::IRegisterSpace& mmio) {
  if (chip.gen2()) return {Swizzle::None, Swizzle::None};
  if (chip.is(ChipClass::G33)) {
    if (mmio.read16(reg::kC0Drb3) == mmio.read16(reg::kC1Drb3)) return {Swizzle::Bit9_10, Swizzle::Bit9};
    return {Swizzle::Unknown, Swizzle::Unknown};
  }
  const uint32_t dcc = mmio.read32(reg::kDcc);
  if (dcc == 0xFFFFFFFFu) return {Swizzle::Unknown, Swizzle::Unknown};
  switch (dcc & reg::kDccAddressingMask) {
    case reg::kDccSingle:
    case reg::kDccDualAsymmetric: return {Swizzle::None, Swizzle::None};
    case reg::kDccDualInterleaved:
      if (dcc & reg::kDccChannelXorDisable) return {Swizzle::Bit9_10, Swizzle::Bit9};
      if (dcc & reg::kDccXorBit17) return {Swizzle::Bit9_10_17, Swizzle::Bit9_17};
      return {Swizzle::Bit9_10_11, Swizzle::Bit9_11};
    default: return {Swizzle::Unknown, Swizzle::Unknown};   // mode 3 is not listed in 9.5
  }
}

bool swap_bit17_halves(ByteView page) {
  if (page.size() == 0 || (page.size() % 128) != 0) [[unlikely]] return false;
  uint8_t half[64];
  const ByteView temp(half);
  for (uint64_t at = 0; at < page.size(); at += 128) {
    const ByteView low = page.subview(at, 64), high = page.subview(at + 64, 64);
    (void)temp.copy_from(ConstByteView(low));
    (void)low.copy_from(ConstByteView(high));
    (void)high.copy_from(ConstByteView(temp));
  }
  return true;
}

bool record_bit17(ArrayView<const uint64_t> pages, ArrayView<uint64_t> bits) {
  if (bits.size() < (pages.size() + 63) / 64) [[unlikely]] return false;
  for (uint64_t& w : bits) w = 0;
  uint64_t index = 0;
  for (const uint64_t page : pages) {
    bits[index / 64] |= ((page >> 17) & 1u) << (index % 64);
    ++index;
  }
  return true;
}

bool bit17_changed(ArrayView<const uint64_t> bits, uint64_t index, uint64_t page_bus) {
  uint64_t word = 0;
  if (!bits.try_get(index / 64, &word)) [[unlikely]] return false;
  return ((word >> (index % 64)) & 1u) != ((page_bus >> 17) & 1u);
}

}  // namespace hardware::intel_gen3
