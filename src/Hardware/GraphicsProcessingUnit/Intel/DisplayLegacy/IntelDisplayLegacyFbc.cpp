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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyFbc.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t kMiB = 1024ull * 1024;
constexpr uint64_t kG4xCfbWindow = 256 * kMiB;      // G4x and later: the CFB inside the first 256 MiB of stolen memory
constexpr uint64_t kBdwReservedTail = 8 * kMiB;     // Broadwell: not in the last 8 MiB of stolen memory
constexpr uint64_t kGmchPhysicalLimit = 1ull << 32; // before G4x: physical addresses below 4 GiB
constexpr uint32_t kIntervalMax = (1u << 14) - 1;   // FBC_CONTROL 29:16

struct FamilyLimits {
  uint32_t max_width, max_height;   // source area with the panning offsets
  uint32_t limit_height;            // lines the CFB holds
  uint8_t planes;                   // planes FBC can compress (A..)
  uint8_t max_fence;                // largest fence number the control registers hold
};

FamilyLimits limits_of(FbcFamily f) {
  switch (f) {
    case FbcFamily::Gen2:
    case FbcFamily::Gen3: return {2048, 1536, 1536, 1, 15};
    case FbcFamily::I965gm: return {2048, 1536, 1536, 2, 15};
    case FbcFamily::G4x:
    case FbcFamily::Ironlake: return {4096, 2048, 2048, 2, 15};
    case FbcFamily::SandyBridge: return {4096, 2048, 2048, 2, 31};
    case FbcFamily::IvyBridge: return {4096, 4096, 2048, 3, 31};
    case FbcFamily::HaswellBroadwell: return {4096, 4096, 2048, 1, 31};
    case FbcFamily::None: break;
  }
  return {0, 0, 0, 0, 0};
}

bool gmch_family(FbcFamily f) { return f == FbcFamily::Gen2 || f == FbcFamily::Gen3 || f == FbcFamily::I965gm; }

bool sixteen_bit(PixelFormat format) { return format == PixelFormat::Rgb565 || format == PixelFormat::Xrgb1555; }

constexpr uint32_t bit_if(bool condition, uint32_t value) { return value & (0u - static_cast<uint32_t>(condition)); }

uint32_t limit_field(uint8_t limit) { return limit == 4 ? reg::kDpfcCtlLimit4X : (limit == 2 ? reg::kDpfcCtlLimit2X : reg::kDpfcCtlLimit1X); }

}  // namespace

FbcFamily fbc_family(const Chip& chip) {
  if (!capabilities(chip).fbc) return FbcFamily::None;
  switch (chip.platform) {
    case Platform::I85x:
    case Platform::I865G: return FbcFamily::Gen2;
    case Platform::I915GM:
    case Platform::I945GM: return FbcFamily::Gen3;
    case Platform::I965GM: return FbcFamily::I965gm;
    case Platform::GM45: return FbcFamily::G4x;
    case Platform::Ironlake: return FbcFamily::Ironlake;
    case Platform::SandyBridge: return FbcFamily::SandyBridge;
    case Platform::IvyBridge: return FbcFamily::IvyBridge;
    case Platform::Haswell:
    case Platform::Broadwell: return FbcFamily::HaswellBroadwell;
    default: return FbcFamily::None;
  }
}

uint32_t fbc_blockers(const Chip& chip, const FbcPlaneState& s) {
  const FbcFamily f = fbc_family(chip);
  if (f == FbcFamily::None) return kFbcNotSupported;
  const FamilyLimits lim = limits_of(f);
  uint32_t blockers = 0;
  blockers |= bit_if(s.plane >= lim.planes, kFbcWrongPlane);

  // Formats: XRGB8888/XBGR8888 everywhere; the 16-bit ones from Gen3 on, except G4x (which offers only the 1x limit they cannot use).
  const bool format_ok = s.format == PixelFormat::Xrgb8888 || s.format == PixelFormat::Xbgr8888 ||
                         (sixteen_bit(s.format) && f != FbcFamily::Gen2 && f != FbcFamily::G4x &&
                          primary_format_bits(chip.platform, s.format).has_value());
  blockers |= bit_if(!format_ok, kFbcFormat);
  blockers |= bit_if(s.tiling != Tiling::X || s.fence < 0, kFbcTiling);
  blockers |= bit_if(s.fence > static_cast<int>(lim.max_fence), kFbcFence);

  bool stride_ok = s.stride_bytes != 0;
  if (f == FbcFamily::Gen2 || f == FbcFamily::Gen3) stride_ok = s.stride_bytes == 4096 || s.stride_bytes == 8192;
  if (f == FbcFamily::I965gm) stride_ok = s.stride_bytes >= 2048 && s.stride_bytes <= 16384;
  blockers |= bit_if(!stride_ok, kFbcStride);
  blockers |= bit_if(s.rotated && gmch_family(f), kFbcRotation);
  blockers |= bit_if(s.interlaced, kFbcInterlace);
  blockers |= bit_if(s.double_wide, kFbcDoubleWide);

  // In 64 bits: offset plus size can pass 32 bits for hostile input.
  const bool area_ok = s.width != 0 && s.height != 0 && uint64_t{s.x} + s.width <= lim.max_width && uint64_t{s.y} + s.height <= lim.max_height;
  blockers |= bit_if(!area_ok, kFbcSourceSize);
  if (f == FbcFamily::HaswellBroadwell) {
    blockers |= bit_if(uint64_t{s.pixel_rate_khz} * 100u > uint64_t{s.cdclk_khz} * kFbcMaxCdclkPercent, kFbcPixelRate);
  }
  if (gmch_family(f)) blockers |= bit_if(s.refresh_hz == 0 || s.refresh_hz > kIntervalMax, kFbcInterval);
  return blockers;
}

Optional<FbcCfbSize> fbc_cfb_size(const Chip& chip, const FbcPlaneState& s, uint8_t limit) {
  const FbcFamily f = fbc_family(chip);
  if (f == FbcFamily::None) [[unlikely]] return {};
  if (limit != 1 && limit != 2 && limit != 4) [[unlikely]] return {};
  if (f == FbcFamily::G4x && limit != 1) [[unlikely]] return {};
  if (sixteen_bit(s.format) && limit < 2) [[unlikely]] return {};
  const uint32_t cpp = bytes_per_pixel(s.format);
  if (cpp == 0 || s.stride_bytes % cpp != 0) [[unlikely]] return {};
  const uint32_t wide_cpp = cpp < 4 ? 4u : cpp;
  const uint64_t stride = uint64_t{s.stride_bytes / cpp} * wide_cpp;
  if (stride > 0xFFFFFFFFu) [[unlikely]] return {};
  FbcCfbSize out;
  out.stride_bytes = static_cast<uint32_t>(stride);
  const uint32_t limit_height = limits_of(f).limit_height;
  out.lines = s.height < limit_height ? s.height : limit_height;
  out.bytes = uint64_t{out.lines} * stride / limit;
  return out;
}

Optional<uint8_t> fbc_choose_limit(const Chip& chip, const FbcPlaneState& state, uint64_t available) {
  static constexpr uint8_t kLimits[] = {1, 2, 4};
  for (const uint8_t limit : kLimits) {
    const Optional<FbcCfbSize> size = fbc_cfb_size(chip, state, limit);
    if (size.has_value() && size.value().bytes <= available) return limit;
  }
  return {};
}

bool fbc_buffers_valid(const Chip& chip, const FbcBuffers& b) {
  const FbcFamily f = fbc_family(chip);
  if (f == FbcFamily::None) [[unlikely]] return false;
  if (b.cfb_bytes == 0 || b.cfb_offset % kFbcAlignment != 0 || b.stolen_base % kFbcAlignment != 0) [[unlikely]] return false;
  if (b.cfb_offset > b.stolen_size || b.cfb_bytes > b.stolen_size - b.cfb_offset) [[unlikely]] return false;
  const uint64_t cfb_end = b.cfb_offset + b.cfb_bytes;
  if (gmch_family(f)) {
    if (b.llb_offset % kFbcAlignment != 0) [[unlikely]] return false;
    if (b.llb_offset > b.stolen_size || kFbcLlbBytes > b.stolen_size - b.llb_offset) [[unlikely]] return false;
    const uint64_t llb_end = b.llb_offset + kFbcLlbBytes;
    if (b.llb_offset < cfb_end && b.cfb_offset < llb_end) [[unlikely]] return false;   // overlap
    const uint64_t top = cfb_end > llb_end ? cfb_end : llb_end;
    if (b.stolen_base > kGmchPhysicalLimit || top > kGmchPhysicalLimit - b.stolen_base) [[unlikely]] return false;
    return true;
  }
  if (cfb_end > kG4xCfbWindow) [[unlikely]] return false;
  if (chip.platform == Platform::Broadwell) {
    const uint64_t usable = b.stolen_size > kBdwReservedTail ? b.stolen_size - kBdwReservedTail : 0;
    if (cfb_end > usable) [[unlikely]] return false;
  }
  return true;
}

const reg::Reg& IntelDisplayLegacyFbc::control() const {
  if (gmch_family(family_)) return reg::kFbcControl;
  if (family_ == FbcFamily::G4x) return reg::kDpfcControl;
  return reg::kIlkDpfcControl;
}

bool IntelDisplayLegacyFbc::active() const {
  if (family_ == FbcFamily::None) return false;
  return (io_.read(control()) & reg::kFbcCtlEn) != 0;   // bit 31 in all three families
}

bool IntelDisplayLegacyFbc::compressing() const {
  switch (family_) {
    case FbcFamily::None: return false;
    case FbcFamily::Gen2:
    case FbcFamily::Gen3:
    case FbcFamily::I965gm: return (io_.read(reg::kFbcStatus) & reg::kFbcStatCompressed) != 0;
    case FbcFamily::G4x: return reg::kDpfcCompSegMask.take(io_.read(reg::kDpfcStatus)) != 0;
    case FbcFamily::Ironlake:
    case FbcFamily::SandyBridge: return reg::kDpfcCompSegMask.take(io_.read(reg::kIlkDpfcStatus)) != 0;
    case FbcFamily::IvyBridge:
    case FbcFamily::HaswellBroadwell: return reg::kDpfcCompSegMaskIvb.take(io_.read(reg::kIlkDpfcStatus2)) != 0;
  }
  return false;
}

DisplayStatus IntelDisplayLegacyFbc::activate(const FbcPlaneState& s, const FbcBuffers& b) {
  if (family_ == FbcFamily::None) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (fbc_blockers(io_.chip(), s) != 0 || active()) [[unlikely]] return DisplayStatus::WrongState;
  const Optional<FbcCfbSize> size = fbc_cfb_size(io_.chip(), s, b.limit);
  if (!size.has_value() || size.value().bytes > b.cfb_bytes || !fbc_buffers_valid(io_.chip(), b)) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  const uint32_t fence = static_cast<uint32_t>(s.fence);   // fbc_blockers: 0 <= fence <= the family's largest
  plane_ = s.plane;

  if (gmch_family(family_)) {
    const uint32_t units = family_ == FbcFamily::Gen2 ? 32u : 64u;
    const uint32_t stride_field = size.value().stride_bytes / b.limit / units - 1u;
    if (stride_field > reg::kFbcCtlStrideMask.mask() >> reg::kFbcCtlStrideMask.shift) [[unlikely]] return DisplayStatus::InvalidArgument;
    io_.write(reg::kFbcCfbBase, static_cast<uint32_t>(b.stolen_base + b.cfb_offset));   // below 4 GiB: fbc_buffers_valid
    io_.write(reg::kFbcLlBase, static_cast<uint32_t>(b.stolen_base + b.llb_offset));
    for (uint32_t i = 0; i < kFbcTagCount; ++i) io_.write(reg::kFbcTag, 0, 0, i);
    if (family_ == FbcFamily::I965gm) {
      io_.write(reg::kFbcControl2, reg::kFbcCtlFenceDbl | reg::kFbcCtlIdleImm | reg::kFbcCtlCpuFenceEn | reg::kFbcCtlPlaneMask.place(s.plane));
      io_.write(reg::kFbcFenceOff, s.fence_y_offset);
    }
    uint32_t value = reg::kFbcCtlEn | reg::kFbcCtlPeriodic | reg::kFbcCtlIntervalMask.place(s.refresh_hz) |
                     reg::kFbcCtlStrideMask.place(stride_field) | reg::kFbcCtlFencenoMask.place(fence);
    if (io_.platform() == Platform::I945GM) value |= reg::kFbcCtlC3Idle;
    io_.write(reg::kFbcControl, value);
    return DisplayStatus::Ok;
  }

  if (family_ == FbcFamily::G4x) {
    io_.write(reg::kDpfcCbBase, static_cast<uint32_t>(b.cfb_offset));   // within 256 MiB
    io_.write(reg::kDpfcFenceYoff, s.fence_y_offset);
    io_.write(reg::kDpfcControl, reg::kDpfcCtlEn | limit_field(b.limit) | (s.plane != 0 ? reg::kDpfcCtlPlaneMaskG4x : 0u) |
                                     reg::kDpfcCtlSrEn | reg::kDpfcCtlFenceEnG4x | reg::kDpfcCtlFencenoMask.place(fence));
    return DisplayStatus::Ok;
  }

  // Ironlake to Broadwell.
  io_.write(reg::kIlkDpfcCbBase, static_cast<uint32_t>(b.cfb_offset));
  if (family_ != FbcFamily::Ironlake) {
    // The CPU fence in the GT block (Sandy Bridge; the reference driver also programs it on Ivy Bridge, Haswell and Broadwell).
    io_.write(reg::kSnbDpfcCtlSa, reg::kSnbDpfcFenceEn | reg::kSnbDpfcFencenoMask.place(fence));
    io_.write(reg::kSnbDpfcCpuFenceOffset, s.fence_y_offset);
  }
  io_.write(reg::kIlkDpfcFenceYoff, s.fence_y_offset);
  uint32_t value = reg::kDpfcCtlEn | limit_field(b.limit);
  switch (family_) {
    case FbcFamily::Ironlake:
      value |= (s.plane != 0 ? reg::kDpfcCtlPlaneMaskG4x : 0u) | reg::kDpfcCtlFenceEnG4x | reg::kDpfcCtlFencenoMask.place(fence);
      break;
    case FbcFamily::SandyBridge:
      value |= (s.plane != 0 ? reg::kDpfcCtlPlaneMaskG4x : 0u) | reg::kDpfcCtlFenceEnG4x;   // fence number in SNB_DPFC_CTL_SA
      break;
    case FbcFamily::IvyBridge:
      value |= reg::kDpfcCtlPlaneMaskIvb.place(s.plane) | reg::kDpfcCtlFenceEnIvb;
      break;
    default:   // Haswell/Broadwell: plane A only, no plane field
      value |= reg::kDpfcCtlFenceEnIvb;
      break;
  }
  io_.write(reg::kIlkDpfcControl, value);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyFbc::deactivate() {
  if (family_ == FbcFamily::None) [[unlikely]] return DisplayStatus::WrongPlatform;
  const uint32_t value = io_.read(control());
  if ((value & reg::kFbcCtlEn) == 0) return DisplayStatus::Ok;
  io_.write(control(), value & ~reg::kFbcCtlEn);
  if (gmch_family(family_) && !io_.wait(reg::kFbcStatus, reg::kFbcStatCompressing, 0, kFbcDeactivateTimeoutUs, 100)) [[unlikely]] {
    return DisplayStatus::Timeout;
  }
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyFbc::nuke() {
  if (family_ == FbcFamily::None) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!active()) [[unlikely]] return DisplayStatus::WrongState;
  switch (family_) {
    case FbcFamily::Gen2:
    case FbcFamily::Gen3:
      io_.write(reg::kDspaddr, io_.read(reg::kDspaddr, plane_), plane_);
      break;
    case FbcFamily::I965gm:
    case FbcFamily::G4x:
    case FbcFamily::Ironlake:
      io_.write(reg::kDspsurf, io_.read(reg::kDspsurf, plane_), plane_);
      break;
    default:
      io_.write(reg::kMsgFbcRendState, reg::kFbcRendNuke);
      io_.post(reg::kMsgFbcRendState);
      break;
  }
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
