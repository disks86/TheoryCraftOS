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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPciBars.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint16_t kCommand = 0x04;
constexpr uint16_t kBar0 = 0x10;
constexpr uint32_t kMemoryDecode = 0x2;
constexpr uint32_t kBarIo = 0x1, kBarTypeMask = 0x6, kBarType64 = 0x4, kBarPrefetch = 0x8;
constexpr uint32_t kBarFlagBits = 0xF;
constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

}  // namespace

const char* bar_status_name(BarStatus status) {
  switch (status) {
    case BarStatus::kOk: return "ok";
    case BarStatus::kBadIndex: return "bad BAR index";
    case BarStatus::kNotMemory: return "not a memory BAR";
    case BarStatus::kNotAssigned: return "BAR not assigned";
    case BarStatus::kGone: return "device gone";
    case BarStatus::kBadSize: return "bad BAR size";
  }
  return "?";
}

BarStatus probe_memory_bar(const IPciBus& bus, PciAddress function, uint8_t index, PciBar* out) {
  *out = PciBar();
  if (index > 5) [[unlikely]] return BarStatus::kBadIndex;
  const uint16_t at = static_cast<uint16_t>(kBar0 + 4u * index);
  const uint32_t low = bus.read32(function, at);
  if (low == kAllOnes) [[unlikely]] return BarStatus::kGone;
  if ((low & kBarIo) != 0) [[unlikely]] return BarStatus::kNotMemory;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  if (wide && index == 5) [[unlikely]] return BarStatus::kBadIndex;
  const uint32_t high = wide ? bus.read32(function, static_cast<uint16_t>(at + 4)) : 0;
  const uint64_t base = (uint64_t{high} << 32) | (low & ~kBarFlagBits);
  if (base == 0) [[unlikely]] return BarStatus::kNotAssigned;

  // 6.2.5.1: decoding off while the BAR holds the all-ones pattern, so no access lands at the probe address.
  const uint32_t command = bus.read32(function, kCommand);
  if (command == kAllOnes) [[unlikely]] return BarStatus::kGone;
  if ((command & kMemoryDecode) != 0) bus.write32(function, kCommand, command & 0xFFFFu & ~kMemoryDecode);
  bus.write32(function, at, kAllOnes);
  const uint32_t mask_low = bus.read32(function, at);
  uint32_t mask_high = kAllOnes;
  if (wide) {
    bus.write32(function, static_cast<uint16_t>(at + 4), kAllOnes);
    mask_high = bus.read32(function, static_cast<uint16_t>(at + 4));
    bus.write32(function, static_cast<uint16_t>(at + 4), high);
  }
  bus.write32(function, at, low);
  // The status half of the command dword is write-one-to-clear: only the command half is written back.
  if ((command & kMemoryDecode) != 0) bus.write32(function, kCommand, command & 0xFFFFu);

  if (mask_low == kAllOnes && (!wide || mask_high == kAllOnes)) [[unlikely]] return BarStatus::kGone;   // it fell off the bus meanwhile
  const uint64_t mask = (wide ? uint64_t{mask_high} << 32 : 0xFFFFFFFF00000000ull) | (mask_low & ~kBarFlagBits);
  const uint64_t size = ~mask + 1;   // the lowest writable address bit
  // A size mask is all-ones above the size bit and zero below it: anything else is not a BAR the probe can size.
  if ((mask & ~kBarFlagBits) == 0 || size == 0 || (size & (size - 1)) != 0 || size < 16) [[unlikely]] return BarStatus::kBadSize;
  out->base = base;
  out->bytes = size;
  out->wide = wide;
  out->prefetchable = (low & kBarPrefetch) != 0;
  return BarStatus::kOk;
}

BarStatus frame_buffer_bar(const IPciBus& bus, amd_core::AmdCorePciFunction& function, PciBar* out) {
  *out = PciBar();
  const Optional<uint64_t> resized = function.rebar_size();
  if (!resized.has_value()) return probe_memory_bar(bus, function.address(), kFrameBufferBar, out);
  const uint32_t low = bus.read32(function.address(), kBar0);
  if (low == kAllOnes) [[unlikely]] return BarStatus::kGone;
  if ((low & kBarIo) != 0) [[unlikely]] return BarStatus::kNotMemory;
  const bool wide = (low & kBarTypeMask) == kBarType64;
  const uint32_t high = wide ? bus.read32(function.address(), kBar0 + 4) : 0;
  const uint64_t base = (uint64_t{high} << 32) | (low & ~kBarFlagBits);
  if (base == 0) [[unlikely]] return BarStatus::kNotAssigned;
  out->base = base;
  out->bytes = resized.value();
  out->wide = wide;
  out->prefetchable = (low & kBarPrefetch) != 0;
  return BarStatus::kOk;
}

}  // namespace hardware::amd_navi2x
