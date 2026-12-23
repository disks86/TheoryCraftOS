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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaOverlay.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

namespace hardware::vmw_svga {

const char* overlay_status_name(OverlayStatus status) {
  switch (status) {
    case OverlayStatus::Ok: return "ok";
    case OverlayStatus::NotSupported: return "overlay not supported";
    case OverlayStatus::BadStream: return "no such stream";
    case OverlayStatus::BadFormat: return "format not supported";
    case OverlayStatus::BadSize: return "bad size";
    case OverlayStatus::BadBuffer: return "planes outside the buffer";
    case OverlayStatus::SubmitFailed: return "escape not submitted";
  }
  return "?";
}

OverlayStatus overlay_planes(uint32_t format, uint32_t width, uint32_t height, OverlayPlanes* out) {
  *out = OverlayPlanes{};
  // Limits that keep every product below inside 32 bits: 2 * w * h, with w and h rounded up, must fit.
  if (width == 0 || height == 0 || width > 0x8000 || height > 0x8000) [[unlikely]] return OverlayStatus::BadSize;
  const uint32_t w = (width + 1) & ~1u;
  OverlayPlanes p;
  p.width = w;
  switch (format) {
    case reg::kOverlayFormatYv12: {
      const uint32_t h = (height + 1) & ~1u;
      p.height = h;
      p.planes = 3;
      p.pitches[0] = w;
      p.pitches[1] = p.pitches[2] = w / 2;
      const uint32_t luma = w * h, chroma = (w / 2) * (h / 2);
      p.offsets[0] = 0;
      p.offsets[1] = luma;
      p.offsets[2] = luma + chroma;
      p.size = luma + 2 * chroma;
      break;
    }
    case reg::kOverlayFormatYuy2:
    case reg::kOverlayFormatUyvy:
      p.height = height;
      p.planes = 1;
      p.pitches[0] = 2 * w;
      p.size = 2 * w * height;
      break;
    default: return OverlayStatus::BadFormat;
  }
  *out = p;
  return OverlayStatus::Ok;
}

VmwSvgaOverlay::VmwSvgaOverlay(IVmwSvgaCommandSink& sink, const VmwSvgaDeviceInfo& info, uint32_t fifo_capabilities)
    : sink_(sink),
      supported_(info.personality == Personality::Svga2 && (fifo_capabilities & reg::kFifoCapVideo) != 0 &&
                 (fifo_capabilities & reg::kFifoCapEscape) != 0),
      all_registers_(info.backend != DisplayBackend::LegacyUnit),
      vram_bytes_(info.vram_bytes) {}

OverlayStatus VmwSvgaOverlay::check_locked(const OverlayStream& s, OverlayPlanes* planes) const {
  const OverlayStatus layout = overlay_planes(s.format, s.width, s.height, planes);
  if (layout != OverlayStatus::Ok) [[unlikely]] return layout;
  // The source rectangle lies inside the picture, and neither rectangle is empty.
  if (s.src_width == 0 || s.src_height == 0 || s.dst_width == 0 || s.dst_height == 0) [[unlikely]] return OverlayStatus::BadSize;
  if (s.src_x > s.width || s.src_width > s.width - s.src_x || s.src_y > s.height || s.src_height > s.height - s.src_y) [[unlikely]]
    return OverlayStatus::BadSize;
  // The planes inside the buffer they are read from.
  const uint64_t end = uint64_t{s.data_offset} + planes->size;
  if (s.data_gmr == reg::kGmrFramebuffer) {
    if (end > vram_bytes_) [[unlikely]] return OverlayStatus::BadBuffer;
  } else {
    if (!all_registers_ || end > s.gmr_bytes) [[unlikely]] return OverlayStatus::BadBuffer;
  }
  return OverlayStatus::Ok;
}

bool VmwSvgaOverlay::send_locked(uint32_t stream, ArrayView<const uint32_t> items) {
  // ESCAPE {nsid, size} + SET_REGS {cmdType, streamId} + items, then ESCAPE {nsid, 8} + FLUSH {cmdType, streamId}.
  constexpr uint32_t kMaxItems = reg::kVideoNumRegs * 2;
  uint32_t set_regs[4 + kMaxItems] = {};
  if (items.size() > kMaxItems || (items.size() & 1) != 0) [[unlikely]] return false;
  set_regs[0] = reg::kEscapeNsidVmware;
  set_regs[1] = static_cast<uint32_t>(8 + items.size() * 4);
  set_regs[2] = reg::kEscapeVmwareVideoSetRegs;
  set_regs[3] = stream;
  for (size_t i = 0; i < items.size(); ++i) set_regs[4 + i] = items[i];
  const uint32_t flush[4] = {reg::kEscapeNsidVmware, 8, reg::kEscapeVmwareVideoFlush, stream};
  uint8_t bytes[(5 + kMaxItems) * 4 + 5 * 4];
  VmwSvgaCommandWriter writer{ByteView(bytes, sizeof(bytes))};
  (void)writer.command_2d(cmd::kEscape, ArrayView<const uint32_t>(set_regs, 4 + items.size()));
  (void)writer.command_2d(cmd::kEscape, ArrayView<const uint32_t>(flush, 4));
  if (!writer.ok()) [[unlikely]] return false;
  return sink_.submit_commands(writer.written());
}

OverlayStatus VmwSvgaOverlay::show(uint32_t stream, const OverlayStream& s) {
  kernel::ScopedMutex guard(mutex_);
  if (!supported_ || !accepting_) [[unlikely]] return OverlayStatus::NotSupported;
  if (stream >= kOverlayStreams) [[unlikely]] return OverlayStatus::BadStream;
  OverlayPlanes planes;
  const OverlayStatus checked = check_locked(s, &planes);
  if (checked != OverlayStatus::Ok) [[unlikely]] return checked;
  uint32_t items[reg::kVideoNumRegs * 2];
  uint32_t n = 0;
  const auto item = [&](uint32_t id, uint32_t value) {
    items[n++] = id;
    items[n++] = value;
  };
  item(reg::kVideoEnabled, 1);
  item(reg::kVideoFlags, s.color_key ? reg::kVideoFlagColorkey : 0);
  item(reg::kVideoDataOffset, s.data_offset);
  item(reg::kVideoFormat, s.format);
  item(reg::kVideoColorkey, s.color_key_value & reg::kVideoColorkeyMask);
  item(reg::kVideoSize, planes.size);
  item(reg::kVideoWidth, s.width);
  item(reg::kVideoHeight, s.height);
  item(reg::kVideoSrcX, s.src_x);
  item(reg::kVideoSrcY, s.src_y);
  item(reg::kVideoSrcWidth, s.src_width);
  item(reg::kVideoSrcHeight, s.src_height);
  item(reg::kVideoDstX, static_cast<uint32_t>(s.dst_x));
  item(reg::kVideoDstY, static_cast<uint32_t>(s.dst_y));
  item(reg::kVideoDstWidth, s.dst_width);
  item(reg::kVideoDstHeight, s.dst_height);
  item(reg::kVideoPitch1, planes.pitches[0]);
  item(reg::kVideoPitch2, planes.pitches[1]);
  item(reg::kVideoPitch3, planes.pitches[2]);
  if (all_registers_) {
    item(reg::kVideoDataGmrid, s.data_gmr);
    item(reg::kVideoDstScreenId, s.dst_screen);
  }
  if (!send_locked(stream, ArrayView<const uint32_t>(items, n))) [[unlikely]] return OverlayStatus::SubmitFailed;
  shown_ |= 1u << stream;
  return OverlayStatus::Ok;
}

OverlayStatus VmwSvgaOverlay::stop(uint32_t stream) {
  kernel::ScopedMutex guard(mutex_);
  if (!supported_) [[unlikely]] return OverlayStatus::NotSupported;
  if (stream >= kOverlayStreams) [[unlikely]] return OverlayStatus::BadStream;
  if ((shown_ & (1u << stream)) == 0) return OverlayStatus::Ok;
  const uint32_t items[2] = {reg::kVideoEnabled, 0};
  if (!send_locked(stream, ArrayView<const uint32_t>(items, 2))) [[unlikely]] return OverlayStatus::SubmitFailed;
  shown_ &= ~(1u << stream);
  return OverlayStatus::Ok;
}

bool VmwSvgaOverlay::stop_all() {
  kernel::ScopedMutex guard(mutex_);
  accepting_ = false;
  bool clean = true;
  const uint32_t items[2] = {reg::kVideoEnabled, 0};
  for (uint32_t left = shown_; left != 0; left &= left - 1) {
    const uint32_t stream = static_cast<uint32_t>(__builtin_ctz(left));
    clean &= send_locked(stream, ArrayView<const uint32_t>(items, 2));
  }
  shown_ = 0;   // (the device forgets its streams when it is disabled, sent or not)
  return clean;
}

void VmwSvgaOverlay::start() {
  kernel::ScopedMutex guard(mutex_);
  accepting_ = true;
}

bool VmwSvgaOverlay::shown(uint32_t stream) const {
  kernel::ScopedMutex guard(mutex_);
  return stream < kOverlayStreams && (shown_ & (1u << stream)) != 0;
}

uint32_t VmwSvgaOverlay::shown_count() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(__builtin_popcount(shown_));
}

}  // namespace hardware::vmw_svga
