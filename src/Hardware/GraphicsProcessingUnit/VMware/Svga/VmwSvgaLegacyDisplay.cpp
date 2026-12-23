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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaLegacyDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

namespace {
constexpr uint32_t kDepth32 = 24;   // SVGA_REG_DEPTH for 32 bits per pixel (12.2 step 2.4)
constexpr uint32_t kBpp = 32;
constexpr uint32_t kMaskR = 0x00FF0000u, kMaskG = 0x0000FF00u, kMaskB = 0x000000FFu;
static_assert(layout::SVGAFifoCmdUpdate::kBytes == 16);
}  // namespace

const char* legacy_status_name(LegacyStatus status) {
  switch (status) {
    case LegacyStatus::Ok: return "ok";
    case LegacyStatus::BadLayout: return "display layout outside the framebuffer";
    case LegacyStatus::DepthRefused: return "device refused 32 bits per pixel";
    case LegacyStatus::BadFormat: return "unsupported colour masks";
    case LegacyStatus::OutsideVram: return "framebuffer outside VRAM";
    case LegacyStatus::NoCommandPath: return "no command path for updates";
    case LegacyStatus::SinkFailed: return "command could not be written";
  }
  return "?";
}

LegacyStatus VmwSvgaLegacyDisplay::set_mode(uint32_t fb_width, uint32_t fb_height, uint32_t pitch, ArrayView<const VmwSvgaScreen> displays,
                                            LegacyFramebuffer* out) {
  if (out == nullptr || fb_width == 0 || fb_height == 0 || pitch / kDisplayBytesPerPixel < fb_width) [[unlikely]] return LegacyStatus::BadLayout;
  if (displays.size() > display_unit_count(info_)) [[unlikely]] return LegacyStatus::BadLayout;
  uint32_t active = 0;
  for (const VmwSvgaScreen& d : displays) {
    if (!d.active) continue;
    ++active;
    if (d.x < 0 || d.y < 0 || d.width == 0 || d.height == 0) [[unlikely]] return LegacyStatus::BadLayout;
    if (uint64_t(uint32_t(d.x)) + d.width > fb_width || uint64_t(uint32_t(d.y)) + d.height > fb_height) [[unlikely]] return LegacyStatus::BadLayout;
  }
  // Linux's check: pitch * height < VRAM (before the device says where the framebuffer goes).
  if (uint64_t{pitch} * fb_height >= info_.vram_bytes) [[unlikely]] return LegacyStatus::OutsideVram;
  const bool topology = info_.has(reg::kCapDisplayTopology);

  kernel::ScopedMutex guard(mutex_);
  uint32_t width = fb_width, height = fb_height;
  if (!topology) {
    bounding_box(displays, &width, &height);
    if (active == 0) {   // 12.2 step 3: nothing is written at all
      *out = current_;
      out->written = false;
      return LegacyStatus::Ok;
    }
  }
  // Step 2.1: the pitch.
  pitch_lock_used_ = 0;
  if (info_.has(reg::kCapPitchlock)) {
    registers_.write(reg::kRegPitchlock, pitch);
    pitch_lock_used_ = 1;
  } else if (fifo_ != nullptr && fifo_->store_pitchlock(pitch)) {
    pitch_lock_used_ = 2;
  }
  // Steps 2.2 and 2.3.
  registers_.write(reg::kRegWidth, width);
  registers_.write(reg::kRegHeight, height);
  if (info_.has(reg::kCap8bitEmulation)) registers_.write(reg::kRegBitsPerPixel, kBpp);
  // Step 3 with topology.
  if (topology) {
    VmwSvgaRegisterFile::Locked locked(registers_);
    locked.write(reg::kRegNumGuestDisplays, active == 0 ? 1 : active);
    for (uint64_t i = 0; i < displays.size(); ++i) {
      const VmwSvgaScreen& d = displays[i];
      if (!d.active) continue;
      locked.write(reg::kRegDisplayId, static_cast<uint32_t>(i));
      locked.write(reg::kRegDisplayIsPrimary, i == 0 ? 1 : 0);
      locked.write(reg::kRegDisplayPositionX, static_cast<uint32_t>(d.x));
      locked.write(reg::kRegDisplayPositionY, static_cast<uint32_t>(d.y));
      locked.write(reg::kRegDisplayWidth, d.width);
      locked.write(reg::kRegDisplayHeight, d.height);
    }
  }
  // Step 2.4 and step 4.
  if (registers_.read(reg::kRegDepth) != kDepth32 || registers_.read(reg::kRegBitsPerPixel) != kBpp) [[unlikely]] return LegacyStatus::DepthRefused;
  const uint32_t red = registers_.read(reg::kRegRedMask), green = registers_.read(reg::kRegGreenMask), blue = registers_.read(reg::kRegBlueMask);
  bool bgr;
  if (red == kMaskR && green == kMaskG && blue == kMaskB) bgr = true;
  else if (red == kMaskB && green == kMaskG && blue == kMaskR) bgr = false;
  else [[unlikely]] return LegacyStatus::BadFormat;
  const uint32_t offset = registers_.read(reg::kRegFbOffset);
  const uint32_t device_pitch = registers_.read(reg::kRegBytesPerLine);
  const uint32_t used_pitch = pitch_lock_used_ != 0 ? pitch : device_pitch;
  if (used_pitch / kDisplayBytesPerPixel < width) [[unlikely]] return LegacyStatus::BadLayout;
  const uint64_t bytes = uint64_t{used_pitch} * height;
  if (offset > info_.vram_bytes || bytes > info_.vram_bytes - offset) [[unlikely]] return LegacyStatus::OutsideVram;
  current_.offset = offset;
  current_.pitch = used_pitch;
  current_.width = width;
  current_.height = height;
  current_.bgr = bgr;
  current_.written = true;
  *out = current_;
  return LegacyStatus::Ok;
}

LegacyStatus VmwSvgaLegacyDisplay::update(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  kernel::ScopedMutex guard(mutex_);
  if (traces_) return LegacyStatus::Ok;   // the device follows the writes itself (12.2 step 4)
  if (sink_ == nullptr) [[unlikely]] return LegacyStatus::NoCommandPath;
  if (x >= current_.width || y >= current_.height || width == 0 || height == 0) return LegacyStatus::Ok;   // nothing on screen changed
  const uint32_t w = width < current_.width - x ? width : current_.width - x;
  const uint32_t h = height < current_.height - y ? height : current_.height - y;
  uint8_t buffer[4 + layout::SVGAFifoCmdUpdate::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  const uint32_t body[] = {x, y, w, h};
  if (!writer.command_2d(cmd::kUpdate, ArrayView<const uint32_t>(body, 4))) [[unlikely]] return LegacyStatus::SinkFailed;
  if (!sink_->submit_commands(writer.written())) [[unlikely]] return LegacyStatus::SinkFailed;
  return LegacyStatus::Ok;
}

}  // namespace hardware::vmw_svga
