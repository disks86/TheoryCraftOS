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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Vgpu.hpp"

namespace hardware::intel_gen8 {

namespace {

constexpr uint64_t kPageMask = 0xfffu;

// [base, base + size) inside [low, high), without overflow.
bool range_inside(uint64_t base, uint64_t size, uint64_t low, uint64_t high) {
  return base >= low && base <= high && size <= high - base;
}

}  // namespace

MemStatus gen8_detect_vgpu(driver::IRegisterSpace& registers, bool* present, Gen8VgpuInfo* out) {
  if (present == nullptr || out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if (registers.length() < uint64_t{kPvinfoBase} + kPvinfoBytes) [[unlikely]] return MemStatus::BadArgument;
  *present = false;
  const uint64_t magic = registers.read64_split(kPvinfoBase + kPvinfoMagicOffset);
  if (magic == ~uint64_t{0}) [[unlikely]] return MemStatus::Dead;
  if (magic != kPvinfoMagic) return MemStatus::Ok;   // bare metal: the page is ordinary (unused) register space

  Gen8VgpuInfo info;
  const uint32_t version = registers.read32(kPvinfoBase + kPvinfoVersionMajor);
  info.version_major = static_cast<uint16_t>(version & 0xffffu);
  info.version_minor = static_cast<uint16_t>(version >> 16);
  info.vgpu_id = registers.read32(kPvinfoBase + kPvinfoVgpuId);
  info.capabilities = registers.read32(kPvinfoBase + kPvinfoCapabilities);
  info.huge_gtt = (info.capabilities & kVgpuCapHugeGtt) != 0;
  info.mappable_base = registers.read32(kPvinfoBase + kPvinfoMappableBase);
  info.mappable_size = registers.read32(kPvinfoBase + kPvinfoMappableSize);
  info.unmappable_base = registers.read32(kPvinfoBase + kPvinfoUnmappableBase);
  info.unmappable_size = registers.read32(kPvinfoBase + kPvinfoUnmappableSize);
  info.fence_count = registers.read32(kPvinfoBase + kPvinfoFenceCount);
  *present = true;
  *out = info;
  if (info.version_major < 1) [[unlikely]] return MemStatus::Unsupported;
  constexpr uint32_t kRequired = kVgpuCapFullPpgtt | kVgpuCapHwspEmulation;
  if ((info.capabilities & kRequired) != kRequired) [[unlikely]] return MemStatus::Unsupported;
  return MemStatus::Ok;
}

MemStatus gen8_vgpu_check_ranges(const Gen8VgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes) {
  if (aperture_bytes > ggtt_bytes) [[unlikely]] return MemStatus::BadArgument;
  if (((info.mappable_base | info.mappable_size | info.unmappable_base | info.unmappable_size) & kPageMask) != 0) [[unlikely]]
    return MemStatus::Invalid;
  if (info.mappable_size == 0) [[unlikely]] return MemStatus::Invalid;
  if (!range_inside(info.mappable_base, info.mappable_size, 0, aperture_bytes)) [[unlikely]] return MemStatus::Invalid;
  if (!range_inside(info.unmappable_base, info.unmappable_size, aperture_bytes, ggtt_bytes)) [[unlikely]] return MemStatus::Invalid;
  return MemStatus::Ok;
}

MemStatus gen8_vgpu_balloons(const Gen8VgpuInfo& info, uint64_t aperture_bytes, uint64_t ggtt_bytes, ArrayView<Gen8GgttRange> out,
                             uint32_t* count) {
  if (count == nullptr || out.size() < 4) [[unlikely]] return MemStatus::BadArgument;
  const MemStatus checked = gen8_vgpu_check_ranges(info, aperture_bytes, ggtt_bytes);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  const uint64_t mappable_end = uint64_t{info.mappable_base} + info.mappable_size;
  const uint64_t unmappable_end = uint64_t{info.unmappable_base} + info.unmappable_size;
  // An empty non-mappable share leaves the whole upper part reserved.
  const uint64_t upper_start = info.unmappable_size != 0 ? info.unmappable_base : ggtt_bytes;
  const uint64_t upper_end = info.unmappable_size != 0 ? unmappable_end : ggtt_bytes;
  const Gen8GgttRange candidates[4] = {
      {0, info.mappable_base},
      {mappable_end, aperture_bytes},
      {aperture_bytes, upper_start},
      {upper_end, ggtt_bytes},
  };
  uint32_t n = 0;
  for (const Gen8GgttRange& range : candidates) {
    if (range.end <= range.start) continue;
    out[n++] = range;
  }
  *count = n;
  return MemStatus::Ok;
}

MemStatus IntelGen8VgpuNotifier::announce_ppgtt(bool create, ArrayView<const uint64_t> roots) {
  const bool four_level = roots.size() == 1;
  if (!four_level && roots.size() != 4) [[unlikely]] return MemStatus::BadArgument;
  for (const uint64_t root : roots) {
    if ((root & kPageMask) != 0) [[unlikely]] return MemStatus::BadArgument;
  }
  const Gen8VgpuMessage message = four_level ? (create ? Gen8VgpuMessage::Ppgtt4LevelCreate : Gen8VgpuMessage::Ppgtt4LevelDestroy)
                                             : (create ? Gen8VgpuMessage::Ppgtt3LevelCreate : Gen8VgpuMessage::Ppgtt3LevelDestroy);
  kernel::ScopedMutex hold(lock_);
  uint32_t slot = 0;
  for (const uint64_t root : roots) {
    registers_.write32(kPvinfoBase + kPvinfoPdp0Low + 8 * slot, static_cast<uint32_t>(root));
    registers_.write32(kPvinfoBase + kPvinfoPdp0Low + 8 * slot + 4, static_cast<uint32_t>(root >> 32));
    ++slot;
  }
  registers_.write32(kPvinfoBase + kPvinfoG2vNotify, static_cast<uint32_t>(message));
  return MemStatus::Ok;
}

void IntelGen8VgpuNotifier::announce_context(bool create, uint64_t descriptor) {
  const Gen8VgpuMessage message = create ? Gen8VgpuMessage::ExeclistContextCreate : Gen8VgpuMessage::ExeclistContextDestroy;
  kernel::ScopedMutex hold(lock_);
  registers_.write32(kPvinfoBase + kPvinfoContextDescriptorLow, static_cast<uint32_t>(descriptor));
  registers_.write32(kPvinfoBase + kPvinfoContextDescriptorHigh, static_cast<uint32_t>(descriptor >> 32));
  registers_.write32(kPvinfoBase + kPvinfoG2vNotify, static_cast<uint32_t>(message));
}

void IntelGen8VgpuNotifier::display_ready() {
  kernel::ScopedMutex hold(lock_);
  registers_.write32(kPvinfoBase + kPvinfoDisplayReady, 1);
}

}  // namespace hardware::intel_gen8
