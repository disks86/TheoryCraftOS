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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_mem {

namespace {

constexpr bool is_pow2(uint64_t x) { return x != 0 && (x & (x - 1)) == 0; }
constexpr uint32_t log2_of(uint64_t x) { return 63u - static_cast<uint32_t>(__builtin_clzll(x)); }
constexpr uint64_t kPage = 4096;

bool is_915(const IntelMemDevice& d) { return d.platform == Platform::I915G || d.platform == Platform::I915GM; }

}  // namespace

uint32_t tile_width(const IntelMemDevice& d, Tiling tiling) {
  switch (tiling) {
    case Tiling::None: return 0;
    case Tiling::X: return d.graphics_version < 300 ? 128 : 512;
    case Tiling::Y: return d.graphics_version >= 300 && is_915(d) ? 512 : 128;
  }
  return 0;
}

uint32_t tile_height(Tiling tiling) { return tiling == Tiling::Y ? 32 : tiling == Tiling::X ? 8 : 0; }

uint32_t fence_register(const IntelMemDevice& d, uint32_t i) {
  const uint32_t v = d.graphics_version;
  if (v < 400) return i < 8 ? 0x2000 + 4 * i : 0x3000 + 4 * (i - 8);
  return (v < 600 ? 0x3000u : 0x100000u) + 8 * i;
}

uint32_t max_pitch(const IntelMemDevice& d) { return d.graphics_version >= 700 ? 0x800 : 0x400; }

MemStatus fence_layout(const IntelMemDevice& d, uint64_t object_bytes, uint32_t stride, Tiling tiling, uint64_t* fenced_bytes, uint64_t* alignment) {
  *fenced_bytes = *alignment = 0;
  const uint32_t v = d.graphics_version;
  const uint32_t width = tile_width(d, tiling);
  if (width == 0 || stride == 0 || stride % width != 0 || object_bytes == 0) [[unlikely]] return MemStatus::BadArgument;
  if (v < 400) {
    if (!is_pow2(stride) || stride > 8192) [[unlikely]] return MemStatus::BadArgument;
    if (log2_of(stride / width) > (v < 300 ? 6u : 4u)) [[unlikely]] return MemStatus::BadArgument;
    uint64_t size = v < 300 ? 512 * 1024 : 1024 * 1024;
    while (size < object_bytes) {
      if (size > (uint64_t{1} << 62)) [[unlikely]] return MemStatus::BadArgument;
      size <<= 1;
    }
    *fenced_bytes = size;
    *alignment = size;
    return MemStatus::Ok;
  }
  if (stride / 128 > max_pitch(d)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t row = uint64_t{stride} * tile_height(tiling);   // a multiple of 4 KiB: stride is a multiple of the tile width
  if (object_bytes > UINT64_MAX - row) [[unlikely]] return MemStatus::BadArgument;
  *fenced_bytes = (object_bytes + row - 1) / row * row;
  *alignment = kPage;
  return MemStatus::Ok;
}

MemStatus fence_encode(const IntelMemDevice& d, const FenceRegion& r, uint64_t* value) {
  *value = 0;
  const uint32_t v = d.graphics_version;
  const uint32_t width = tile_width(d, r.tiling);
  if (width == 0 || r.stride == 0 || r.stride % width != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t y = r.tiling == Tiling::Y ? 1u : 0u;
  if (v < 400) {
    const uint64_t unit = v < 300 ? 512 * 1024 : 1024 * 1024;
    const uint64_t start_mask = v < 300 ? 0x07F80000u : 0x0FF00000u;
    if (!is_pow2(r.size) || r.size < unit || (r.start & (r.size - 1)) != 0 || (r.start & ~start_mask) != 0) [[unlikely]] return MemStatus::BadArgument;
    if (!is_pow2(r.stride) || r.stride > 8192) [[unlikely]] return MemStatus::BadArgument;
    const uint32_t pitch = log2_of(r.stride / width);
    const uint32_t size_field = log2_of(r.size / unit);
    if (pitch > (v < 300 ? 6u : 4u) || size_field > 15) [[unlikely]] return MemStatus::BadArgument;
    *value = r.start | (y << 12) | (size_field << 8) | (pitch << 4) | 1u;
    return MemStatus::Ok;
  }
  const uint64_t row = uint64_t{r.stride} * tile_height(r.tiling);
  if (r.stride / 128 > max_pitch(d) || r.size == 0 || (r.start & (kPage - 1)) != 0 || (r.size & (kPage - 1)) != 0 || r.size % row != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (r.start >= (uint64_t{1} << 32) || r.size > (uint64_t{1} << 32) - r.start) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t last = r.start + r.size - kPage;
  const uint64_t pitch = r.stride / 128 - 1;
  uint64_t out = ((last >> 12) << 44) | r.start | (uint64_t{y} << 1) | 1u;
  out |= v >= 600 ? pitch << 32 : pitch << 2;
  *value = out;
  return MemStatus::Ok;
}

IntelMemFences::IntelMemFences(IntelMemUncore& uncore) : uncore_(uncore) {
  const uint32_t n = fence_count(uncore.device());
  count_ = n < kMaxFences ? n : kMaxFences;
}

MemStatus IntelMemFences::write_register(uint32_t index, uint64_t value) {
  const IntelMemDevice& d = uncore_.device();
  const uint32_t reg = fence_register(d, index);
  uint32_t posting = 0;
  if (d.graphics_version < 400) {
    if (!uncore_.write32(reg, static_cast<uint32_t>(value)) || !uncore_.read32(reg, &posting)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  // 9.4: low dword 0 and a posting read; the high dword; the low dword; a posting read. Clearing: the low dword first.
  if (!uncore_.write32(reg, 0) || !uncore_.read32(reg, &posting)) [[unlikely]] return MemStatus::NoWake;
  if (!uncore_.write32(reg + 4, static_cast<uint32_t>(value >> 32))) [[unlikely]] return MemStatus::NoWake;
  if (static_cast<uint32_t>(value) != 0 && !uncore_.write32(reg, static_cast<uint32_t>(value))) [[unlikely]] return MemStatus::NoWake;
  if (!uncore_.read32(reg, &posting)) [[unlikely]] return MemStatus::NoWake;
  return MemStatus::Ok;
}

MemStatus IntelMemFences::pin(Owner owner, const FenceRegion& region, IRevoke* revoke, uint32_t* index) {
  if (count_ == 0) [[unlikely]] return MemStatus::Unsupported;
  if (owner == 0) [[unlikely]] return MemStatus::BadArgument;
  uint64_t value = 0;
  const MemStatus encoded = fence_encode(uncore_.device(), region, &value);
  if (encoded != MemStatus::Ok) [[unlikely]] return encoded;
  kernel::ScopedMutex lock(mutex_);
  int32_t chosen = -1, free_slot = -1, victim = -1;
  for (uint32_t i = 0; i < count_; ++i) {
    const Slot& s = slots_[i];
    if (s.owner == owner) chosen = static_cast<int32_t>(i);
    else if (s.owner == 0 && free_slot < 0) free_slot = static_cast<int32_t>(i);
    else if (s.owner != 0 && s.pins == 0 && (victim < 0 || s.used < slots_[victim].used)) victim = static_cast<int32_t>(i);
  }
  if (chosen < 0) chosen = free_slot;
  if (chosen < 0) {
    if (victim < 0) [[unlikely]] return MemStatus::Busy;
    Slot& old = slots_[victim];
    if (old.revoke) old.revoke->fence_revoked(old.owner, static_cast<uint32_t>(victim));
    const MemStatus cleared = write_register(static_cast<uint32_t>(victim), 0);
    if (cleared != MemStatus::Ok) [[unlikely]] return cleared;
    old = Slot{};
    chosen = victim;
  }
  Slot& s = slots_[chosen];
  if (s.owner != owner || s.value != value) {
    const MemStatus written = write_register(static_cast<uint32_t>(chosen), value);
    if (written != MemStatus::Ok) [[unlikely]] return written;
  }
  s.owner = owner;
  s.region = region;
  s.value = value;
  s.revoke = revoke;
  s.used = ++clock_;
  ++s.pins;
  *index = static_cast<uint32_t>(chosen);
  return MemStatus::Ok;
}

void IntelMemFences::unpin(Owner owner) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    Slot& s = slots_[i];
    if (s.owner == owner && s.pins > 0) --s.pins;
  }
}

MemStatus IntelMemFences::release(Owner owner) {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    Slot& s = slots_[i];
    if (s.owner != owner || owner == 0) continue;
    if (s.pins != 0) [[unlikely]] return MemStatus::Busy;
    const MemStatus st = write_register(i, 0);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    s = Slot{};
  }
  return MemStatus::Ok;
}

MemStatus IntelMemFences::restore() {
  kernel::ScopedMutex lock(mutex_);
  for (uint32_t i = 0; i < count_; ++i) {
    const MemStatus st = write_register(i, slots_[i].value);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  return MemStatus::Ok;
}

bool IntelMemFences::assigned(uint32_t index, Owner* owner, FenceRegion* region, uint32_t* pins) const {
  kernel::ScopedMutex lock(mutex_);
  if (index >= count_ || slots_[index].owner == 0) return false;
  *owner = slots_[index].owner;
  *region = slots_[index].region;
  *pins = slots_[index].pins;
  return true;
}

MemStatus detect_swizzle(IntelMemUncore& uncore, bool keep_firmware, SwizzleModes* out) {
  *out = SwizzleModes{};
  const IntelMemDevice& d = uncore.device();
  const uint32_t v = d.graphics_version;
  const Platform p = d.platform;
  const SwizzleModes kNone{Swizzle::None, Swizzle::None};
  const SwizzleModes k910{Swizzle::Bit9_10, Swizzle::Bit9};
  const SwizzleModes kUnknown{Swizzle::Unknown, Swizzle::Unknown};
  auto read = [&](uint32_t offset, uint32_t* value) -> MemStatus {
    if (!uncore.read32(offset, value)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  };
  if (v < 300 || v >= 800 || p == Platform::Valleyview) return MemStatus::Ok;
  if (p == Platform::Ironlake) {
    *out = k910;
    return MemStatus::Ok;
  }
  if (v >= 600) {   // Sandy Bridge, Ivy Bridge, Haswell
    uint32_t arb = 0;
    MemStatus st = read(kDispArbCtl, &arb);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (arb == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    if (keep_firmware) {
      *out = (arb & kDispArbSwizzle) ? k910 : kNone;
      return MemStatus::Ok;
    }
    uint32_t c0 = 0, c1 = 0;
    st = read(kMadDimmC0, &c0);
    if (st == MemStatus::Ok) st = read(kMadDimmC1, &c1);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (c0 == 0xFFFFFFFFu && c1 == 0xFFFFFFFFu) [[unlikely]] return MemStatus::Dead;
    const bool swizzle = (c0 & kMadDimmSizes) == (c1 & kMadDimmSizes);
    *out = swizzle ? k910 : kNone;
    const uint32_t wanted = swizzle ? (arb | kDispArbSwizzle) : (arb & ~kDispArbSwizzle);
    if (wanted != arb && !uncore.write32(kDispArbCtl, wanted)) [[unlikely]] return MemStatus::NoWake;
    return MemStatus::Ok;
  }
  const bool desktop_drb = p == Platform::G33 || p == Platform::I965G || (p == Platform::G4x && !d.mobile);
  if (desktop_drb) {
    uint32_t c0 = 0, c1 = 0;
    MemStatus st = read(kC0Drb3 - 2, &c0);   // the 16-bit registers are the upper halves of these dwords
    if (st == MemStatus::Ok) st = read(kC1Drb3 - 2, &c1);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    *out = (c0 >> 16) == (c1 >> 16) ? k910 : kUnknown;
    return MemStatus::Ok;
  }
  uint32_t dcc = 0;
  MemStatus st = read(kDcc, &dcc);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (dcc == 0xFFFFFFFFu) {   // the MCHBAR mirror is not readable
    *out = kUnknown;
    return MemStatus::Ok;
  }
  switch (dcc & 3u) {
    case 0: case 1: *out = kNone; break;
    case 2:
      if (dcc & (1u << 10)) *out = k910;
      else if ((dcc & (1u << 9)) == 0) *out = {Swizzle::Bit9_10_11, Swizzle::Bit9_11};
      else *out = {Swizzle::Bit9_10_17, Swizzle::Bit9_17};
      break;
    default: *out = kUnknown; break;
  }
  if (v >= 400) {
    uint32_t dcc2 = 0;
    st = read(kDcc2, &dcc2);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if ((dcc2 & (1u << 20)) == 0) *out = kUnknown;
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_mem
