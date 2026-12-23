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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxOcmem.hpp"

namespace hardware::adreno_a3xx {

namespace {
// 9.5 step 1: "the core clock at its minimum rate". The clock controller rounds a request to a rate it can make; 1 Hz asks for its lowest.
constexpr uint64_t kOcmemMinimumHz = 1;
}  // namespace

OcmemVersion decode_ocmem_version(uint32_t value) {
  OcmemVersion v;
  v.major = value >> 28;
  v.minor = (value >> 16) & 0xfff;
  v.step = value & 0xffff;
  return v;
}

OcmemProfile decode_ocmem_profile(uint32_t value) {
  OcmemProfile p;
  p.ports = value & 0xf;
  p.macros = (value >> 8) & 0x3f;
  p.last_region_half = (value >> 16) & 1;
  p.interleaved = (value >> 17) & 1;
  return p;
}

uint32_t OcmemRegion::psgsc_ctl() const {
  uint32_t value = 0;
  for (uint32_t i = 0; i < macro_count; ++i) value |= (macro_state[i] & 7u) << (4 * i);
  return value;
}

uint64_t OcmemLayout::bytes() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < region_count; ++i) total += regions[i].bytes();
  return total;
}

uint32_t OcmemLayout::region_mode_ctl() const {
  uint32_t value = 0;
  for (uint32_t i = 0; i < region_count; ++i) value |= uint32_t{regions[i].thin} << i;
  return value;
}

bool ocmem_layout(const OcmemProfile& profile, uint32_t region_count, OcmemLayout* out) {
  const uint32_t per_region = profile.ports / 2;
  if (region_count == 0 || region_count > ocmem::kMaxRegions) [[unlikely]] return false;
  if (per_region == 0 || per_region > ocmem::kMaxMacrosPerRegion) [[unlikely]] return false;
  OcmemLayout layout;
  layout.region_count = region_count;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < region_count; ++i) {
    OcmemRegion& region = layout.regions[i];
    const bool half = profile.last_region_half && i + 1 == region_count;
    region.offset = offset;
    region.macro_count = per_region;
    region.macro_bytes = half ? ocmem::kMacroBytes / 2 : ocmem::kMacroBytes;
    region.thin = false;
    for (uint32_t m = 0; m < per_region; ++m) region.macro_state[m] = ocmem::kClockOff;   // every macro starts in CLK_OFF (9.5)
    offset += region.bytes();
  }
  *out = layout;
  return true;
}

bool ocmem_claim(OcmemLayout& layout, uint64_t bytes) {
  if (bytes == 0 || bytes % ocmem::kGranuleBytes != 0 || bytes > layout.bytes()) [[unlikely]] return false;
  for (uint32_t i = 0; i < layout.region_count; ++i) {
    OcmemRegion& region = layout.regions[i];
    bool used = false;
    for (uint32_t m = 0; m < region.macro_count; ++m) {
      const uint64_t start = region.offset + region.macro_bytes * m;
      if (start >= bytes) continue;   // the macro begins past the range
      region.macro_state[m] = ocmem::kCoreOn;
      used = true;
    }
    if (used) region.thin = false;   // wide mode
  }
  return true;
}

void ocmem_release(OcmemLayout& layout) {
  for (uint32_t i = 0; i < layout.region_count; ++i) {
    OcmemRegion& region = layout.regions[i];
    for (uint32_t m = 0; m < region.macro_count; ++m) region.macro_state[m] = ocmem::kClockOff;
    region.thin = false;
  }
}

uint32_t ocmem_region_count(const driver::PlatformDevice& controller) {
  if (controller.is_compatible(ocmem::kMsm8974)) return 3;
  if (controller.is_compatible(ocmem::kMsm8226)) return 1;
  return 0;
}

const char* ocmem_error_name(AdrenoA3xxOcmem::Error error) {
  switch (error) {
    case AdrenoA3xxOcmem::Error::None: return "ok";
    case AdrenoA3xxOcmem::Error::NotOpen: return "unknown OCMEM controller";
    case AdrenoA3xxOcmem::Error::Clock: return "OCMEM clock failed";
    case AdrenoA3xxOcmem::Error::BadProfile: return "bad OCMEM HW_PROFILE";
    case AdrenoA3xxOcmem::Error::BadSize: return "GMEM size not a multiple of 64 KB";
    case AdrenoA3xxOcmem::Error::TooLarge: return "GMEM larger than OCMEM";
    case AdrenoA3xxOcmem::Error::Busy: return "OCMEM already allocated";
  }
  return "?";
}

bool AdrenoA3xxOcmem::clocks_on() {
  if (!resources_) return true;   // left to the firmware
  auto ok = [this](driver::ResourceStatus status) {
    if (status == driver::ResourceStatus::Unsupported) {
      ++assumed_;
      return true;
    }
    if (status != driver::ResourceStatus::Ok) [[unlikely]] {
      clock_status_ = status;
      return false;
    }
    return true;
  };
  if (!ok(resources_->clock_set_rate(controller_, "core", kOcmemMinimumHz))) [[unlikely]] return false;
  if (!ok(resources_->clock_enable(controller_, "core"))) [[unlikely]] return false;
  if (!ok(resources_->clock_enable(controller_, "iface"))) [[unlikely]] {
    (void)resources_->clock_disable(controller_, "core");
    return false;
  }
  return true;
}

void AdrenoA3xxOcmem::clocks_off() {
  if (!resources_) return;
  (void)resources_->clock_disable(controller_, "iface");
  (void)resources_->clock_disable(controller_, "core");
}

void AdrenoA3xxOcmem::write_layout(bool region_mode) {
  // Step 3: REGION_MODE_CTL (no secure monitor owns the OCMEM locking here), then every PSGSC_CTL.
  if (region_mode) ctrl_.write32(ocmem::kRegionModeCtl, layout_.region_mode_ctl());
  for (uint32_t i = 0; i < layout_.region_count; ++i)
    ctrl_.write32(ocmem::kPsgscCtl0 + ocmem::kPsgscCtlStride * i, layout_.regions[i].psgsc_ctl());
}

AdrenoA3xxOcmem::Error AdrenoA3xxOcmem::allocate_gpu(uint64_t bytes) {
  if (allocated_) [[unlikely]] return Error::Busy;
  const uint32_t regions = ocmem_region_count(controller_);
  if (regions == 0) [[unlikely]] return Error::NotOpen;
  if (bytes == 0 || bytes % ocmem::kGranuleBytes != 0) [[unlikely]] return Error::BadSize;
  if (bytes > mem_bytes_) [[unlikely]] return Error::TooLarge;
  // Step 1.
  if (!clocks_on()) [[unlikely]] return Error::Clock;
  // Step 2.
  version_ = decode_ocmem_version(ctrl_.read32(ocmem::kHwVersion));
  profile_ = decode_ocmem_profile(ctrl_.read32(ocmem::kHwProfile));
  OcmemLayout layout;
  if (!ocmem_layout(profile_, regions, &layout)) [[unlikely]] {
    clocks_off();
    return Error::BadProfile;
  }
  if (bytes > layout.bytes()) [[unlikely]] {
    clocks_off();
    return Error::TooLarge;
  }
  // Step 3.
  if (!ocmem_claim(layout, bytes)) [[unlikely]] {
    clocks_off();
    return Error::BadSize;
  }
  layout_ = layout;
  write_layout(true);
  // Step 4: the graphics client's window (no secure-monitor lock call).
  ctrl_.write32(ocmem::kGfxMpuStart, 0);
  ctrl_.write32(ocmem::kGfxMpuEnd, static_cast<uint32_t>(bytes));
  gpu_bytes_ = bytes;
  allocated_ = true;
  return Error::None;
}

void AdrenoA3xxOcmem::free_gpu() {
  if (!allocated_) return;
  ocmem_release(layout_);
  write_layout(true);
  ctrl_.write32(ocmem::kGfxMpuStart, 0);
  ctrl_.write32(ocmem::kGfxMpuEnd, 0);
  clocks_off();
  allocated_ = false;
  gpu_bytes_ = 0;
}

}  // namespace hardware::adreno_a3xx
