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
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaScreenObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::vmw_svga {

namespace {
static_assert(layout::SVGAScreenObject::kBytes == 44 && layout::SVGAFifoCmdDefineScreen::kBytes == 44);
static_assert(layout::SVGAFifoCmdDefineGMRFB::kBytes == 16 && layout::SVGAFifoCmdBlitGMRFBToScreen::kBytes == 28 &&
              layout::SVGAFifoCmdBlitScreenToGMRFB::kBytes == 28 && layout::SVGA3dCmdBlitSurfaceToScreen::kBytes == 48);
constexpr uint32_t kFlagsAllowed = reg::kScreenFullscreenHint | reg::kScreenDeactivate | reg::kScreenBlanking;

struct Format {
  uint32_t bits, depth;
};
constexpr Format kGmrfbFormats[] = {{32, 24}, {24, 24}, {16, 16}, {16, 15}};

uint32_t u(int32_t v) { return static_cast<uint32_t>(v); }
}  // namespace

const char* screen_status_name(ScreenStatus status) {
  switch (status) {
    case ScreenStatus::Ok: return "ok";
    case ScreenStatus::NotStarted: return "screen objects not available";
    case ScreenStatus::BadScreen: return "no such screen";
    case ScreenStatus::BadGeometry: return "rectangle outside the screen";
    case ScreenStatus::BadBacking: return "backing store not usable";
    case ScreenStatus::BadFormat: return "GMRFB format not supported";
    case ScreenStatus::NoGmrfb: return "GMRFB not defined";
    case ScreenStatus::SinkFailed: return "command could not be written";
    case ScreenStatus::SyncFailed: return "display sync timed out";
  }
  return "?";
}

bool write_define_screen(VmwSvgaCommandWriter& writer, const ScreenObjectParams& p, uint32_t flags) {
  const uint32_t body[11] = {layout::SVGAScreenObject::kBytes, p.id, flags, p.width, p.height, u(p.x), u(p.y), reg::kGmrFramebuffer, p.backing_offset,
                             p.backing_pitch, 0};
  return writer.command_2d(cmd::kDefineScreen, ArrayView<const uint32_t>(body, 11));
}

bool write_destroy_screen(VmwSvgaCommandWriter& writer, uint32_t id) { return writer.command_2d(cmd::kDestroyScreen, ArrayView<const uint32_t>(&id, 1)); }

bool write_define_gmrfb(VmwSvgaCommandWriter& writer, uint32_t gmr_id, uint32_t offset, uint32_t bytes_per_line, uint32_t bits_per_pixel,
                        uint32_t color_depth) {
  if (bits_per_pixel > 0xFF || color_depth > 0xFF) [[unlikely]] return false;
  const uint32_t body[4] = {gmr_id, offset, bytes_per_line, bits_per_pixel | color_depth << 8};   // SVGAGMRImageFormat: bits 7..0, depth 15..8
  return writer.command_2d(cmd::kDefineGmrfb, ArrayView<const uint32_t>(body, 4));
}

bool write_blit_gmrfb_to_screen(VmwSvgaCommandWriter& writer, int32_t src_x, int32_t src_y, const ScreenRect& d, uint32_t screen) {
  const uint32_t body[7] = {u(src_x), u(src_y), u(d.left), u(d.top), u(d.right), u(d.bottom), screen};
  return writer.command_2d(cmd::kBlitGmrfbToScreen, ArrayView<const uint32_t>(body, 7));
}

bool write_blit_screen_to_gmrfb(VmwSvgaCommandWriter& writer, int32_t dest_x, int32_t dest_y, const ScreenRect& s, uint32_t screen) {
  const uint32_t body[7] = {u(dest_x), u(dest_y), u(s.left), u(s.top), u(s.right), u(s.bottom), screen};
  return writer.command_2d(cmd::kBlitScreenToGmrfb, ArrayView<const uint32_t>(body, 7));
}

bool write_blit_surface_to_screen(VmwSvgaCommandWriter& writer, uint32_t sid, const ScreenRect& s, uint32_t screen, const ScreenRect& d,
                                  ArrayView<const ScreenRect> clips) {
  if (clips.size() > VmwSvgaScreenObjects::kMaxClips) [[unlikely]] return false;
  uint8_t trailing[VmwSvgaScreenObjects::kMaxClips * layout::SVGASignedRect::kBytes];
  ByteWriter out{ByteView(trailing, sizeof(trailing))};
  for (const ScreenRect& c : clips) {
    out.le32(u(c.left));
    out.le32(u(c.top));
    out.le32(u(c.right));
    out.le32(u(c.bottom));
  }
  if (!out.ok()) [[unlikely]] return false;
  const uint32_t body[12] = {sid, 0, 0, u(s.left), u(s.top), u(s.right), u(s.bottom), screen, u(d.left), u(d.top), u(d.right), u(d.bottom)};
  return writer.command_3d(cmd::k3dBlitSurfaceToScreen, ArrayView<const uint32_t>(body, 12),
                           ConstByteView(out.written()));
}

ScreenStatus VmwSvgaScreenObjects::start(const VmwSvgaDeviceInfo& info) {
  kernel::ScopedMutex guard(mutex_);
  started_ = false;
  if (!info.has(reg::kCapScreenObject2) || !info.gmrs_usable) [[unlikely]] return ScreenStatus::NotStarted;
  vram_bytes_ = info.vram_bytes;
  for (Screen& s : screens_) s = Screen{};
  gmrfb_ = Gmrfb{};
  started_ = true;
  return ScreenStatus::Ok;
}

void VmwSvgaScreenObjects::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  for (Screen& s : screens_) s = Screen{};
  gmrfb_ = Gmrfb{};   // "the GMRFB is undefined at reset"
}

ScreenStatus VmwSvgaScreenObjects::send_locked(ConstByteView commands) {
  if (!sink_.submit_commands(commands)) [[unlikely]] return ScreenStatus::SinkFailed;
  return ScreenStatus::Ok;
}

ScreenStatus VmwSvgaScreenObjects::sync_locked() {
  uint64_t fence = 0;
  if (fences_.emit(&fence) != FenceEmitStatus::Ok) [[unlikely]] return ScreenStatus::SyncFailed;
  if (fences_.wait(fence, kDisplaySyncUs) != driver::FenceStatus::Done) [[unlikely]] return ScreenStatus::SyncFailed;
  return ScreenStatus::Ok;
}

ScreenStatus VmwSvgaScreenObjects::define(const ScreenObjectParams& p) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  if (p.id >= kMaxDisplayUnits) [[unlikely]] return ScreenStatus::BadScreen;
  if ((p.extra_flags & ~kFlagsAllowed) != 0 || p.width == 0 || p.height == 0) [[unlikely]] return ScreenStatus::BadGeometry;
  if (p.x <= -int32_t(reg::kScreenRootLimit) || p.y <= -int32_t(reg::kScreenRootLimit) ||
      int64_t{p.x} + p.width > int64_t{reg::kScreenRootLimit} || int64_t{p.y} + p.height > int64_t{reg::kScreenRootLimit}) [[unlikely]]
    return ScreenStatus::BadGeometry;
  const bool deactivate = (p.extra_flags & reg::kScreenDeactivate) != 0;
  ScreenObjectParams sent = p;
  if (deactivate) {
    sent.backing_offset = 0;   // ignored by the device for a deactivated screen
    sent.backing_pitch = 0;
  } else {
    if ((p.backing_offset % kScreenPageBytes) != 0 || p.backing_pitch / kDisplayBytesPerPixel < p.width) [[unlikely]] return ScreenStatus::BadBacking;
    const uint64_t bytes = uint64_t{p.backing_pitch} * p.height;
    if (p.backing_offset > vram_bytes_ || bytes > vram_bytes_ - p.backing_offset) [[unlikely]] return ScreenStatus::BadBacking;
  }
  const uint32_t flags = reg::kScreenHasRoot | (p.id == 0 ? reg::kScreenIsPrimary : 0) | p.extra_flags;
  uint8_t buffer[4 + layout::SVGAFifoCmdDefineScreen::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_define_screen(writer, sent, flags)) [[unlikely]] return ScreenStatus::SinkFailed;
  const ScreenStatus st = send_locked(writer.written());
  if (st != ScreenStatus::Ok) [[unlikely]] return st;
  Screen& s = screens_[p.id];
  s.defined = true;
  s.deactivated = deactivate;
  s.width = p.width;
  s.height = p.height;
  return ScreenStatus::Ok;
}

ScreenStatus VmwSvgaScreenObjects::destroy(uint32_t id) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  if (id >= kMaxDisplayUnits || !screens_[id].defined) [[unlikely]] return ScreenStatus::BadScreen;
  uint8_t buffer[8];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_destroy_screen(writer, id)) [[unlikely]] return ScreenStatus::SinkFailed;
  const ScreenStatus st = send_locked(writer.written());
  if (st != ScreenStatus::Ok) [[unlikely]] return st;
  screens_[id] = Screen{};   // gone on the device's side whatever the sync says
  return sync_locked();
}

ScreenStatus VmwSvgaScreenObjects::define_gmrfb(uint32_t gmr_id, uint32_t offset, uint64_t bytes, uint32_t bytes_per_line, uint32_t bits_per_pixel,
                                                uint32_t color_depth) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  bool known = false;
  for (const Format& f : kGmrfbFormats) known |= f.bits == bits_per_pixel && f.depth == color_depth;
  if (!known) [[unlikely]] return ScreenStatus::BadFormat;
  if (gmr_id == reg::kGmrNull || bytes_per_line == 0) [[unlikely]] return ScreenStatus::BadBacking;
  if (gmr_id == reg::kGmrFramebuffer && (offset > vram_bytes_ || bytes > vram_bytes_ - offset)) [[unlikely]] return ScreenStatus::BadBacking;
  uint8_t buffer[4 + layout::SVGAFifoCmdDefineGMRFB::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_define_gmrfb(writer, gmr_id, offset, bytes_per_line, bits_per_pixel, color_depth)) [[unlikely]] return ScreenStatus::SinkFailed;
  gmrfb_.defined = false;   // unknown on the device until the command went
  const ScreenStatus st = send_locked(writer.written());
  if (st != ScreenStatus::Ok) [[unlikely]] return st;
  gmrfb_.defined = true;
  gmrfb_.bytes = bytes;
  gmrfb_.pitch = bytes_per_line;
  gmrfb_.bytes_per_pixel = bits_per_pixel / 8;
  return ScreenStatus::Ok;
}

bool VmwSvgaScreenObjects::rect_in_screen(const Screen& s, const ScreenRect& r) const {
  return r.left >= 0 && r.top >= 0 && r.left < r.right && r.top < r.bottom && u(r.right) <= s.width && u(r.bottom) <= s.height;
}

bool VmwSvgaScreenObjects::rect_in_gmrfb(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const {
  const uint64_t row_end = (uint64_t{x} + width) * gmrfb_.bytes_per_pixel;
  if (row_end > gmrfb_.pitch) return false;
  // The last byte read: (y + height - 1) * pitch + row_end.
  const uint64_t last = (uint64_t{y} + height - 1) * gmrfb_.pitch + row_end;
  return last <= gmrfb_.bytes;
}

ScreenStatus VmwSvgaScreenObjects::blit_to_screen(uint32_t id, uint32_t src_x, uint32_t src_y, const ScreenRect& dest) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  if (id >= kMaxDisplayUnits || !screens_[id].defined) [[unlikely]] return ScreenStatus::BadScreen;
  if (!gmrfb_.defined) [[unlikely]] return ScreenStatus::NoGmrfb;
  if (!rect_in_screen(screens_[id], dest) || src_x > INT32_MAX || src_y > INT32_MAX ||
      !rect_in_gmrfb(src_x, src_y, u(dest.right - dest.left), u(dest.bottom - dest.top))) [[unlikely]]
    return ScreenStatus::BadGeometry;
  uint8_t buffer[4 + layout::SVGAFifoCmdBlitGMRFBToScreen::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_blit_gmrfb_to_screen(writer, int32_t(src_x), int32_t(src_y), dest, id)) [[unlikely]] return ScreenStatus::SinkFailed;
  return send_locked(writer.written());
}

ScreenStatus VmwSvgaScreenObjects::read_screen(uint32_t id, const ScreenRect& src, uint32_t dest_x, uint32_t dest_y) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  if (id >= kMaxDisplayUnits || !screens_[id].defined) [[unlikely]] return ScreenStatus::BadScreen;
  if (!gmrfb_.defined) [[unlikely]] return ScreenStatus::NoGmrfb;
  if (!rect_in_screen(screens_[id], src) || dest_x > INT32_MAX || dest_y > INT32_MAX ||
      !rect_in_gmrfb(dest_x, dest_y, u(src.right - src.left), u(src.bottom - src.top))) [[unlikely]]
    return ScreenStatus::BadGeometry;
  uint8_t buffer[4 + layout::SVGAFifoCmdBlitScreenToGMRFB::kBytes];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_blit_screen_to_gmrfb(writer, int32_t(dest_x), int32_t(dest_y), src, id)) [[unlikely]] return ScreenStatus::SinkFailed;
  const ScreenStatus st = send_locked(writer.written());
  if (st != ScreenStatus::Ok) [[unlikely]] return st;
  return sync_locked();   // every DMA has finished before a later fence passes (12.3, guarantees)
}

ScreenStatus VmwSvgaScreenObjects::blit_surface(uint32_t sid, uint32_t surface_width, uint32_t surface_height, const ScreenRect& src, uint32_t id,
                                                const ScreenRect& dest, ArrayView<const ScreenRect> clips) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return ScreenStatus::NotStarted;
  if (id >= kMaxDisplayUnits || !screens_[id].defined) [[unlikely]] return ScreenStatus::BadScreen;
  Screen surface;
  surface.width = surface_width;
  surface.height = surface_height;
  if (!rect_in_screen(screens_[id], dest) || !rect_in_screen(surface, src) || clips.size() > kMaxClips) [[unlikely]] return ScreenStatus::BadGeometry;
  for (const ScreenRect& c : clips)
    if (c.left >= c.right || c.top >= c.bottom) [[unlikely]] return ScreenStatus::BadGeometry;
  uint8_t buffer[8 + layout::SVGA3dCmdBlitSurfaceToScreen::kBytes + kMaxClips * 16];
  VmwSvgaCommandWriter writer(ByteView(buffer, sizeof(buffer)));
  if (!write_blit_surface_to_screen(writer, sid, src, id, dest, clips)) [[unlikely]] return ScreenStatus::SinkFailed;
  return send_locked(writer.written());
}

bool VmwSvgaScreenObjects::defined(uint32_t id) const {
  kernel::ScopedMutex guard(mutex_);
  return id < kMaxDisplayUnits && screens_[id].defined;
}

uint32_t VmwSvgaScreenObjects::defined_count() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const Screen& s : screens_) n += s.defined ? 1 : 0;
  return n;
}

}  // namespace hardware::vmw_svga
