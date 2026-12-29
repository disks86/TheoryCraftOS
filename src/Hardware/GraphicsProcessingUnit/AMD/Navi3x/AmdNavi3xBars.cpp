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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xBars.hpp"

namespace hardware::amd_navi3x {

namespace {

constexpr uint16_t kCommand = 0x04;
constexpr uint16_t kBar0 = 0x10;
constexpr uint32_t kMemoryDecode = 1u << 1;
constexpr uint32_t kCommandHalf = 0xFFFFu;   // the status half is write-one-to-clear: written back as zero

}  // namespace

const char* bar_error_name(BarError error) {
  switch (error) {
    case BarError::kNone: return "ok";
    case BarError::kGone: return "gone";
    case BarError::kIo: return "I/O BAR";
    case BarError::kUnimplemented: return "unimplemented";
    case BarError::kBadIndex: return "bad index";
    case BarError::kTooSmall: return "too small";
  }
  return "unknown";
}

BarError probe_memory_bar(const IPciBus& bus, PciAddress address, uint8_t bar, BarInfo* out) {
  if (!out || bar > 5) [[unlikely]] return BarError::kBadIndex;
  *out = BarInfo{};
  const uint16_t offset = static_cast<uint16_t>(kBar0 + 4u * bar);
  const uint32_t low = bus.read32(address, offset);
  const uint32_t command = bus.read32(address, kCommand);
  if (low == 0xFFFFFFFFu || command == 0xFFFFFFFFu) [[unlikely]] return BarError::kGone;
  if (low & 1u) [[unlikely]] return BarError::kIo;
  const bool wide = ((low >> 1) & 3u) == 2u;
  if (wide && bar == 5) [[unlikely]] return BarError::kBadIndex;
  const uint32_t high = wide ? bus.read32(address, static_cast<uint16_t>(offset + 4)) : 0;

  // Decoding off around the probe so the all-ones address never claims a cycle.
  const uint32_t saved_command = command & kCommandHalf;
  if (saved_command & kMemoryDecode) bus.write32(address, kCommand, saved_command & ~kMemoryDecode);
  bus.write32(address, offset, 0xFFFFFFFFu);
  const uint32_t mask_low = bus.read32(address, offset);
  bus.write32(address, offset, low);
  uint32_t mask_high = 0xFFFFFFFFu;
  if (wide) {
    bus.write32(address, static_cast<uint16_t>(offset + 4), 0xFFFFFFFFu);
    mask_high = bus.read32(address, static_cast<uint16_t>(offset + 4));
    bus.write32(address, static_cast<uint16_t>(offset + 4), high);
  }
  if (saved_command & kMemoryDecode) bus.write32(address, kCommand, saved_command);

  const uint64_t mask = (uint64_t{mask_high} << 32) | (mask_low & ~0xFull);
  if ((mask & 0xFFFFFFFFull) == 0 && (!wide || mask_high == 0)) [[unlikely]] return BarError::kUnimplemented;
  out->bytes = ~mask + 1;
  out->base = (uint64_t{high} << 32) | (low & ~0xFull);
  out->wide = wide;
  out->prefetchable = (low & 0x8u) != 0;
  return BarError::kNone;
}

BarError probe_gpu_bars(const IPciBus& bus, PciAddress address, GpuBars* out) {
  if (!out) [[unlikely]] return BarError::kBadIndex;
  *out = GpuBars{};
  BarError e = probe_memory_bar(bus, address, kRegisterBar, &out->registers);
  if (e != BarError::kNone) [[unlikely]] return e;
  if (out->registers.bytes < kRegisterBarMinBytes) [[unlikely]] return BarError::kTooSmall;
  e = probe_memory_bar(bus, address, kDoorbellBar, &out->doorbells);
  if (e != BarError::kNone) [[unlikely]] return e;
  if (out->doorbells.bytes < kDoorbellBarMinBytes) [[unlikely]] return BarError::kTooSmall;
  return probe_memory_bar(bus, address, kApertureBar, &out->aperture);
}

bool vram_window(bool apu, bool passthrough, const BarInfo& aperture, const VramLocation& location, uint64_t vram_bytes,
                 VramWindow* out) {
  if (!out || vram_bytes == 0) [[unlikely]] return false;
  *out = VramWindow{};
  if (apu && !passthrough) {
    if (location.fb_offset == 0) [[unlikely]] return false;
    out->physical = location.fb_offset;
    out->visible_bytes = vram_bytes;
    out->carve_out = true;
    return true;
  }
  if (aperture.bytes == 0) [[unlikely]] return false;
  out->physical = aperture.base;
  out->visible_bytes = aperture.bytes < vram_bytes ? aperture.bytes : vram_bytes;
  return true;
}

ResizeOutcome grow_aperture(amd_core::AmdCorePciFunction& function, const IPciBus& bus, bool apu, bool virtual_function, bool enabled,
                            uint64_t vram_bytes, BarInfo* aperture) {
  ResizeOutcome outcome;
  if (!aperture) [[unlikely]] {
    outcome.status = amd_core::PciStatus::kNotAllowed;
    return outcome;
  }
  // APUs: VRAM is the carve-out, BAR 0 is not grown (section 4).
  if (apu) {
    outcome.status = amd_core::PciStatus::kNotAllowed;
    return outcome;
  }
  amd_core::BarResizeRequest request;
  request.vram_bytes = vram_bytes;
  request.virtual_function = virtual_function;
  request.enabled = enabled;
  const amd_core::BarResizeResult result = function.resize_frame_buffer_bar(request);
  outcome.status = result.status;
  outcome.resized = result.status == amd_core::PciStatus::kOk && result.new_bytes != result.old_bytes;
  if (outcome.resized) {
    BarInfo probed;
    if (probe_memory_bar(bus, function.address(), kApertureBar, &probed) == BarError::kNone) *aperture = probed;
  }
  return outcome;
}

}  // namespace hardware::amd_navi3x
