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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Display.hpp"

namespace hardware::amd_r300 {

namespace d = display_reg;

const char* flip_status_name(FlipStatus status) {
  switch (status) {
    case FlipStatus::Ok: return "ok";
    case FlipStatus::BadCrtc: return "bad CRTC";
    case FlipStatus::BadSurface: return "bad surface";
    case FlipStatus::Timeout: return "timeout";
  }
  return "?";
}

uint32_t legacy_crtc_pitch(uint32_t pitch_pixels) {
  const uint32_t p = (pitch_pixels + 7) / 8;
  return p | p << 16;
}

namespace {

FlipStatus legacy_flip(AmdR300Access& access, const FlipRequest& request) {
  // The offset lives in bits 29:0 (bits 31 and 30 are the lock and the trigger); the pitch field is 16 bits of 8-pixel units.
  if (request.base > 0x3FFFFFFFull || request.pitch_pixels == 0 || request.pitch_pixels > 0xFFFFu * 8) [[unlikely]] {
    return FlipStatus::BadSurface;
  }
  const uint32_t step = request.crtc * d::kLegacyCrtc2Stride;
  const uint32_t base = static_cast<uint32_t>(request.base);
  access.write(d::kCrtcOffset + step, base | d::kOffsetLock);
  access.write(d::kCrtcPitch + step, legacy_crtc_pitch(request.pitch_pixels));
  const Wait latched = access.poll_register(d::kCrtcOffset + step, d::kGuiTrigOffset, d::kGuiTrigOffset);
  // Released whatever the poll found, so a CRTC that never triggered is not left locked.
  access.write(d::kCrtcOffset + step, base);
  return latched == Wait::Ok ? FlipStatus::Ok : FlipStatus::Timeout;
}

FlipStatus avivo_flip(AmdR300Access& access, const FlipRequest& request) {
  if (request.base > 0xFFFFFFFFull || request.pitch_pixels == 0) [[unlikely]] return FlipStatus::BadSurface;
  const uint32_t step = request.crtc * d::kAvivoCrtc2Stride;
  const uint32_t address = static_cast<uint32_t>(request.base);
  access.set_bits(d::kD1GrphUpdate + step, d::kUpdateLock);
  access.write(d::kD1GrphFlipControl + step, request.immediate ? d::kFlipAtHorizontalRetrace : 0u);
  access.write(d::kD1GrphPitch + step, request.pitch_pixels);
  access.write(d::kD1GrphSecondarySurfaceAddress + step, address);
  access.write(d::kD1GrphPrimarySurfaceAddress + step, address);
  const Wait pending = access.poll_register(d::kD1GrphUpdate + step, d::kSurfaceUpdatePending, d::kSurfaceUpdatePending);
  access.clear_bits(d::kD1GrphUpdate + step, d::kUpdateLock);
  return pending == Wait::Ok ? FlipStatus::Ok : FlipStatus::Timeout;
}

}  // namespace

FlipStatus page_flip(AmdR300Access& access, const FlipRequest& request) {
  if (request.crtc > 1 || request.crtc >= access.chip().crtc_count()) [[unlikely]] return FlipStatus::BadCrtc;
  return access.chip().avivo() ? avivo_flip(access, request) : legacy_flip(access, request);
}

bool flip_pending(AmdR300Access& access, uint32_t crtc) {
  if (crtc > 1) [[unlikely]] return false;
  if (access.chip().avivo()) return (access.read(d::kD1GrphUpdate + crtc * d::kAvivoCrtc2Stride) & d::kSurfaceUpdatePending) != 0;
  return (access.read(d::kCrtcOffset + crtc * d::kLegacyCrtc2Stride) & d::kGuiTrigOffset) != 0;
}

uint32_t bit_depth_control_register(AvivoEncoder encoder) {
  switch (encoder) {
    case AvivoEncoder::Tmdsa: return d::kTmdsaBitDepthControl;
    case AvivoEncoder::Lvtma: return d::kLvtmaBitDepthControl;
    case AvivoEncoder::Dvoa: return d::kDvoaBitDepthControl;
    case AvivoEncoder::Ddia: return d::kDdiaBitDepthControl;
  }
  return 0;
}

uint32_t bit_depth_control_value(uint32_t bits_per_component, bool dither) {
  if (bits_per_component == 6) return dither ? d::kSpatialDitherEnable : d::kTruncateEnable;
  if (bits_per_component == 8) return dither ? (d::kSpatialDitherEnable | d::kSpatialDitherDepth) : (d::kTruncateEnable | d::kTruncateDepth);
  return 0;
}

bool set_output_dither(AmdR300Access& access, AvivoEncoder encoder, uint32_t bits_per_component, bool dither) {
  const uint32_t reg = bit_depth_control_register(encoder);
  if (!access.chip().avivo() || reg == 0) [[unlikely]] return false;
  access.write(reg, bit_depth_control_value(bits_per_component, dither));
  return true;
}

}  // namespace hardware::amd_r300
