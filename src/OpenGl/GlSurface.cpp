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

#include "Utility/AllocatedView.hpp"
#include "OpenGl/GlSurface.hpp"

namespace opengl {

GlSurface::GlSurface(allocators::IAllocator& a, const SurfaceConfig& config) : a_(a), config_(config), color_{webgl::Image(a), webgl::Image(a)}, depth_(a), accum_(a) {
  valid_ = allocate(config.width ? config.width : 1, config.height ? config.height : 1);
}

GlSurface::~GlSurface() { hw_release(); }

void GlSurface::hw_release() {
  if (hw_surface_ && hw_owner_) hw_owner_->destroy_surface(hw_surface_);
  hw_surface_ = 0;
  hw_owner_ = nullptr;
}

uint32_t GlSurface::hw_target(webgl::IAccelerator* acc) {
  if (!acc) return 0;
  if (hw_surface_ && hw_owner_ && hw_owner_->same_device(acc) && hw_w_ == width() && hw_h_ == height() && hw_double_ == config_.double_buffered) {
    hw_owner_ = acc;
    return hw_surface_;
  }
  if (hw_surface_ && hw_owner_) hw_owner_->destroy_surface(hw_surface_);
  hw_surface_ = 0;
  hw_owner_ = nullptr;
  webgl::AccelSurfaceDesc desc;
  desc.width = width();
  desc.height = height();
  desc.double_buffered = config_.double_buffered;
  desc.depth = config_.depth_bits != 0 || config_.stencil_bits != 0;
  desc.stencil = config_.stencil_bits != 0;
  desc.accum = config_.accum_bits != 0;
  const uint32_t surface = acc->create_surface(desc);
  if (!surface) return 0;
  hw_owner_ = acc;
  hw_surface_ = surface;
  hw_w_ = width();
  hw_h_ = height();
  hw_double_ = config_.double_buffered;
  return surface;
}

void GlSurface::hw_swap(webgl::IAccelerator* acc) {
  if (!hw_surface_ || !hw_owner_) return;
  if (acc && !hw_owner_->same_device(acc)) return;
  if (acc) hw_owner_ = acc;
  hw_owner_->swap_surface(hw_surface_);
}

bool GlSurface::allocate(uint32_t width, uint32_t height) {
  hw_release();
  const webgl::FormatInfo* rgba = webgl::find_format(0x8058);
  const webgl::FormatInfo* ds = webgl::find_format(0x88F0);
  if (!color_[0].allocate(rgba, width, height, 1)) [[unlikely]] return false;
  if (config_.double_buffered && !color_[1].allocate(rgba, width, height, 1)) [[unlikely]] return false;
  if ((config_.depth_bits || config_.stencil_bits) && !depth_.allocate(ds, width, height, 1)) [[unlikely]] return false;
  if (config_.depth_bits || config_.stencil_bits) {
    const uint32_t one[4] = {__builtin_bit_cast(uint32_t, 1.0f), 0, 0, 0};
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) webgl::write_texel(depth_, x, y, 0, one);
  }
  accum_.clear();
  if (config_.accum_bits) {
    const uint64_t floats = uint64_t{width} * height * 4;
    if (!accum_.reserve(floats)) [[unlikely]] return false;
    for (uint64_t i = 0; i < floats; ++i) accum_.push_back(0);
  }
  config_.width = width;
  config_.height = height;
  ++generation_;
  drop_shown();
  return true;
}

bool GlSurface::resize(uint32_t width, uint32_t height) {
  if (width == 0) width = 1;
  if (height == 0) height = 1;
  if (width == config_.width && height == config_.height) return true;
  return allocate(width, height);
}

void GlSurface::sync_front() {
  if (!front_stale_) return;
  front_stale_ = false;
  webgl::Image& f = front();
  const uint64_t pixels = uint64_t{f.w} * f.h;
  if (!shown_ || shown_->width != f.w || shown_->height != f.h || f.px.size() != pixels * 4 || pixels == 0) return;
  ArrayView<uint32_t> scratch = allocate_view<uint32_t>(a_, pixels);
  if (scratch.empty()) return;
  if (shown_->image->read_pixels(scratch)) {
    // (0xAARRGGBB, the picture's rows as the image has them: R, G, B, A bytes in the same rows - what GlContext::hw_sync leaves in a drawing buffer)
    ByteView out = f.px.writable_view();
    const bool opaque = shown_->opaque;
    for (uint64_t i = 0; i < pixels; ++i) {
      const uint32_t v = scratch[i];
      out[i * 4] = static_cast<uint8_t>(v >> 16);
      out[i * 4 + 1] = static_cast<uint8_t>(v >> 8);
      out[i * 4 + 2] = static_cast<uint8_t>(v);
      out[i * 4 + 3] = opaque ? uint8_t{255} : static_cast<uint8_t>(v >> 24);
    }
    f.touched();
  }
  release_view(a_, scratch);
}

void GlSurface::swap(webgl::IAccelerator* acc) {
  if (config_.double_buffered) {
    if (hw_surface_) hw_swap(acc);
    front_ = 1 - front_;
    ++generation_;
    ++swaps_;
    front_stale_ = false;      // (the front is the buffer just drawn; set_front_shown says when that one's frame is on the device too)
  }
}

}  // namespace opengl
