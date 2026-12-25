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

// The default framebuffer of a GL context drawn by the 3D hardware (see Accelerator.hpp). The device picture and def_color_ are kept in step like this:
//  - a clear that covers the whole drawing buffer clears both, so they agree (hw_valid_) and the device can take the draws that follow;
//  - an accelerated draw changes only the device picture (hw_ahead_);
//  - everything that reads def_color_ calls hw_sync() first, which copies the device picture over it;
//  - everything on the CPU that writes def_color_ calls hw_cpu_write(): sync, and from then on the device picture is out of date (a device image cannot be written
//    from the CPU), so the draws that follow run on the CPU until the next whole-buffer clear.
// The depth: with AccelLimits::depth_transfer the device's depth is written up with the colour (hw_upload) and read back before the CPU draws (hw_cpu_write, while
// hw_depth_ahead_ says the device's is newer), so draws can move between the two without the depth test of either missing what the other drew. Without it def_depth_
// is only what the CPU draws and clears put there, and a draw with the depth test after hw_upload stays on the CPU until the depth is cleared on the device.

#include <initializer_list>
#include "WebGl/GlContext.hpp"
#include "Utility/ByteStream.hpp"
#include "WebGl/GlAssemble.hpp"
#include "WebGl/GlCompressed.hpp"
#include "Graphics/Graphics3D/TexelBuffer.hpp"

namespace webgl {

namespace {
// The device's texel format of a GL buffer texture's sized internal format (Undefined: not one the device path takes).
graphics::TexelFormat buffer_texel_format(uint32_t internal) {
  switch (internal) {
    case 0x8229: return graphics::TexelFormat::R8Unorm;
    case 0x8F94: return graphics::TexelFormat::R8Snorm;
    case 0x8232: return graphics::TexelFormat::R8Uint;
    case 0x8231: return graphics::TexelFormat::R8Sint;
    case 0x822A: return graphics::TexelFormat::R16Unorm;
    case 0x8F98: return graphics::TexelFormat::R16Snorm;
    case 0x8234: return graphics::TexelFormat::R16Uint;
    case 0x8233: return graphics::TexelFormat::R16Sint;
    case 0x822D: return graphics::TexelFormat::R16Float;
    case 0x822E: return graphics::TexelFormat::R32Float;
    case 0x8236: return graphics::TexelFormat::R32Uint;
    case 0x8235: return graphics::TexelFormat::R32Sint;
    case 0x822B: return graphics::TexelFormat::R8G8Unorm;
    case 0x8F95: return graphics::TexelFormat::R8G8Snorm;
    case 0x8238: return graphics::TexelFormat::R8G8Uint;
    case 0x8237: return graphics::TexelFormat::R8G8Sint;
    case 0x822C: return graphics::TexelFormat::R16G16Unorm;
    case 0x8F99: return graphics::TexelFormat::R16G16Snorm;
    case 0x823A: return graphics::TexelFormat::R16G16Uint;
    case 0x8239: return graphics::TexelFormat::R16G16Sint;
    case 0x822F: return graphics::TexelFormat::R16G16Float;
    case 0x8230: return graphics::TexelFormat::R32G32Float;
    case 0x823C: return graphics::TexelFormat::R32G32Uint;
    case 0x823B: return graphics::TexelFormat::R32G32Sint;
    case 0x8058: return graphics::TexelFormat::R8G8B8A8Unorm;
    case 0x8F97: return graphics::TexelFormat::R8G8B8A8Snorm;
    case 0x8D7C: return graphics::TexelFormat::R8G8B8A8Uint;
    case 0x8D8E: return graphics::TexelFormat::R8G8B8A8Sint;
    case 0x805B: return graphics::TexelFormat::R16G16B16A16Unorm;
    case 0x8F9B: return graphics::TexelFormat::R16G16B16A16Snorm;
    case 0x8D76: return graphics::TexelFormat::R16G16B16A16Uint;
    case 0x8D88: return graphics::TexelFormat::R16G16B16A16Sint;
    case 0x881A: return graphics::TexelFormat::R16G16B16A16Float;
    case 0x8814: return graphics::TexelFormat::R32G32B32A32Float;
    case 0x8D70: return graphics::TexelFormat::R32G32B32A32Uint;
    case 0x8D82: return graphics::TexelFormat::R32G32B32A32Sint;
    case 0x8815: return graphics::TexelFormat::R32G32B32Float;
    case 0x8D71: return graphics::TexelFormat::R32G32B32Uint;
    case 0x8D83: return graphics::TexelFormat::R32G32B32Sint;
    default: return graphics::TexelFormat::Undefined;
  }
}
// GL's blend factors and equations as the device's (graphics::BlendFactor / BlendOp numbers); a constant colour has no device factor
bool factor(uint32_t f, uint8_t* out) {
  switch (f) {
    case 0: *out = 0; return true;
    case 1: *out = 1; return true;
    case 0x0300: *out = 2; return true;
    case 0x0301: *out = 3; return true;
    case 0x0302: *out = 4; return true;
    case 0x0303: *out = 5; return true;
    case 0x0306: *out = 6; return true;
    case 0x0307: *out = 7; return true;
    case 0x0304: *out = 8; return true;
    case 0x0305: *out = 9; return true;
    case 0x0308: *out = 10; return true;
    case 0x8001: *out = 11; return true;
    case 0x8002: *out = 12; return true;
    case 0x8003: *out = 13; return true;
    case 0x8004: *out = 14; return true;
    default: return false;
  }
}
bool equation(uint32_t e, uint8_t* out) {
  switch (e) {
    case 0x8006: *out = 0; return true;
    case 0x800A: *out = 1; return true;
    case 0x800B: *out = 2; return true;
    case 0x8007: *out = 3; return true;
    case 0x8008: *out = 4; return true;
    default: return false;
  }
}
inline float u2f(uint32_t u) { return __builtin_bit_cast(float, u); }
inline uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }

constexpr uint32_t kMaxAccelVertices = 3u << 20;   // vertices of one draw the accelerated path assembles (more run on the CPU)

// The device format of an image's pixels (the device's storage as its FormatInfo says). False: the device has no such image (or texture). `image` chooses
// the image limits (AccelLimits::*_images) or the texture ones (AccelLimits::*_textures).
bool hw_accel_format(const FormatInfo& info, const AccelLimits& l, bool image, AccelFormat* format) {
  using WebGLStore = Store;
  switch (info.store) {
    case WebGLStore::U8x4:
      if (info.is_signed) return false;
      if (info.srgb) {
        if (!l.srgb_images) return false;
        *format = AccelFormat::Rgba8Srgb;
        return true;
      }
      *format = AccelFormat::Rgba8;
      return true;
    case WebGLStore::F32x4:
      if (info.is_signed) {
        if (!(image ? l.snorm_images : l.snorm_textures)) return false;
        switch (info.internal) {
          case 0x8F94: *format = AccelFormat::R8Snorm; return true;
          case 0x8F95: *format = AccelFormat::R8G8Snorm; return true;
          case 0x8F96: case 0x8F97: *format = AccelFormat::Rgba8Snorm; return true;
          case 0x8F98: *format = AccelFormat::R16Snorm; return true;
          case 0x8F99: *format = AccelFormat::R16G16Snorm; return true;
          case 0x8F9A: case 0x8F9B: *format = AccelFormat::Rgba16Snorm; return true;
          default: return false;
        }
      }
      if (!(image ? l.float_images : l.float_textures)) return false;
      *format = AccelFormat::Rgba32F;
      return true;
    case WebGLStore::I32x4:
    case WebGLStore::U32x4: {
      if (!(image ? l.integer_images : l.integer_textures)) return false;
      if ((info.internal == 0x8235 || info.internal == 0x8236) && !l.single_channel_formats) return false;
      switch (info.internal) {
        case 0x8231: *format = AccelFormat::R8Sint; return true;
        case 0x8232: *format = AccelFormat::R8Uint; return true;
        case 0x8233: *format = AccelFormat::R16Sint; return true;
        case 0x8234: *format = AccelFormat::R16Uint; return true;
        case 0x8235: *format = AccelFormat::R32Sint; return true;
        case 0x8236: *format = AccelFormat::R32Uint; return true;
        case 0x8237: *format = AccelFormat::R8G8Sint; return true;
        case 0x8238: *format = AccelFormat::R8G8Uint; return true;
        case 0x8239: *format = AccelFormat::R16G16Sint; return true;
        case 0x823A: *format = AccelFormat::R16G16Uint; return true;
        case 0x823B: *format = AccelFormat::R32G32Sint; return true;
        case 0x823C: *format = AccelFormat::R32G32Uint; return true;
        case 0x8D8F: case 0x8D8E: *format = AccelFormat::Rgba8Sint; return true;
        case 0x8D89: case 0x8D88: *format = AccelFormat::Rgba16Sint; return true;
        case 0x8D83: case 0x8D82: *format = AccelFormat::Rgba32Sint; return true;
        case 0x8D7D: case 0x8D7C: *format = AccelFormat::Rgba8Uint; return true;
        case 0x8D77: case 0x8D76: *format = AccelFormat::Rgba16Uint; return true;
        case 0x8D71: case 0x8D70: *format = AccelFormat::Rgba32Uint; return true;
        case 0x906F: *format = AccelFormat::R10G10B10A2Uint; return true;
        default: return false;
      }
    }
    default: return false;
  }
}

}  // namespace

void GlContext::hw_forget_texture(uint32_t name) {
  if (hw_owner_) hw_textures_.forget(*hw_owner_, name);
}

// --- Device copies of images ---------------------------------------------------------------------------------------------------------------------------------

// The kind of device image an image's pixels go to: 8-bit RGBA (sRGB encoded or not), floats, or depth. False: the device has no such image (integer and signed
// normalised formats).
bool GlContext::hw_format(const Image& im, AccelFormat* format, const char** why) const {
  const IAccelerator* acc = hw_accelerator();
  const AccelLimits l = acc ? acc->limits() : AccelLimits();
  if (im.info->store == Store::Depth) {
    *format = AccelFormat::Depth;
    return true;
  }
  if (im.info->store == Store::DepthStencil) {      // (with its stencil plane on the device when the device has one: the stencil test is then the device's too)
    *format = l.stencil ? AccelFormat::DepthStencil : AccelFormat::Depth;
    return true;
  }
  if (hw_accel_format(*im.info, l, true, format)) return true;
  *why = "an image format the device does not have";
  return false;
}

// The device copy of `im` as a `format` image: the one it has, or a new one (which holds nothing yet: hw_current fills it).
AccelImage* GlContext::hw_image(Image& im, AccelFormat format, const char** why) {
  IAccelerator* acc = hw_accelerator();
  if (!acc) {
    *why = "no accelerator";
    return nullptr;
  }
  if (im.hw && im.hw->owner && im.hw->owner->same_device(acc) && im.hw->format == format && im.hw->w == im.w && im.hw->h == im.h && im.hw->levels == 1 && im.hw->layers == im.d &&
      im.hw->samples == im.samples && (im.samples == 1 || im.hw->ahead || im.hw->synced == im.version())) {
    im.hw->owner = acc;
    return im.hw.get();
  }
  if (im.hw && im.hw->ahead) hw_sync_image(im);      // (a copy of another kind that is newer: its pixels come back before it goes)
  im.hw.reset();
  const bool multisampled = im.samples > 1;
  // (several layers: a depth array - a cascade's shadow maps -, where the device draws into a layer of one and samples it: AccelLimits::layered_depth; or a
  // colour array as a framebuffer target: AccelLimits::layered_colors)
  const bool depth_format = format == AccelFormat::Depth || format == AccelFormat::DepthStencil;
  const bool layers = !multisampled && im.d > 1 && im.ss == 1 && (depth_format ? format == AccelFormat::Depth && acc->limits().layered_depth : acc->limits().layered_colors);
  if (multisampled) {
    if (acc->limits().multisample < im.samples) {
      *why = "a multisampled image the device does not have";
      return nullptr;
    }
    if (im.d > 1 && !acc->limits().multisample_arrays) {
      *why = "a multisampled array the device does not have";
      return nullptr;
    }
  } else if (im.d != 1 && !layers) {
    *why = "a layered or multisampled image";
    return nullptr;
  }
  if (im.w > 8192 || im.h > 8192) {
    *why = "an image larger than the device takes";
    return nullptr;
  }
  const uint32_t sw = im.w / (im.ss ? im.ss : 1), sh = im.h / (im.ss ? im.ss : 1);
  const uint32_t handle = multisampled ? acc->create_image_samples(sw, sh, format, im.samples, im.d) : layers ? acc->create_image_layers(im.w, im.h, im.d, format) : acc->create_image(im.w, im.h, format, 1);
  if (!handle) [[unlikely]] {
    *why = "the device refused an image";
    return nullptr;
  }
  im.hw = UniquePointer<AccelImage>::make(a_);
  if (!im.hw) {
    acc->destroy_texture(handle);
    *why = "out of memory";
    return nullptr;
  }
  im.hw->owner = acc;
  im.hw->handle = handle;
  im.hw->format = format;
  im.hw->w = im.w;
  im.hw->h = im.h;
  im.hw->layers = im.d;
  im.hw->samples = im.samples;
  im.hw->ahead_count = &objects_->hw_ahead;
  return im.hw.get();
}

// Phase 5: a GL texture or renderbuffer's storage is a device allocation as soon as it is defined (when the accelerator is resident-buffer capable).
void GlContext::hw_resident_image(Image& im) {
  IAccelerator* acc = hw_accelerator();
  if (!acc || !acc->limits().resident_buffers || !im.defined() || im.ss != 1 || im.lazy()) return;
  AccelFormat format;
  const char* why = nullptr;
  if (!hw_format(im, &format, &why)) return;
  if (im.hw && im.hw->owner && im.hw->owner->same_device(acc) && im.hw->format == format && im.hw->w == im.w && im.hw->h == im.h && im.hw->levels == 1 && im.hw->layers == im.d) {
    im.hw->owner = acc;
    return;
  }
  hw_image(im, format, &why);
}

// Brings the device copy up to date with the CPU's pixels if they are newer (a colour image: written up; a depth image cannot be, and is then out of date).
bool GlContext::hw_current(Image& im, AccelImage& copy) {
  if (copy.ahead) {
    if (!copy.cpu_seen || copy.cpu_seen == im.version()) return true;
    copy.set_ahead(false);      // (the CPU wrote the depth after it was handed its older one: neither copy is whole, the device's is out of date)
    copy.cpu_seen = 0;
    copy.synced = 0;
    return false;
  }
  const uint64_t version = im.version();
  if (copy.synced == version) return true;
  if (copy.samples > 1) return false;      // (a multisampled image cannot be written up: the CPU draws it, and its device copy is made again)
  // (a depth copy is written up only where the device takes depth: AccelLimits::depth_transfer)
  if ((copy.format == AccelFormat::Depth || copy.format == AccelFormat::DepthStencil) && !copy.owner->limits().depth_transfer) return false;
  const uint64_t bytes = uint64_t{im.w} * im.h * texel_bytes(im.info->store);
  if (copy.layers > 1) {      // (a depth array: a layer at a time)
    if (im.px.size() != bytes * copy.layers) return false;
    for (uint32_t k = 0; k < copy.layers; ++k)
      if (!copy.owner->write_image_layer(copy.handle, k, im.px.view().subview(k * bytes, bytes))) [[unlikely]] return false;
  } else if (im.px.size() != bytes || !copy.owner->write_image(copy.handle, 0, im.px.view())) {
    return false;
  }
  copy.synced = version;
  copy.cleared = false;
  return true;
}

// The device copy is newer than the pixels: they come back. A depth copy cannot be read; if a clear is all the device did to it since, the CPU does the same clear,
// else the depth the device drew is lost to the CPU (counted in the draw statistics) and both copies go on from the CPU's.
void GlContext::hw_sync_image(Image& im) {
  // (a lazy compressed image: its blocks are decoded for the CPU - the device's copies are of the blocks, which stay)
  if (im.lazy() && !im.decode()) hw_stats_.note("a compressed image that would not decode");
  if (!im.hw || !im.hw->ahead) return;
  AccelImage& copy = *im.hw;
  const bool depth_copy = copy.format == AccelFormat::Depth || copy.format == AccelFormat::DepthStencil;
  if (depth_copy && !copy.cleared && !copy.owner->limits().depth_transfer) {
    // (the device drew depth the CPU cannot have: the CPU goes on with what it has, the device keeps its own until the CPU writes the image - hw_current)
    if (!copy.cpu_seen) hw_stats_.note("depth the device drew that the CPU then needed");
    copy.cpu_seen = im.version();
    return;
  }
  copy.set_ahead(false);
  if (copy.samples > 1) {      // (a multisampled device image: resolve it, then lay every sample of each pixel out as its resolved value)
    if (depth_copy) {
      const uint32_t depth = f2u(copy.cleared_value);
      const bool stencil = copy.stencil_cleared >= 0 && im.info->store == Store::DepthStencil;
      if (copy.depth_cleared || stencil)
        for (uint32_t y = 0; y < im.h; ++y)
          for (uint32_t x = 0; x < im.w; ++x) {
            uint32_t raw[4];
            read_texel(im, x, y, 0, raw);
            if (copy.depth_cleared) raw[0] = depth;
            if (stencil) raw[1] = static_cast<uint32_t>(copy.stencil_cleared);
            write_texel(im, x, y, 0, raw);
          }
      copy.synced = im.version();
      copy.cleared = copy.depth_cleared = false;
      copy.stencil_cleared = -1;
      return;
    }
    IAccelerator* acc = copy.owner;
    const uint32_t lw = im.w / im.ss, lh = im.h / im.ss;
    bool ok = true;
    const uint32_t layer_bytes = uint64_t{lw} * lh * texel_bytes(im.info->store);
    ByteBuffer resolved(a_);
    for (uint32_t layer = 0; ok && layer < copy.layers; ++layer) {
      const uint32_t dst_handle = acc->create_image(lw, lh, copy.format, 1);
      if (!dst_handle) { ok = false; break; }
      ok = acc->resolve_image(dst_handle, copy.handle, layer);
      resolved.clear();
      if (ok && (!resolved.put_zeros(layer_bytes) || !acc->read_image(dst_handle, resolved.writable_view()))) ok = false;
      acc->destroy_texture(dst_handle);
      if (!ok) break;
      const uint8_t* src = resolved.view().data();
      for (uint32_t y = 0; y < lh && ok; ++y)
        for (uint32_t x = 0; x < lw && ok; ++x) {
          uint32_t raw[4];
          if (im.info->store == Store::U8x4) {
            const uint8_t* p = src + (uint64_t{y} * lw + x) * 4;
            for (int c = 0; c < 4; ++c) raw[c] = p[c];
          } else if (im.info->store == Store::F32x4) {
            __builtin_memcpy(raw, src + (uint64_t{y} * lw + x) * 16, 16);
          } else {
            __builtin_memcpy(raw, src + (uint64_t{y} * lw + x) * 4, 4);
            raw[1] = raw[2] = raw[3] = 0;
          }
          for (uint32_t sy = 0; sy < im.ss; ++sy)
            for (uint32_t sx = 0; sx < im.ss; ++sx) write_texel(im, x * im.ss + sx, y * im.ss + sy, layer, raw);
        }
    }
    if (ok) {
      copy.synced = im.version();
      copy.cleared = false;
    } else {
      hw_stats_.note("a multisampled image the device would not resolve");
      copy.synced = 0;
    }
    return;
  }
  if (depth_copy && copy.cleared) {      // (only clears since: the CPU does them - the depth, the stencil plane)
    const uint32_t depth = f2u(copy.cleared_value);
    const bool stencil = copy.stencil_cleared >= 0 && im.info->store == Store::DepthStencil;
    if (copy.depth_cleared || stencil)
      for (uint32_t y = 0; y < im.h; ++y)
        for (uint32_t x = 0; x < im.w; ++x) {
          uint32_t raw[4];
          read_texel(im, x, y, 0, raw);
          if (copy.depth_cleared) raw[0] = depth;
          if (stencil) raw[1] = static_cast<uint32_t>(copy.stencil_cleared);
          write_texel(im, x, y, 0, raw);
        }
    copy.synced = im.version();
    copy.cleared = copy.depth_cleared = false;
    copy.stencil_cleared = -1;
    return;
  }
  ByteView dst = im.px.writable_view();
  im.touched();
  const uint64_t layer_bytes = uint64_t{im.w} * im.h * texel_bytes(im.info->store);
  bool read = dst.size() == layer_bytes * copy.layers;
  if (read && copy.layers > 1) {      // (a depth array: a layer at a time)
    for (uint32_t k = 0; read && k < copy.layers; ++k) read = copy.owner->read_image_layer(copy.handle, k, dst.subview(k * layer_bytes, layer_bytes));
  } else if (read) {
    read = copy.owner->read_image(copy.handle, dst);
  }
  if (read) {
    copy.synced = im.version();
    copy.cleared = false;
  } else {
    hw_stats_.note("an image the device would not give back");
    copy.synced = 0;
  }
}

void GlContext::hw_sync_texture(Texture& t) {
  if ((objects_->hw_ahead <= 0 && objects_->budget.lazy <= 0)) return;
  for (const UniquePointer<Image>& im : t.images)
    if (im) hw_sync_image(*im);
}

void GlContext::hw_sync_images() {
  if ((objects_->hw_ahead <= 0 && objects_->budget.lazy <= 0)) return;
  for (const UniquePointer<Texture>& t : objects_->textures)
    if (t) hw_sync_texture(*t);
  for (const UniquePointer<Renderbuffer>& rb : objects_->rbos)
    if (rb) hw_sync_image(rb->image);
}

#ifdef TCOS_TEST_GL_CPU_REFERENCE
void GlContext::hw_sync_for_cpu_draw(const Target& target) {
  if ((objects_->hw_ahead <= 0 && objects_->budget.lazy <= 0)) return;
  hw_sync_target(target);
  for (const TextureUnit& u : units_) {
    const uint32_t names[] = {u.tex2d, u.cube, u.tex3d, u.array, u.tex1d, u.rect, u.array1d, u.cube_array, u.ms2d, u.ms2d_array};
    for (uint32_t name : names)
      if (Texture* t = name && name <= objects_->textures.count() ? objects_->textures[name - 1].get() : nullptr) hw_sync_texture(*t);
  }
}
#endif

void GlContext::hw_sync_target(const Target& t) {
  if ((objects_->hw_ahead <= 0 && objects_->budget.lazy <= 0) || t.is_default) return;
  for (Image* im : t.color)
    if (im) hw_sync_image(*im);
  if (t.depth) hw_sync_image(*t.depth);
  if (t.stencil && t.stencil != t.depth) hw_sync_image(*t.stencil);
}

// The colour images of a framebuffer object as the device draws into them (fragment output n to image n, which hw_program's translation gives each draw buffer):
// draw buffers 0 .. n-1, gaps (GL_NONE draw buffers) allowed with AccelLimits::draw_buffer_gaps, all 2D images (or one face of a cube) of one size. `masks`: the
// channels the device may write of each (an 8-bit image without alpha keeps its alpha at 1).
bool GlContext::hw_fbo_colors(const Target& t, uint32_t* count, const char** why) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < kMaxDrawBuffers; ++i)
    if (t.color[i]) n = i + 1;
  for (uint32_t i = 0; i < n; ++i) {
    if (!t.color[i]) continue;
    const Image& im = *t.color[i];
    if (im.w != t.w || im.h != t.h || (im.d == 1 ? t.layer[i] != 0 : t.layer[i] >= im.d)) {
      *why = "framebuffer images of different sizes, or a layer of a texture";
      return false;
    }
  }
  *count = n;
  return true;
}

namespace {
uint8_t channels_kept(const Image& im) {
  const uint32_t base = im.info->base;
  return im.info->store == Store::U8x4 && (base == 0x1907 || base == 0x8227 || base == 0x1903) ? 7 : 15;
}
}  // namespace

// A clear of a whole framebuffer object on the device: its colour images to the clear colour (every channel; one colour for all, as GL clears them), its depth to
// the clear depth. The device copies are then newer than the pixels; a stencil plane (which the device never uses) is cleared on the CPU when the depth comes back,
// or now. False: the CPU clears (after hw_sync_target).
bool GlContext::hw_fbo_clear(uint32_t mask, const Target& t) {
  IAccelerator* acc = hw_accelerator();
  if (!acc || acc->limits().image_colors == 0) return false;
  // (why the CPU clears - its images come back from the device for it - is counted with the draws' reasons)
  const char* why = nullptr;
  const bool color = (mask & 0x4000) != 0;
  const bool depth = (mask & 0x100) != 0 && t.depth && dmask_;
  const auto no = [&](const char* reason) {
    hw_stats_.note(reason);
    return false;
  };
  // (the colour mask: every channel of every image cleared - with a mask for each draw buffer, glColorMaski, each buffer's own; a clear of the depth alone has
  // nothing to do with it)
  if (color && desktop.active && desktop.per_buffer_masks) {
    for (uint32_t i = 0; i < kMaxDrawBuffers; ++i)
      if (t.color[i] && (desktop.color_mask[i] & 15) != 15) return no("a framebuffer object clear with a colour mask (on the CPU)");
  } else if (color && !(cmask_[0] && cmask_[1] && cmask_[2] && cmask_[3])) {
    return no("a framebuffer object clear with a colour mask (on the CPU)");
  }
  uint32_t n = 0;
  if (color && !hw_fbo_colors(t, &n, &why)) return no(why);
  if (n > acc->limits().image_colors) return no("a framebuffer object clear of more draw buffers than the device has");
  bool gap = false;
  for (uint32_t i = 0; i < n; ++i) gap = gap || !t.color[i];
  if (gap && !acc->limits().draw_buffer_gaps) return no("a draw buffer without an image between two with one");
  AccelAttachments att;
  AccelImage* copies[kMaxDrawBuffers] = {};
  float rgba[4] = {clear_color_[0], clear_color_[1], clear_color_[2], clear_color_[3]};
  for (uint32_t i = 0; i < n; ++i) {
    if (!t.color[i]) continue;
    Image& im = *t.color[i];
    AccelFormat f;
    if (!hw_format(im, &f, &why) || f == AccelFormat::Depth || f == AccelFormat::DepthStencil) return no(why ? why : "a framebuffer object clear of an image format the device has not");
    if (f == AccelFormat::Rgba8Srgb) return no("a framebuffer object clear of an sRGB image (on the CPU)");      // (the CPU encodes the clear colour itself: see clear())
    if (channels_kept(im) != 15 && rgba[3] != 1.0f) {      // (an image without alpha keeps it at 1: only a clear colour with alpha 1 is the same for all)
      bool all_without = true;
      for (uint32_t k = 0; k < n; ++k)
        if (t.color[k]) all_without = all_without && channels_kept(*t.color[k]) != 15;
      if (!all_without) return no("a framebuffer object clear of images with and without alpha");
      rgba[3] = 1.0f;
    }
    copies[i] = hw_image(im, f, &why);
    if (!copies[i]) return no(why);
    if (t.layered && copies[i]->layers < t.layers) return no("a layered framebuffer object the device cannot clear");
    att.colors[i] = copies[i]->handle;
    if (copies[i]->layers > 1) {
      if (t.layered) {
        att.color_layers[i] = 0;
        att.color_layer_counts[i] = t.layers;
      } else {
        // (the other layers are what the CPU has: the device's copy holds them before one of its layers is cleared there)
        if (!hw_current(im, *copies[i])) return no("the colour image is out of date");
        att.color_layers[i] = t.layer[i];
      }
    }
  }
  att.color_count = n;
  AccelImage* dcopy = nullptr;
  // the stencil plane: cleared on the device with the depth when the device has it (every bit written), else on the CPU
  const bool stencil = (mask & 0x400) && t.stencil && t.stencil->info->store == Store::DepthStencil;
  AccelFormat dformat = AccelFormat::Depth;
  if (t.depth && !hw_format(*t.depth, &dformat, &why)) return no(why);
  const bool device_stencil = stencil && t.stencil == t.depth && dformat == AccelFormat::DepthStencil && (swmask_[0] & 255) == 255;
  if (depth || device_stencil) {
    if (t.depth->w != t.w || t.depth->h != t.h) return no("framebuffer images of different sizes, or a layer of a texture");
    // (a layer of a depth array - a cascade's shadow map -: on a device that draws into one, AccelLimits::layered_depth; hw_image says no otherwise)
    if (t.depth->d == 1 && t.depth_layer != 0) return no("framebuffer images of different sizes, or a layer of a texture");
    if (t.depth->d != 1 && (device_stencil || t.depth_layer >= t.depth->d)) return no("framebuffer images of different sizes, or a layer of a texture");
    dcopy = hw_image(*t.depth, dformat, &why);
    if (!dcopy) return no(why);
    if (t.layered && dcopy->layers < t.layers) return no("a layered framebuffer object the device cannot clear");
    if (dcopy->layers > 1) {
      if (t.layered) {
        att.depth_layer = 0;
        att.depth_layer_count = t.layers;
      } else {
        // (the other layers are what the CPU has: the device's copy holds them before one of its layers is cleared there)
        if (!hw_current(*t.depth, *dcopy)) return no("the device depth is out of date");
        att.depth_layer = t.depth_layer;
      }
    }
    att.depth = dcopy->handle;
    if (device_stencil) att.stencil_clear = clear_stencil_ & 255;
    // (a stencil clear alone leaves the depth as it is: a depth the device does not have stays out of date)
    if (!depth && !hw_current(*t.depth, *dcopy)) return no("a stencil clear of a depth the device does not have");
  }
  if (!n && !dcopy) return no("a framebuffer object clear the device cannot do");
  if (stencil && !device_stencil && dcopy) return no("a stencil clear with a write mask (on the CPU)");
  const float d = clear_depth_ < 0 ? 0 : (clear_depth_ > 1 ? 1 : clear_depth_);
  if (!acc->clear_images(att, n > 0, rgba, depth, d)) return no("the device failed a clear");
  for (uint32_t i = 0; i < n; ++i) {
    if (!copies[i]) continue;
    copies[i]->set_ahead(true);
    copies[i]->cleared = false;
    if (copies[i]->samples > 1) copies[i]->cpu_seen = t.color[i]->version();
  }
  if (dcopy) {
    // (a depth image the device has the only copy of: what the CPU would have, its clears, is remembered for hw_sync_image - after a device draw it is not
    // whole any more)
    const bool was_clears_only = !dcopy->ahead || dcopy->cleared;
    dcopy->set_ahead(true);
    dcopy->cpu_seen = dcopy->samples > 1 ? t.depth->version() : 0;
    if (depth) {
      dcopy->depth_cleared = true;
      dcopy->cleared_value = d;
    }
    if (device_stencil) dcopy->stencil_cleared = clear_stencil_ & 255;
    // (clears only: a clear of all of it, or one on top of clears only - the part it leaves is still what the CPU has or what an earlier clear left)
    const bool whole = depth && (dformat == AccelFormat::Depth || device_stencil);
    // (a layer of an array is not all of the image: its copy is not "clears only", and comes back from the device when the CPU wants it)
    dcopy->cleared = dcopy->layers == 1 && (whole || was_clears_only);
    if (dcopy->layers > 1) dcopy->depth_cleared = false;
  }
  if (stencil && !device_stencil) {      // (a device without the stencil plane: the stencil is the CPU's, but its image's version must not make the device depth look out of date)
    Image& s = *t.stencil;
    const uint32_t wm = swmask_[0] & 255;
    for (uint32_t y = 0; y < s.h; ++y)
      for (uint32_t x = 0; x < s.w; ++x) {
        uint32_t raw[4];
        read_texel(s, x, y, 0, raw);
        raw[1] = (raw[1] & ~wm) | (static_cast<uint32_t>(clear_stencil_) & wm & 255);
        write_texel(s, x, y, 0, raw);
      }
  }
  ++hw_stats_.gpu_clears;
  return true;
}

// A texture sampled with a mipmapped filter: one device image with its levels (from the base level up, as far as they are complete and the device takes them), each
// written up when its pixels changed. Only 8-bit colour images have device mipmaps.
bool GlContext::hw_mip_texture(Texture& t, const SamplerObj& so, uint32_t* handle, AccelSampler* sampler, const char** why) {
  IAccelerator* acc = hw_accelerator();
  const auto no = [why](const char* reason) { *why = reason; return false; };
  if (!acc || !acc->limits().mip_images) return no("a mipmapped texture filter");
  const int32_t base = t.base_level < 0 ? 0 : t.base_level;
  if (base >= static_cast<int32_t>(kMaxLevels) || static_cast<uint64_t>(base) >= t.images.count() || !t.images[static_cast<uint64_t>(base)]) return no("an incomplete texture");
  Image& b = *t.images[static_cast<uint64_t>(base)];
  AccelFormat f;
  if (!hw_format(b, &f, why)) return false;
  if (f != AccelFormat::Rgba8 && f != AccelFormat::Rgba8Srgb) return no("a mipmapped texture of a format the device has no mipmaps of");
  if (b.d != 1 || b.ss != 1 || b.w > 8192 || b.h > 8192) return no("a texture larger than the device takes");
  // the levels: base, base + 1 ... while each is half the one before (texture_complete checked them), up to max_level and the 1 x 1 level
  const int32_t last = t.max_level < base ? base : (t.max_level > static_cast<int32_t>(kMaxLevels) - 1 ? static_cast<int32_t>(kMaxLevels) - 1 : t.max_level);
  uint32_t levels = 1, w = b.w, h = b.h;
  for (int32_t l = base + 1; l <= last && (w > 1 || h > 1); ++l) {
    w = w > 1 ? w / 2 : 1;
    h = h > 1 ? h / 2 : 1;
    if (static_cast<uint64_t>(l) >= t.images.count() || !t.images[static_cast<uint64_t>(l)] || !t.images[static_cast<uint64_t>(l)]->defined()) break;
    ++levels;
  }
  AccelImage* copy = t.hw_mips.get();
  if (!copy || !copy->owner || !copy->owner->same_device(acc) || copy->format != f || copy->w != b.w || copy->h != b.h || copy->levels != levels || t.hw_mip_base != base) {
    t.hw_mips.reset();
    const uint32_t made = acc->create_image(b.w, b.h, f, levels);
    if (!made) return no("the device refused a mipmapped texture");
    t.hw_mips = UniquePointer<AccelImage>::make(a_);
    if (!t.hw_mips) {
      acc->destroy_texture(made);
      return no("out of memory");
    }
    copy = t.hw_mips.get();
    copy->owner = acc;
    copy->handle = made;
    copy->format = f;
    copy->w = b.w;
    copy->h = b.h;
    copy->levels = levels;
    t.hw_mip_base = base;
    for (uint64_t& v : t.hw_mip_versions) v = 0;
  }
  for (uint32_t k = 0; k < levels; ++k) {
    Image& im = *t.images[static_cast<uint64_t>(base) + k];
    hw_sync_image(im);      // (a level the device drew into comes back: the mipmapped copy is made from the pixels)
    const uint64_t v = im.version();
    if (t.hw_mip_versions[k] == v) continue;
    if (im.info != b.info || !acc->write_image(copy->handle, k, im.px.view())) return no("the device refused a mipmapped texture");
    t.hw_mip_versions[k] = v;
  }
  const bool nearest_within = so.min_filter == 0x2700 || so.min_filter == 0x2702;
  const bool linear_mag = so.mag_filter == 0x2601;
  if (nearest_within == linear_mag) return no("different filters within and between levels");      // (the device has one filter for both)
  sampler->linear = linear_mag;
  sampler->mip = so.min_filter == 0x2702 || so.min_filter == 0x2703 ? 2 : 1;
  sampler->min_lod = so.min_lod < 0 ? 0 : so.min_lod;
  sampler->max_lod = so.max_lod;
  sampler->lod_bias = so.lod_bias;
  *handle = copy->handle;
  return true;
}

// A 3D, cube or 2D array texture as the device samples it (AccelLimits::layered_textures): one device texture of layers (Texture::hw_layers) holding the base level,
// each layer written up when its pixels changed. The device's layered textures have one level: a mipmapped filter reads the base level with the filter it has within
// a level. 8-bit colour only.
bool GlContext::hw_layered_texture(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  IAccelerator* acc = hw_accelerator();
  if (!acc || !acc->limits().layered_textures) return no("a 3D, cube or array texture on a device without them");
  const TextureUnit& u = units_[unit];
  const bool cube = ts.dim == shader::kDimCube, volume = ts.dim == shader::kDim3D, ms_array = ts.dim == shader::kDimMultisampledArray;
  const uint32_t name = cube ? u.cube : (volume ? u.tex3d : ms_array ? u.ms2d_array : u.array);
  const uint32_t target = cube ? 0x8513 : (volume ? 0x806F : ms_array ? 0x9102 : 0x8C1A);
  Texture* t = name && name <= objects_->textures.count() ? objects_->textures[name - 1].get() : nullptr;
  const AccelKind kind = cube ? AccelKind::Cube : (volume ? AccelKind::Volume : AccelKind::Array);
  if (!t || t->target != target) {
    if (ts.texel == shader::Base::Float && !ts.shadow && (!t || t->target == 0) && hw_incomplete_texture(kind, handle, why)) return true;
    return no(ts.texel == shader::Base::Float ? "a texture of a kind the device cannot sample" : "an incomplete integer texture");
  }
  if (ms_array) {
    const AccelLimits limits = acc->limits();
    if (!limits.texture_levels || !limits.multisample_textures || !limits.multisample_arrays) return no("a multisampled array texture on a device without multisample loads");
    const SamplerObj so = unit_sampler(u, *t);
    if (t->swizzle[0] != 0x1903 || t->swizzle[1] != 0x1904 || t->swizzle[2] != 0x1905 || t->swizzle[3] != 0x1906) return no("a texture swizzle");
    if (so.compare_mode != 0) return no("a texture comparison");
    bool mipmapped;
    if (!hw_sampler_state(so, sampler, &mipmapped, why)) return false;
    sampler->linear = false;
    bool is_cube;
    if (!texture_complete(*t, so, &is_cube)) return no("an incomplete texture");
    const int32_t base = t->base_level < 0 ? 0 : t->base_level;
    if (base >= static_cast<int32_t>(kMaxLevels) || static_cast<uint64_t>(base) >= t->images.count() || !t->images[static_cast<uint64_t>(base)] || !t->images[static_cast<uint64_t>(base)]->defined())
      return no("an incomplete texture");
    Image& im = *t->images[static_cast<uint64_t>(base)];
    if (im.ss != 2 || im.samples < 2 || im.d < 2 || im.w > 8192 || im.h > 8192) return no("a multisampled array of a shape the device does not have");
    if (im.info->store == Store::Depth || im.info->store == Store::DepthStencil) {
      if (!limits.multisample_depth_textures) return no("a multisampled depth texture on a device without multisample depth loads");
    } else if (im.info->store != Store::U8x4 || im.info->srgb || im.info->is_signed) {
      return no("a multisampled array of a format the device does not have");
    }
    AccelFormat f;
    if (!hw_format(im, &f, why)) return false;
    AccelImage* copy = hw_image(im, f, why);
    if (!copy) return false;
    if (!hw_current(im, *copy)) return no("the device refused an image");
    *handle = copy->handle;
    return true;
  }
  if (acc->limits().texture_levels) {
    // (every level, format and sampler state the device has: hw_sampled_texture)
    const SamplerObj so = unit_sampler(u, *t);
    if (t->swizzle[0] != 0x1903 || t->swizzle[1] != 0x1904 || t->swizzle[2] != 0x1905 || t->swizzle[3] != 0x1906) return no("a texture swizzle");
    if (so.compare_mode != 0) return no("a texture comparison");
    bool mipmapped;
    if (!hw_sampler_state(so, sampler, &mipmapped, why)) return false;
    bool is_cube;
    if (!texture_complete(*t, so, &is_cube)) return ts.texel == shader::Base::Float ? hw_incomplete_texture(kind, handle, why) : no("an incomplete integer texture");
    const int32_t base = t->base_level < 0 ? 0 : t->base_level;
    const Image* b0 = base < static_cast<int32_t>(kMaxLevels) && static_cast<uint64_t>(base) < t->images.count() ? t->images[static_cast<uint64_t>(base)].get() : nullptr;
    if (b0 && (b0->info->store == Store::I32x4 || b0->info->store == Store::U32x4)) sampler->linear = sampler->separate_mag = false, sampler->anisotropy = 1;
    return hw_sampled_texture(*t, ts.dim, (mipmapped || ts.fetch) && !ms_array, handle, why);
  }
  if (ms_array) return no("a multisampled array texture on a device without levels of every texture");
  SamplerObj so;
  if (u.sampler && u.sampler <= objects_->samplers.count() && objects_->samplers[u.sampler - 1]) so = *objects_->samplers[u.sampler - 1];
  else {
    so.min_filter = t->min_filter;
    so.mag_filter = t->mag_filter;
    so.wrap_s = t->wrap_s;
    so.wrap_t = t->wrap_t;
    so.compare_mode = t->compare_mode;
  }
  if (t->swizzle[0] != 0x1903 || t->swizzle[1] != 0x1904 || t->swizzle[2] != 0x1905 || t->swizzle[3] != 0x1906) return no("a texture swizzle");
  if (so.compare_mode != 0) return no("a texture comparison");
  // (the filter within a level: a mipmapped one's NEAREST_MIPMAP_* / LINEAR_MIPMAP_* part)
  const uint32_t within = so.min_filter == 0x2700 || so.min_filter == 0x2702 ? 0x2600 : (so.min_filter == 0x2701 || so.min_filter == 0x2703 ? 0x2601 : so.min_filter);
  if (within != so.mag_filter || (within != 0x2600 && within != 0x2601)) return no("different filters for minification and magnification");
  auto wrap = [](uint32_t mode, bool* repeat, bool* mirror) {
    *repeat = mode == 0x2901 || mode == 0x8370;
    *mirror = mode == 0x8370;
    return mode == 0x2901 || mode == 0x812F || mode == 0x8370;
  };
  if (!wrap(so.wrap_s, &sampler->repeat_s, &sampler->mirror_s) || !wrap(so.wrap_t, &sampler->repeat_t, &sampler->mirror_t)) return no("a texture wrap mode");
  sampler->linear = within == 0x2601;
  sampler->mip = 0;
  SamplerObj base_only = so;
  base_only.min_filter = within;
  bool is_cube;
  if (!texture_complete(*t, base_only, &is_cube)) return no("an incomplete texture");
  const int32_t base = t->base_level < 0 ? 0 : t->base_level;
  if (base >= static_cast<int32_t>(kMaxLevels)) return no("an incomplete texture");
  const uint32_t faces = cube ? 6 : 1;
  Image* images[6] = {};
  for (uint32_t f = 0; f < faces; ++f) {
    const uint64_t at = uint64_t{f} * kMaxLevels + static_cast<uint32_t>(base);
    if (at >= t->images.count() || !t->images[at] || !t->images[at]->defined()) return no("an incomplete texture");
    images[f] = t->images[at].get();
    const Image& im = *images[f];
    if (im.info->store != Store::U8x4 || im.info->srgb || im.info->is_signed || im.ss != 1) return no("a 3D, cube or array texture of a format the device has not");
    if (im.w > 8192 || im.h > 8192) return no("a texture larger than the device takes");
  }
  const Image& b = *images[0];
  const uint32_t layers = cube ? 6 : b.d;
  if (layers == 0 || layers > 256 || (!cube && b.d < 1)) return no("a texture of more layers than the device takes");
  AccelImage* copy = t->hw_layers.get();
  if (!copy || !copy->owner || !copy->owner->same_device(acc) || copy->w != b.w || copy->h != b.h || copy->levels != layers || t->hw_layer_kind != ts.dim) {
    t->hw_layers.reset();
    const uint32_t made = acc->create_layered(b.w, b.h, layers, cube ? AccelKind::Cube : (volume ? AccelKind::Volume : AccelKind::Array));
    if (!made) return no("the device refused a 3D, cube or array texture");
    t->hw_layers = UniquePointer<AccelImage>::make(a_);
    if (!t->hw_layers) {
      acc->destroy_texture(made);
      return no("out of memory");
    }
    copy = t->hw_layers.get();
    copy->owner = acc;
    copy->handle = made;
    copy->w = b.w;
    copy->h = b.h;
    copy->levels = layers;      // (here: the layers)
    t->hw_layer_kind = ts.dim;
    for (uint64_t& v : t->hw_layer_versions) v = 0;
  }
  const uint64_t layer_bytes = uint64_t{b.w} * b.h * 4;
  for (uint32_t f = 0; f < faces; ++f) {
    Image& im = *images[f];
    hw_sync_image(im);      // (a face a framebuffer object drew into comes back first)
    const uint64_t v = im.version();
    if (t->hw_layer_versions[f] == v) continue;
    if (im.w != b.w || im.h != b.h) return no("an incomplete texture");
    const ConstByteView px = im.px.view();
    const uint32_t slices = cube ? 1 : layers;
    if (px.size() != layer_bytes * slices) return no("an incomplete texture");
    for (uint32_t k = 0; k < slices; ++k)
      if (!acc->write_layer(copy->handle, cube ? f : k, px.subview(k * layer_bytes, layer_bytes))) return no("the device refused a 3D, cube or array texture");
    t->hw_layer_versions[f] = v;
  }
  *handle = copy->handle;
  return true;
}

SamplerObj GlContext::unit_sampler(const TextureUnit& u, const Texture& t) const {
  if (u.sampler && u.sampler <= objects_->samplers.count() && objects_->samplers[u.sampler - 1]) return *objects_->samplers[u.sampler - 1];
  SamplerObj so;
  so.min_filter = t.min_filter;
  so.mag_filter = t.mag_filter;
  so.wrap_s = t.wrap_s;
  so.wrap_t = t.wrap_t;
  so.wrap_r = t.wrap_r;
  so.compare_mode = t.compare_mode;
  so.compare_func = t.compare_func;
  so.min_lod = t.min_lod;
  so.max_lod = t.max_lod;
  so.lod_bias = t.lod_bias;
  so.anisotropy = t.anisotropy;
  for (uint32_t k = 0; k < 4; ++k) so.border[k] = t.border_color[k];
  return so;
}

bool GlContext::hw_sampler_state(const SamplerObj& so, AccelSampler* sampler, bool* mipmapped, const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  IAccelerator* acc = hw_accelerator();
  if (!acc) return no("no accelerator");
  const AccelLimits l = acc->limits();
  const uint32_t minf = so.min_filter, magf = so.mag_filter;
  *mipmapped = minf >= 0x2700 && minf <= 0x2703;
  if ((minf != 0x2600 && minf != 0x2601 && !*mipmapped) || (magf != 0x2600 && magf != 0x2601)) return no("a texture filter");
  // (the filter within a level: a mipmapped one's NEAREST_MIPMAP_* / LINEAR_MIPMAP_* part; magnification's when it differs, with the device's sampler state)
  const bool within_linear = minf == 0x2601 || minf == 0x2701 || minf == 0x2703, mag_linear = magf == 0x2601;
  sampler->linear = within_linear;
  sampler->separate_mag = false;
  if (mag_linear != within_linear) {
    if (!l.sampler_state) return no("different filters for minification and magnification");
    sampler->separate_mag = true;
    sampler->mag_linear = mag_linear;
  }
  sampler->mip = !*mipmapped ? 0 : (minf == 0x2702 || minf == 0x2703 ? 2 : 1);
  // Wrap modes: REPEAT, MIRRORED_REPEAT and CLAMP_TO_EDGE on any device; CLAMP_TO_BORDER and MIRROR_CLAMP_TO_EDGE with its sampler state; GL_CLAMP (compatibility)
  // where no filter reaches past the edge texel - nearest filters -, where it is CLAMP_TO_EDGE.
  bool any_border = false;
  const auto axis = [&](uint32_t mode, bool* repeat, bool* mirror, bool* border, bool* once) {
    *repeat = mode == 0x2901 || mode == 0x8370;
    *mirror = mode == 0x8370;
    *border = *once = false;
    switch (mode) {
      case 0x2901: case 0x8370: case 0x812F: return true;
      case 0x812D: any_border = *border = true; return l.sampler_state;
      case 0x8742: *once = true; return l.sampler_state;
      case 0x2900: return !within_linear && !mag_linear;
      default: return false;
    }
  };
  if (!axis(so.wrap_s, &sampler->repeat_s, &sampler->mirror_s, &sampler->border_s, &sampler->mirror_once_s) ||
      !axis(so.wrap_t, &sampler->repeat_t, &sampler->mirror_t, &sampler->border_t, &sampler->mirror_once_t))
    return no("a texture wrap mode");
  for (uint32_t k = 0; k < 4; ++k) sampler->border[k] = any_border ? so.border[k] : 0.0f;
  sampler->anisotropy = 1;
  if (so.anisotropy > 1 && l.max_anisotropy > 1) {
    const float a = so.anisotropy > static_cast<float>(l.max_anisotropy) ? static_cast<float>(l.max_anisotropy) : so.anisotropy;
    sampler->anisotropy = static_cast<uint8_t>(a);
  }
  sampler->min_lod = so.min_lod < 0 ? 0 : so.min_lod;
  sampler->max_lod = so.max_lod;
  sampler->lod_bias = so.lod_bias;
  return true;
}

AccelBlocks GlContext::hw_blocks_of(Image& im) const {
  const IAccelerator* acc = hw_accelerator();
  if (!acc || !im.codec || !im.blocks_current()) return AccelBlocks::None;
  const bool srgb = im.info && im.info->srgb;
  AccelBlocks b = AccelBlocks::None;
  switch (im.codec->codec) {
    case Codec::Bc1Rgb:
    case Codec::Bc1Rgba: b = srgb ? AccelBlocks::Bc1Srgb : AccelBlocks::Bc1; break;
    case Codec::Bc2: b = srgb ? AccelBlocks::Bc2Srgb : AccelBlocks::Bc2; break;
    case Codec::Bc3: b = srgb ? AccelBlocks::Bc3Srgb : AccelBlocks::Bc3; break;
    case Codec::Bc4U: b = AccelBlocks::Bc4U; break;
    case Codec::Bc4S: b = AccelBlocks::Bc4S; break;
    case Codec::Bc5U: b = AccelBlocks::Bc5U; break;
    case Codec::Bc5S: b = AccelBlocks::Bc5S; break;
    case Codec::Bc6U: b = AccelBlocks::Bc6U; break;
    case Codec::Bc6S: b = AccelBlocks::Bc6S; break;
    case Codec::Bc7: b = srgb ? AccelBlocks::Bc7Srgb : AccelBlocks::Bc7; break;
    default: return AccelBlocks::None;      // (ETC, EAC, ASTC: decoded)
  }
  if (!acc->takes_blocks(b)) return AccelBlocks::None;
  if (im.codec->codec == Codec::Bc1Rgb) {
    // (a block of three colours - colour 0 <= colour 1 - whose texel has index 3: GL's RGB DXT1 reads it as opaque black, the device's BC1 as transparent black)
    const uint64_t version = im.version();
    if (im.hw_bc1_version != version) {
      bool opaque = true;
      const ConstByteView blocks = im.blocks.view();
      for (uint64_t at = 0; at + 8 <= blocks.size() && opaque; at += 8) {
        const uint32_t c0 = blocks[at] | uint32_t{blocks[at + 1]} << 8, c1 = blocks[at + 2] | uint32_t{blocks[at + 3]} << 8;
        if (c0 > c1) continue;
        for (uint64_t k = 4; k < 8; ++k) {
          const uint8_t v = blocks[at + k];
          opaque = opaque && !((v & 3) == 3 || ((v >> 2) & 3) == 3 || ((v >> 4) & 3) == 3 || ((v >> 6) & 3) == 3);
        }
      }
      im.hw_bc1_version = version;
      im.hw_bc1_opaque = opaque;
    }
    if (!im.hw_bc1_opaque) return AccelBlocks::None;
  }
  return b;
}

bool GlContext::hw_incomplete_texture(AccelKind kind, uint32_t* handle, const char** why) {
  IAccelerator* acc = hw_accelerator();
  if (!acc || !acc->limits().texture_levels) {
    *why = "an incomplete texture";
    return false;
  }
  if (!hw_incomplete_owner_ || !hw_incomplete_owner_->same_device(acc)) {
    if (hw_incomplete_owner_)
      for (uint32_t& h : hw_incomplete_)
        if (h) hw_incomplete_owner_->destroy_texture(h);
    for (uint32_t& h : hw_incomplete_) h = 0;
    hw_incomplete_owner_ = acc;
  } else {
    hw_incomplete_owner_ = acc;
  }
  uint32_t& h = hw_incomplete_[static_cast<uint32_t>(kind) & 3];
  if (!h) {
    AccelTextureDesc d;
    d.w = d.h = 1;
    d.kind = kind;
    d.layers = kind == AccelKind::Cube ? 6 : 1;
    h = acc->create_texture_levels(d);
    const uint8_t black[4] = {0, 0, 0, 255};
    bool ok = h != 0;
    for (uint32_t layer = 0; ok && layer < d.layers; ++layer) ok = acc->write_level(h, 0, layer, ConstByteView(black, 4));
    if (!ok) {
      if (h) acc->destroy_texture(h);
      h = 0;
      *why = "an incomplete texture";
      return false;
    }
  }
  *handle = h;
  return true;
}

bool GlContext::hw_sampled_texture(Texture& t, uint8_t dim, bool mipmapped, uint32_t* handle, const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  IAccelerator* acc = hw_accelerator();
  if (!acc || !acc->limits().texture_levels) return no("a mipmapped texture filter");
  const AccelLimits l = acc->limits();
  const bool cube = dim == shader::kDimCube, volume = dim == shader::kDim3D, array = dim == shader::kDim2DArray || dim == shader::kDimMultisampledArray;
  const AccelKind kind = cube ? AccelKind::Cube : volume ? AccelKind::Volume : array ? AccelKind::Array : AccelKind::Plain;
  const uint32_t faces = cube ? 6 : 1;
  const int32_t base = t.base_level < 0 ? 0 : t.base_level;
  if (base >= static_cast<int32_t>(kMaxLevels)) return no("an incomplete texture");
  auto image_at = [&](uint32_t face, uint32_t level) -> Image* {
    const uint64_t at = uint64_t{face} * kMaxLevels + static_cast<uint32_t>(base) + level;
    return static_cast<uint32_t>(base) + level < kMaxLevels && at < t.images.count() && t.images[at] && t.images[at]->defined() ? t.images[at].get() : nullptr;
  };
  Image* b = image_at(0, 0);
  if (!b) return no("an incomplete texture");
  if (b->ss != 1) return no("a layered or multisampled texture");
  if (b->w > 8192 || b->h > 8192) return no("a texture larger than the device takes");
  if (cube && b->w != b->h) return no("an incomplete texture");
  const uint32_t layers = cube ? 6 : (volume || array ? b->d : 1);
  if (layers == 0 || layers > 2048) return no("a texture of more layers than the device takes");
  // the levels: base, base + 1 ... while each is half the one before (texture_complete checked them), up to max_level and the 1 x 1 level
  uint32_t levels = 1;
  if (mipmapped) {
    const int32_t last = t.max_level < base ? base : (t.max_level > static_cast<int32_t>(kMaxLevels) - 1 ? static_cast<int32_t>(kMaxLevels) - 1 : t.max_level);
    uint32_t w = b->w, h = b->h, d = b->d;
    for (int32_t lv = base + 1; lv <= last && (w > 1 || h > 1 || (volume && d > 1)); ++lv) {
      w = w > 1 ? w / 2 : 1;
      h = h > 1 ? h / 2 : 1;
      if (volume) d = d > 1 ? d / 2 : 1;
      bool all = true;
      for (uint32_t f = 0; f < faces && all; ++f) {
        const Image* im = image_at(f, levels);
        all = im && im->w == w && im->h == h && im->d == d && im->info == b->info;
      }
      if (!all) break;
      ++levels;
    }
  }
  for (uint32_t f = 0; f < faces; ++f) {
    const Image* im = image_at(f, 0);
    if (!im || im->info != b->info || im->ss != 1 || im->w != b->w || im->h != b->h || im->d != b->d) return no("an incomplete texture");
  }
  // Blocks as they are where every image has them and the device takes them, else the decoded texels.
  AccelBlocks blocks = hw_blocks_of(*b);
  for (uint32_t f = 0; f < faces && blocks != AccelBlocks::None; ++f)
    for (uint32_t k = 0; k < levels && blocks != AccelBlocks::None; ++k)
      if (hw_blocks_of(*image_at(f, k)) != blocks) blocks = AccelBlocks::None;
  AccelFormat format = AccelFormat::Rgba8;
  if (blocks == AccelBlocks::None && !hw_accel_format(*b->info, l, false, &format)) return no("a texture format the device cannot sample");
  AccelImage* copy = t.hw_mips.get();
  if (!copy || !copy->owner || !copy->owner->same_device(acc) || copy->format != format || copy->blocks != blocks || copy->kind != kind || copy->w != b->w || copy->h != b->h || copy->levels != levels ||
      copy->layers != layers || t.hw_mip_base != base) {
    t.hw_mips.reset();
    AccelTextureDesc d;
    d.w = b->w;
    d.h = b->h;
    d.layers = layers;
    d.levels = levels;
    d.kind = kind;
    d.format = format;
    d.blocks = blocks;
    const uint32_t made = acc->create_texture_levels(d);
    if (!made) return no("the device refused a texture");
    t.hw_mips = UniquePointer<AccelImage>::make(a_);
    if (!t.hw_mips) {
      acc->destroy_texture(made);
      return no("out of memory");
    }
    copy = t.hw_mips.get();
    copy->owner = acc;
    copy->handle = made;
    copy->format = format;
    copy->blocks = blocks;
    copy->kind = kind;
    copy->w = b->w;
    copy->h = b->h;
    copy->levels = levels;
    copy->layers = layers;
    t.hw_mip_base = base;
    for (uint64_t& v : t.hw_mip_versions) v = 0;
  }
  for (uint32_t f = 0; f < faces; ++f)
    for (uint32_t k = 0; k < levels; ++k) {
      Image& im = *image_at(f, k);
      if (blocks == AccelBlocks::None) hw_sync_image(im);      // (the pixels: a level the device drew into comes back, a compressed one is decoded)
      const uint64_t v = im.version();
      uint64_t& seen = t.hw_mip_versions[uint64_t{f} * kMaxLevels + k];
      if (seen == v) continue;
      // (a cube's face is its layer; a volume's or an array's slices are its layers, of this level)
      const uint32_t slices = cube ? 1 : (volume || array ? im.d : 1);
      const uint64_t slice_bytes = blocks != AccelBlocks::None ? compressed_size(*im.codec, im.w, im.h, 1) : uint64_t{im.w} * im.h * texel_bytes(im.info->store);
      const ConstByteView data = blocks != AccelBlocks::None ? im.blocks.view() : im.px.view();
      if (data.size() != slice_bytes * slices) return no("an incomplete texture");
      for (uint32_t z = 0; z < slices; ++z)
        if (!acc->write_level(copy->handle, k, cube ? f : z, data.subview(z * slice_bytes, slice_bytes))) return no("the device refused a texture");
      seen = v;
    }
  *handle = copy->handle;
  return true;
}

// The texture bound to `unit` as the device can read sampler `ts`: a 2D (or 1D, rectangle) texture with a filter and wrap mode the device has. Its image goes to the
// device as its copy there (Image::hw), which is what a framebuffer object drew into when it did (no CPU copy then); a mipmapped filter takes the texture's levels
// (hw_mip_texture). A shadow sampler reads depth (a depth image the device drew into, or the CPU's depth sent as floats in R) with nearest filtering; the shader
// filters and compares, by `params`: the sampler's four CONST rows, see TgsiSampler. False: the CPU samples it.
// A depth array a shadow sampler reads (sampler2DArrayShadow: the shadow maps of a cascade): the device's copy of the array - the one its layers were drawn
// into, or the CPU's depth written up -, sampled as a 2D array with the depth in R; the comparison and its filtering are the shader's (params, as hw_texture).
bool GlContext::hw_shadow_array(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  IAccelerator* acc = hw_accelerator();
  if (!acc || !acc->limits().layered_depth) return no("a depth array texture on a device that cannot sample one");
  const TextureUnit& u = units_[unit];
  Texture* t = u.array && u.array <= objects_->textures.count() ? objects_->textures[u.array - 1].get() : nullptr;
  if (!t || t->target != 0x8C1A) return no("a texture of a kind the device cannot sample");
  const SamplerObj so = unit_sampler(u, *t);
  if (t->swizzle[0] != 0x1903 || t->swizzle[1] != 0x1904 || t->swizzle[2] != 0x1905 || t->swizzle[3] != 0x1906) return no("a texture swizzle");
  bool mipmapped;
  if (!hw_sampler_state(so, sampler, &mipmapped, why)) return false;
  const bool linear = so.min_filter == 0x2601 && so.mag_filter == 0x2601;
  sampler->linear = sampler->separate_mag = false;      // (the filtering is the shader's: the device reads the nearest texel)
  sampler->mip = 0;
  bool cube;
  if (!texture_complete(*t, so, &cube) || t->images.count() == 0) return no("an incomplete texture");
  const int32_t base = t->base_level < 0 ? 0 : t->base_level;
  if (static_cast<uint64_t>(base) >= t->images.count() || !t->images[static_cast<uint64_t>(base)] || !t->images[static_cast<uint64_t>(base)]->defined()) return no("an incomplete texture");
  Image& im = *t->images[static_cast<uint64_t>(base)];
  if (im.info->store != Store::Depth) return no("a shadow sampler of a texture that is not a depth array the device takes");
  // (one layer would be a plain image on the device, which an array sampler cannot read)
  if (im.d < 2 || im.ss != 1) return no("a depth array of one layer, or a multisampled one");
  if (ts.params >= 0) {
    for (uint32_t i = 0; i < 16; ++i) params[i] = 0;
    const uint32_t bits = so.compare_func >= 0x0200 && so.compare_func <= 0x0207 ? so.compare_func - 0x0200 : 3;      // (as hw_texture's rows)
    params[0] = bits & 1 ? 1.0f : 0.0f;
    params[1] = bits & 2 ? 1.0f : 0.0f;
    params[2] = bits & 4 ? 1.0f : 0.0f;
    params[3] = linear || (mipmapped && so.mag_filter == 0x2601) ? 1.0f : 0.0f;
    params[4] = static_cast<float>(im.w);
    params[5] = static_cast<float>(im.h);
    params[6] = 1.0f / static_cast<float>(im.w);
    params[7] = 1.0f / static_cast<float>(im.h);
    params[8] = params[9] = params[10] = params[15] = 1.0f;      // (rows 2 and 3: luminance, which only the legacy lookups read)
  }
  AccelImage* copy = hw_image(im, AccelFormat::Depth, why);
  if (!copy) return false;
  if (!hw_current(im, *copy)) return no("the device refused the texture");
  *handle = copy->handle;
  return true;
}

bool GlContext::hw_texture(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  // (a larger texture than the device can make is refused, and the draw is then the CPU's; the cost of a large one is its upload once, far less than drawing with it
  // on the CPU: Unigine Heaven's 2048-wide loading picture took 4 s a frame there)
  constexpr uint32_t kMaxSide = 8192;
  if (unit >= kMaxTextureUnits) return no("a texture unit past the last");
  if (ts.dim == shader::kDimBuffer) return no("a buffer texture");
  if (ts.dim == shader::kDim2DArray && ts.shadow) return hw_shadow_array(ts, unit, handle, sampler, params, why);
  if (ts.dim == shader::kDim3D || ts.dim == shader::kDimCube || ts.dim == shader::kDim2DArray || ts.dim == shader::kDimMultisampledArray)
    return hw_layered_texture(ts, unit, handle, sampler, why);
  const TextureUnit& u = units_[unit];
  const bool multisampled = ts.dim == shader::kDimMultisampled;      // (a 2D multisampled texture on the device, read by TXF of a sample)
  const uint32_t name = ts.dim == shader::kDim1D ? u.tex1d : (ts.dim == shader::kDimRect ? u.rect : multisampled ? u.ms2d : u.tex2d);
  const uint32_t target = ts.dim == shader::kDim1D ? 0x0DE0 : (ts.dim == shader::kDimRect ? 0x84F5 : multisampled ? 0x9100 : 0x0DE1);
  Texture* t = name && name <= objects_->textures.count() ? objects_->textures[name - 1].get() : nullptr;      // (no hw_sync_texture: the device reads its copies)
  if (!t || t->target != target) {
    // (no texture of the kind bound, or one never bound to a target: GL samples an incomplete texture, (0, 0, 0, 1))
    if (ts.texel == shader::Base::Float && !ts.shadow && (!t || t->target == 0) && hw_incomplete_texture(AccelKind::Plain, handle, why)) return true;
    return no(ts.texel == shader::Base::Float ? "a texture of a kind the device cannot sample" : "an incomplete integer texture");
  }
  const SamplerObj so = unit_sampler(u, *t);
  if (t->swizzle[0] != 0x1903 || t->swizzle[1] != 0x1904 || t->swizzle[2] != 0x1905 || t->swizzle[3] != 0x1906) return no("a texture swizzle");
  bool mipmapped;
  if (!hw_sampler_state(so, sampler, &mipmapped, why)) return false;
  if (!ts.shadow && so.compare_mode != 0) return no("a texture comparison");      // (a comparison through a sampler that is not a shadow one: the CPU's)
  if (ts.dim == shader::kDim1D) {
    sampler->repeat_t = true;
    sampler->mirror_t = sampler->border_t = sampler->mirror_once_t = false;
  }
  // (a shadow sampler's filtering is the shader's - params row 0 -: the device reads the nearest texel)
  const bool linear = so.min_filter == 0x2601 && so.mag_filter == 0x2601;
  if (ts.shadow) sampler->linear = sampler->separate_mag = false;
  bool cube;
  if (!texture_complete(*t, so, &cube) || t->images.count() == 0) {
    if (ts.texel == shader::Base::Float && !ts.shadow && hw_incomplete_texture(AccelKind::Plain, handle, why)) return true;
    return no(ts.texel == shader::Base::Float ? "an incomplete texture" : "an incomplete integer texture");
  }
  const int32_t base = t->base_level < 0 ? 0 : t->base_level;
  if (static_cast<uint64_t>(base) >= t->images.count() || !t->images[static_cast<uint64_t>(base)] || !t->images[static_cast<uint64_t>(base)]->defined()) return no("an incomplete texture");
  Image& im = *t->images[static_cast<uint64_t>(base)];
  if (im.w > kMaxSide || im.h > kMaxSide) return no("a texture larger than the device takes");
  const bool ms_image = im.samples > 1;
  if (im.d != 1 || (!ms_image && im.ss != 1) || (ms_image && (!multisampled || im.ss != 2)))
    return no("a layered or multisampled texture");
  const bool integer_image = im.info->store == Store::I32x4 || im.info->store == Store::U32x4;
  if (integer_image) sampler->linear = sampler->separate_mag = false, sampler->anisotropy = 1, sampler->mip = 0;
  IAccelerator* acc = hw_accelerator();
  if (!acc) return no("no accelerator");
  if (ms_image && (!acc->limits().multisample_textures || acc->limits().multisample < im.samples)) return no("a multisampled texture on a device without multisample loads");
  if (ms_image && (im.info->store == Store::Depth || im.info->store == Store::DepthStencil) && !acc->limits().multisample_depth_textures) return no("a multisampled depth texture on a device without multisample depth loads");
  if (ts.params >= 0) {
    for (uint32_t i = 0; i < 16; ++i) params[i] = 0;
    // row 0: the weights of reference < depth, ==, > (GL_TEXTURE_COMPARE_FUNC less the value of GL_NEVER is those three bits: LESS 1, EQUAL 2, LEQUAL 3 ... ALWAYS 7),
    // and linear filtering
    const uint32_t bits = so.compare_func >= 0x0200 && so.compare_func <= 0x0207 ? so.compare_func - 0x0200 : 3;
    params[0] = bits & 1 ? 1.0f : 0.0f;
    params[1] = bits & 2 ? 1.0f : 0.0f;
    params[2] = bits & 4 ? 1.0f : 0.0f;
    params[3] = linear || (mipmapped && so.mag_filter == 0x2601) ? 1.0f : 0.0f;
    // row 1: the size
    const uint32_t lw = im.w / im.ss, lh = im.h / im.ss;
    params[4] = static_cast<float>(lw);
    params[5] = static_cast<float>(lh);
    params[6] = 1.0f / static_cast<float>(lw);
    params[7] = 1.0f / static_cast<float>(lh);
    // rows 2 and 3: shadow1D / shadow2D's vec4 = r * row 2 + row 3 (GL_DEPTH_TEXTURE_MODE)
    const float m[4][8] = {{1, 1, 1, 0, 0, 0, 0, 1}, {1, 1, 1, 1, 0, 0, 0, 0}, {0, 0, 0, 1, 0, 0, 0, 0}, {1, 0, 0, 0, 0, 0, 0, 1}};
    const uint32_t mode = t->depth_mode == 0x8049 ? 1 : (t->depth_mode == 0x1906 ? 2 : (t->depth_mode == 0x1903 ? 3 : 0));
    for (uint32_t i = 0; i < 8; ++i) params[8 + i] = m[mode][i];
  }
  const bool depth_image = im.info->store == Store::Depth || im.info->store == Store::DepthStencil;
  if (!ts.shadow && !depth_image && acc->limits().image_colors == 0) {
    // (a device without images: a texture of 8-bit texels, sent again when they changed - the cache compares them)
    if (mipmapped) return no("a mipmapped texture filter");
    if (im.info->store != Store::U8x4 || im.info->srgb || im.info->is_signed) return no("a texture format the device cannot sample");
    if (sampler->mirror_s || sampler->mirror_t) return no("a texture wrap mode");
    hw_sync_image(im);
    hw_texture_unkept_ = true;
    *handle = hw_textures_.get(*acc, name, im.w, im.h, im.px.view());
    return *handle != 0 || no("the device refused the texture");
  }
  if (!ts.shadow && !depth_image) {
    // (its levels, or its blocks, as one device texture - unless a framebuffer object drew into its base level, whose device copy is then read as it is)
    // (texelFetch reads any level: all of them go to the device; a multisampled texture has one)
    const bool all_levels = (mipmapped || ts.fetch) && !multisampled;
    if (!(im.hw && im.hw->ahead) && acc->limits().texture_levels && (all_levels || im.codec)) return hw_sampled_texture(*t, ts.dim, all_levels, handle, why);
    if (ts.fetch && !multisampled && !(im.hw && im.hw->ahead)) return no("a texel fetch on a device without levels of every texture");
    if (mipmapped && !(im.hw && im.hw->ahead)) return hw_mip_texture(*t, so, handle, sampler, why);
    // (a mipmapped filter on a texture the device drew into: its level 0 alone, which is what a framebuffer's picture sampled at its own size reads)
    if (mipmapped) {
      const bool nearest_within = so.min_filter == 0x2700 || so.min_filter == 0x2702;
      sampler->linear = !nearest_within;
    }
    AccelFormat f;
    if (!hw_format(im, &f, why)) return false;
    AccelImage* copy = hw_image(im, f, why);
    if (!copy) return false;
    if (!hw_current(im, *copy)) return no("the device refused the texture");
    *handle = copy->handle;
    return true;
  }
  if (!depth_image) return no("a shadow sampler of a colour texture");
  // A depth texture: its copy the device drew into, if it can sample that; else the CPU's depth as floats in R.
  sampler->linear = false;
  sampler->mip = 0;
  if (im.hw && (im.hw->format == AccelFormat::Depth || im.hw->format == AccelFormat::DepthStencil) && im.hw->owner && im.hw->owner->same_device(acc) && acc->limits().sampled_depth &&
      (im.hw->ahead || im.hw->synced == im.version())) {
    *handle = im.hw->handle;
    return true;
  }
  if (!acc->limits().float_textures) return no("a depth texture the device cannot sample");
  if (im.hw && im.hw->ahead) hw_sync_image(im);
  ByteBuffer floats(a_);
  for (uint32_t y = 0; y < im.h; ++y)
    for (uint32_t x = 0; x < im.w; ++x) {
      uint32_t raw[4];
      read_texel(im, x, y, 0, raw);
      if (!floats.put32(raw[0]) || !floats.put32(0) || !floats.put32(0) || !floats.put32(f2u(1.0f))) return no("out of memory");
    }
  hw_texture_unkept_ = true;
  *handle = hw_textures_.get(*acc, name, im.w, im.h, floats.view(), true);
  return *handle != 0 || no("the device refused the texture");
}

// The plan of a program's CONST rows (ProgramObj::hw_const_runs) for its translation, and the rows themselves, zeroed. False without memory.
bool GlContext::hw_plan_constants(ProgramObj& p) {
  const TgsiProgram& t = *p.tgsi;
  p.hw_const_runs.clear();
  p.hw_constants.clear();
  if (!p.hw_constants.put_zeros(uint64_t{t.const_rows} * 16)) [[unlikely]] return false;
  for (uint64_t k = 0; k < t.constants.count(); ++k) {
    const TgsiConstant& c = t.constants[k];
    if (c.row >= t.const_rows) continue;
    ProgramObj::HwConstRun run;
    run.single = static_cast<int32_t>(k);
    if (c.stage != kTgsiClipPlanes && c.stage != kTgsiPatchLevels && c.stage != kTgsiAlphaRef && c.stage != kTgsiPolygonStipple && c.stage != kTgsiStippleScale) {
      if (c.stage >= 5 || (c.stage >= 2 && !p.extra[c.stage - 2])) continue;      // (rows the draw writes itself - a sampler's -, or of a stage the program has not)
      const List<uint32_t>& shared = c.stage == 0 ? p.vs_shared : (c.stage == 1 ? p.fs_shared : p.extra[c.stage - 2]->shared);
      const uint32_t comps = c.comps < 4 ? c.comps : 4u;
      if (c.convert == kTgsiAsIs && comps != 0 && c.slot <= shared.count() && comps <= shared.count() - c.slot) {
        // (taken as it is: after the stretch before it, when that ends where this one begins - in the words and in the rows)
        ProgramObj::HwConstRun* last = p.hw_const_runs.count() ? &p.hw_const_runs[p.hw_const_runs.count() - 1] : nullptr;
        if (last && last->single < 0 && last->stage == c.stage && (last->words & 3) == 0 && last->slot + last->words == c.slot && last->at + last->words * 4 == uint32_t{c.row} * 16) {
          last->words += comps;
          continue;
        }
        run.single = -1;
        run.stage = c.stage;
        run.slot = c.slot;
        run.at = uint32_t{c.row} * 16;
        run.words = comps;
      }
    }
    if (!p.hw_const_runs.push_back(run)) [[unlikely]] return false;
  }
  p.hw_const_planned = true;
  return true;
}

bool GlContext::hw_texture_kept(const TgsiSampler& ts, uint32_t unit, uint32_t* handle, AccelSampler* sampler, float params[16], const char** why) {
  if (!hw_textures_followed_ || unit >= kMaxTextureUnits) return hw_texture(ts, unit, handle, sampler, params, why);
  if (ts.dim == shader::kDimBuffer) { *why = "a buffer texture"; return false; }
  // (the texture the sampler reads: the unit's of its kind, as hw_texture and the functions it goes to take it)
  const TextureUnit& u = units_[unit];
  uint32_t name;
  switch (ts.dim) {
    case shader::kDimCube: name = u.cube; break;
    case shader::kDim3D: name = u.tex3d; break;
    case shader::kDim2DArray: name = u.array; break;
    case shader::kDimMultisampledArray: name = u.ms2d_array; break;
    case shader::kDim1D: name = u.tex1d; break;
    case shader::kDimRect: name = u.rect; break;
    case shader::kDimMultisampled: name = u.ms2d; break;
    default: name = u.tex2d; break;
  }
  Texture* t = name && name <= objects_->textures.count() ? objects_->textures[name - 1].get() : nullptr;
  if (!t || t->target == 0) return hw_texture(ts, unit, handle, sampler, params, why);
  const uint64_t now = hw_textures_time();
  const IAccelerator* acc = hw_accelerator();
  const bool with_params = ts.params >= 0;
  for (const Texture::HwResolved& r : t->hw_resolved) {
    if (r.time != now || r.accelerator != acc || r.sampler_object != u.sampler || r.dim != ts.dim || r.shadow != ts.shadow || r.fetch != ts.fetch || r.with_params != with_params) continue;
    *handle = r.handle;
    *sampler = r.sampler;
    if (with_params)
      for (uint32_t i = 0; i < 16; ++i) params[i] = r.params[i];
    return true;
  }
  hw_texture_unkept_ = false;
  if (!hw_texture(ts, unit, handle, sampler, params, why)) return false;
  // (kept as of the time after the lookup: making or writing the device's copy is itself a change - of other textures' answers, not of this one)
  if (hw_texture_unkept_) return true;
  Texture::HwResolved& r = t->hw_resolved[t->hw_resolved_next++ & 1];
  r.time = hw_textures_time();
  r.accelerator = acc;
  r.sampler_object = u.sampler;
  r.dim = ts.dim;
  r.shadow = ts.shadow;
  r.fetch = ts.fetch;
  r.with_params = with_params;
  r.handle = *handle;
  r.sampler = *sampler;
  if (with_params)
    for (uint32_t i = 0; i < 16; ++i) r.params[i] = params[i];
  return true;
}

bool GlContext::hw_texel_buffer(const TgsiSampler& ts, uint32_t unit, AccelTexelBuffer* out, AccelSampler* sampler, float params[16], const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  if (unit >= kMaxTextureUnits) return no("a texture unit past the last");
  Texture* t = texture_at(units_[unit].buffer);
  if (!t || t->target != 0x8C2A || !t->buffer) return no("an incomplete buffer texture");
  Buffer* b = buffer_at(t->buffer);
  if (!b) return no("an incomplete buffer texture");
  const graphics::TexelFormat format = buffer_texel_format(t->buffer_format);
  const uint32_t bytes = graphics::texel_bytes(format);
  if (!graphics::texel_format_valid(format) || !bytes) return no("a buffer texture format the device cannot take");
  IAccelerator* acc = hw_accelerator();
  if (!acc) return no("no accelerator");
  if (!acc->limits().texel_buffers) return no("a buffer texture on a device without them");
  const uint64_t size = b->data.size();
  if (t->buffer_offset % bytes || t->buffer_offset > size) return no("a buffer texture range the device cannot take");
  const uint64_t count = (size - t->buffer_offset) / bytes;
  if (!count || count > 0xFFFFFFFFu) return no("a buffer texture range the device cannot take");
  uint32_t handle = 0;
  if (!hw_buffer(*b, *acc, kAccelBufferTexelBuffer, &handle)) return no("a buffer texture the device cannot make");
  *sampler = AccelSampler();
  sampler->linear = sampler->repeat_s = sampler->repeat_t = false;
  sampler->mip = 0;
  if (ts.params >= 0) {
    for (uint32_t i = 0; i < 16; ++i) params[i] = 0;
    params[4] = static_cast<float>(count);
  }
  out->buffer = handle;
  out->offset = t->buffer_offset;
  out->elements = static_cast<uint32_t>(count);
  out->format = static_cast<uint32_t>(format);
  return true;
}

void GlContext::hw_release_buffers() {
  for (const UniquePointer<Buffer>& b : objects_->buffers)
    if (b) b->release_hw();
}

void GlContext::set_accelerator(IAccelerator* acc) {
  if (acc == bound_accel_) return;
  hw_drop();
  bound_accel_ = acc;
}

void GlContext::set_default_surface_target(IAccelerator* owner, uint32_t target) {
  if (owner == hw_surface_owner_ && target == hw_surface_target_) return;
  const bool borrowed = hw_target_ && hw_target_ == hw_surface_target_;
  if (borrowed) {
    // (the surface's target went with a resize: forget the borrowed handle, it is not ours to destroy)
    hw_owner_ = nullptr;
    hw_target_ = 0;
    hw_w_ = hw_h_ = 0;
    hw_valid_ = false;
    hw_ahead_ = false;
    hw_depth_ahead_ = false;
  } else {
    hw_drop();
  }
  hw_surface_owner_ = owner;
  hw_surface_target_ = target;
}

bool GlContext::hw_buffer(Buffer& b, IAccelerator& acc, uint32_t flags, uint32_t* out) {
  if (b.hw_owner && b.hw_owner->same_device(&acc)) b.hw_owner = &acc;
  else if (b.hw_owner) b.release_hw();
  const uint64_t size = b.data.size();
  if (!size) return false;
  const uint32_t want = b.hw_flags | flags;
  if (b.hw_owner && (b.hw_size != size || b.hw_flags != want)) b.release_hw();
  if (!b.hw_owner) {
    const uint32_t handle = acc.create_buffer(size, want);
    if (!handle) return false;
    b.hw_owner = &acc;
    b.hw_handle = handle;
    b.hw_flags = want;
    b.hw_size = size;
    b.hw_stamp = 0;
  }
  if (b.hw_stamp != b.stamp) {
    if (!acc.write_buffer(b.hw_handle, 0, b.data.view())) {
      b.release_hw();
      return false;
    }
    b.hw_stamp = b.stamp;
  }
  *out = b.hw_handle;
  return true;
}

void GlContext::hw_drop() {
  hw_vertex_release();
  hw_release_buffers();
  if (hw_owner_) hw_textures_.release(*hw_owner_);
  if (hw_owner_ && hw_target_ && hw_target_ != hw_surface_target_) hw_owner_->destroy_target(hw_target_);
  hw_owner_ = nullptr;
  hw_target_ = 0;
  hw_w_ = hw_h_ = 0;
  hw_valid_ = false;
  hw_ahead_ = false;
  hw_depth_ahead_ = false;
}

// The default framebuffer is about to be other images (a window's buffers after a swap, or a resize). The picture on the device is the old images' (whoever needs it
// has synced it: GlService::swap does before the swap), so it says nothing of the new ones; a target of the same size is kept for the next frame's clear to start over in.
// After a swap alone (`swapped`: the other colour buffer of the same window, the same depth) the new buffer's contents are undefined, and the device's picture -
// the frame just shown - is as good as any: it stays the default framebuffer's, newer than the CPU's image (which gets it when something reads it), and its depth
// is the depth the two already shared. A frame that starts without a clear then draws on, instead of having the CPU's old image and depth sent up first.
void GlContext::hw_retarget(uint32_t w, uint32_t h, bool swapped) {
  if (!hw_target_ || w != hw_w_ || h != hw_h_) {
    hw_drop();
    return;
  }
  if (hw_surface_target_ && hw_target_ == hw_surface_target_) {
    // (a swapped surface's new back buffer is its other named allocation: its contents are undefined, as GL says)
    if (swapped) {
      hw_valid_ = false;
      hw_ahead_ = false;
      hw_depth_ahead_ = false;
      return;
    }
  } else if (swapped && hw_valid_) {
    hw_ahead_ = true;
    all_dirty_ = true;
    return;
  }
  hw_valid_ = false;
  hw_ahead_ = false;
  hw_depth_ahead_ = false;
}

void GlContext::hw_sync() {
  hw_apply_pending_clears();
  if (!hw_ahead_) return;
  hw_ahead_ = false;
  const uint64_t bytes = uint64_t{dcolor_->w} * dcolor_->h * 4;
  ByteView dst = dcolor_->px.writable_view();
  if (!hw_owner_ || !hw_target_ || dst.size() != bytes || !hw_owner_->read_color(hw_target_, dst)) {
    hw_valid_ = false;   // the device would not give the picture back: what the CPU has is the best there is
    return;
  }
  if (!attrs_.alpha)
    for (uint64_t i = 3; i < bytes; i += 4) dst[i] = 255;
  all_dirty_ = true;
}

// The CPU's picture becomes the device's (its colour; the depth stays behind: hw_depth_stale_), so draws can go on there after the CPU drew.
bool GlContext::hw_upload(IAccelerator* acc) {
  hw_apply_pending_clears();
  if (!hw_target(acc) || dcolor_->px.size() != uint64_t{hw_w_} * hw_h_ * 4 || !acc->write_color(hw_target_, dcolor_->px.view())) return false;
  // (the whole picture and its depth went up: said with what made the device's out of date)
  hw_stats_.note(hw_stale_why_ ? hw_stale_why_ : "the default framebuffer sent to the device");
  hw_stale_why_ = nullptr;
  hw_valid_ = true;
  hw_ahead_ = false;
  hw_depth_stale_ = ddepth_->defined() && !hw_write_depth(acc);
  hw_stencil_stale_ = ddepth_->defined() && attrs_.stencil && !hw_write_stencil(acc);
  hw_depth_ahead_ = false;
  return true;
}

// The default framebuffer's depth between def_depth_ and the device's target (AccelLimits::depth_transfer): 4-byte floats there, def_depth_'s store here (a
// DepthStencil store keeps its stencil, which the device's target has not).
bool GlContext::hw_write_depth(IAccelerator* acc) {
  if (!acc->limits().depth_transfer || !ddepth_->defined() || ddepth_->w != hw_w_ || ddepth_->h != hw_h_) return false;
  const Store store = ddepth_->info->store;
  if (store != Store::Depth && store != Store::DepthStencil) return false;
  const uint64_t texels = uint64_t{hw_w_} * hw_h_;
  if (store == Store::Depth) return ddepth_->px.size() == texels * 4 && acc->write_depth(hw_target_, ddepth_->px.view());
  ByteBuffer depth(a_);
  if (ddepth_->px.size() != texels * 8 || !depth.put_zeros(texels * 4)) return false;
  ByteView out = depth.writable_view();
  const ConstByteView in = ddepth_->px.view();
  for (uint64_t i = 0; i < texels; ++i) out.subview(i * 4, 4).copy_from(in.subview(i * 8, 4));
  return acc->write_depth(hw_target_, depth.view());
}

bool GlContext::hw_write_stencil(IAccelerator* acc) {
  if (!attrs_.stencil || !acc->limits().stencil || !ddepth_->defined() || ddepth_->w != hw_w_ || ddepth_->h != hw_h_) return false;
  const Store store = ddepth_->info->store;
  if (store != Store::DepthStencil) return false;
  const uint64_t texels = uint64_t{hw_w_} * hw_h_;
  if (ddepth_->px.size() != texels * 8) return false;
  ByteBuffer st(a_);
  if (!st.put_zeros(texels)) return false;
  ByteView out = st.writable_view();
  const ConstByteView in = ddepth_->px.view();
  for (uint64_t i = 0; i < texels; ++i) out[i] = in[i * 8 + 4];
  return acc->write_stencil(hw_target_, st.view());
}

bool GlContext::hw_read_stencil() {
  if (!hw_owner_ || !hw_target_ || !attrs_.stencil || !hw_owner_->limits().stencil || !ddepth_->defined() || ddepth_->w != hw_w_ || ddepth_->h != hw_h_) return false;
  const Store store = ddepth_->info->store;
  if (store != Store::DepthStencil) return false;
  const uint64_t texels = uint64_t{hw_w_} * hw_h_;
  if (ddepth_->px.size() != texels * 8) return false;
  ByteBuffer st(a_);
  if (!st.put_zeros(texels)) return false;
  if (!hw_owner_->read_stencil(hw_target_, st.writable_view())) return false;
  ByteView px = ddepth_->px.writable_view();
  ddepth_->touched();
  const ConstByteView in = st.view();
  for (uint64_t i = 0; i < texels; ++i) px[i * 8 + 4] = in[i];
  return true;
}

bool GlContext::hw_read_depth() {
  if (!hw_owner_ || !hw_target_ || !hw_owner_->limits().depth_transfer || !ddepth_->defined() || ddepth_->w != hw_w_ || ddepth_->h != hw_h_) return false;
  const Store store = ddepth_->info->store;
  if (store != Store::Depth && store != Store::DepthStencil) return false;
  const uint64_t texels = uint64_t{hw_w_} * hw_h_;
  if (ddepth_->px.size() != texels * (store == Store::Depth ? 4u : 8u)) return false;
  ByteView px = ddepth_->px.writable_view();
  ddepth_->touched();
  if (store == Store::Depth) return hw_owner_->read_depth(hw_target_, px);
  ByteBuffer depth(a_);
  if (!depth.put_zeros(texels * 4)) [[unlikely]] return false;
  ByteView d = depth.writable_view();
  if (!hw_owner_->read_depth(hw_target_, d)) [[unlikely]] return false;
  for (uint64_t i = 0; i < texels; ++i) px.subview(i * 8, 4).copy_from(depth.view().subview(i * 4, 4));
  return true;
}

void GlContext::hw_cpu_write(const char* why) {
  if (hw_valid_) hw_stale_why_ = why;
  hw_sync();
  // (the device's depth is newer than the CPU's: it comes back, so the CPU's depth test sees what the device drew)
  if (hw_valid_ && hw_depth_ahead_ && !hw_depth_stale_ && !hw_read_depth()) hw_stats_.note("depth the device drew that the CPU then needed");
  if (hw_valid_ && hw_depth_ahead_ && !hw_stencil_stale_ && !hw_read_stencil()) hw_stats_.note("stencil the device drew that the CPU then needed");
  hw_depth_ahead_ = false;
  hw_valid_ = false;
  hw_depth_stale_ = false;
  hw_stencil_stale_ = false;
}

bool GlContext::hw_target(IAccelerator* acc) {
  if (hw_owner_ && !hw_owner_->same_device(acc)) hw_drop();
  if (hw_owner_ && hw_owner_ != acc) {
    // (same device, another transport context's view: use this context's view for submission)
    hw_owner_ = acc;
  }
  if (hw_target_) return true;
  if (!dcolor_->defined()) return false;
  if (hw_surface_target_ && hw_surface_owner_ && hw_surface_owner_->same_device(acc)) {
    hw_target_ = hw_surface_target_;
    hw_owner_ = acc;
    hw_w_ = dcolor_->w;
    hw_h_ = dcolor_->h;
    hw_valid_ = false;
    hw_ahead_ = false;
    hw_depth_ahead_ = false;
    return true;
  }
  hw_target_ = acc->create_target(dcolor_->w, dcolor_->h);
  if (!hw_target_) return false;
  hw_w_ = dcolor_->w;
  hw_h_ = dcolor_->h;
  hw_owner_ = acc;
  hw_valid_ = false;
  hw_ahead_ = false;
  return true;
}

// A clear of the whole default framebuffer on the device instead of the CPU, when its colour is cleared (all channels) and the device has the picture or can start one.
// The CPU's colour is left as it is (hw_ahead_: hw_sync() brings the device's); a depth or stencil clear the CPU owes is remembered for hw_apply_pending_clears().
bool GlContext::hw_fast_clear(uint32_t mask) {
  // (every channel written: by the mask of draw buffer 0 where each buffer has its own)
  const bool every = desktop.active && desktop.per_buffer_masks ? (desktop.color_mask[0] & 15) == 15 : cmask_[0] && cmask_[1] && cmask_[2] && cmask_[3];
  if (hw_clearing_cpu_ || ((mask & 0x4000) && !every)) return false;
  const bool stencil_asked = (mask & 0x400) != 0 && ddepth_->defined() && ddepth_->info->store == Store::DepthStencil;
  const bool stencil_gpu = stencil_asked && attrs_.stencil;
  if (stencil_gpu && (swmask_[0] & 255) != 255) return false;
  if (draw_fb_ != 0 || !default_draw_back_ || desktop.front_also || desktop.draw_front_and_back || !dcolor_->defined()) return false;
  IAccelerator* acc = hw_accelerator();
  if (!(mask & 0x4000)) {
    // The depth or the stencil alone, of a picture the device has: its depth is cleared there and the colour stays - on the CPU the picture would come back,
    // and go up again, colour and depth, with the next draw. (The device's target has no stencil: that clear is the CPU's alone, owed like the depth's.)
    if (!acc || !hw_valid_ || hw_depth_stale_ || hw_stencil_stale_ || !hw_owner_ || !hw_owner_->same_device(acc) || !hw_target_) return false;
    const bool depth_asked = (mask & 0x100) != 0 && dmask_ && ddepth_->defined();
    const float d = clear_depth_ < 0 ? 0 : (clear_depth_ > 1 ? 1 : clear_depth_);
    const float none[4] = {0, 0, 0, 0};
    if (depth_asked) {
      if (!acc->clear(hw_target_, false, none, true, d)) return false;
      hw_depth_ahead_ = false;      // (the CPU owes the same clear: hw_apply_pending_clears)
      hw_pending_depth_ = true;
      hw_pending_depth_value_ = d;
    }
    if (stencil_asked) {
      if (stencil_gpu) {
        if (!acc->limits().stencil || !acc->clear_stencil(hw_target_, clear_stencil_, 255)) return false;
        hw_stencil_stale_ = false;
      }
      hw_pending_stencil_ = true;
      hw_pending_stencil_value_ = clear_stencil_;
      hw_pending_stencil_mask_ = swmask_[0];
    }
    return true;
  }
  if (!acc || !hw_target(acc)) return false;
  float rgba[4] = {clear_color_[0], clear_color_[1], clear_color_[2], clear_color_[3]};
  if (!attrs_.alpha) rgba[3] = 1;
  const bool depth = ddepth_->defined();
  const bool depth_asked = (mask & 0x100) != 0 && dmask_ && depth;
  // (as hw_after_clear: a new picture starts with a depth of 1, a colour-only clear of the device's picture leaves its depth)
  const bool clear_depth = depth && (depth_asked || !hw_valid_);
  const float d = depth_asked ? (clear_depth_ < 0 ? 0 : (clear_depth_ > 1 ? 1 : clear_depth_)) : 1.0f;
  if (!acc->clear(hw_target_, true, rgba, clear_depth, d)) {
    hw_valid_ = false;
    return false;
  }
  hw_valid_ = true;
  hw_ahead_ = true;
  all_dirty_ = true;
  if (stencil_asked) {
    if (stencil_gpu) {
      if (!acc->limits().stencil || !acc->clear_stencil(hw_target_, clear_stencil_, 255)) hw_stencil_stale_ = true;
      else hw_stencil_stale_ = false;
    } else {
      hw_stencil_stale_ = false;
    }
  }
  if (clear_depth) hw_depth_stale_ = false;
  if (clear_depth && !depth_asked) hw_depth_ahead_ = !hw_write_depth(acc);      // (a new picture's depth of 1, which the CPU's depth has not: the CPU's goes up instead)
  if (depth_asked) {
    hw_depth_ahead_ = false;      // (the CPU owes the same clear: hw_apply_pending_clears)
    hw_pending_depth_ = true;
    hw_pending_depth_value_ = d;
  }
  if ((mask & 0x400) && ddepth_->defined() && ddepth_->info->store == Store::DepthStencil) {
    hw_pending_stencil_ = true;
    hw_pending_stencil_value_ = clear_stencil_;
    hw_pending_stencil_mask_ = swmask_[0];
  }
  return true;
}

// The depth and stencil clears hw_fast_clear() left the CPU's images owing: done before anything on the CPU reads or draws into them.
void GlContext::hw_apply_pending_clears() {
  if (!hw_pending_depth_ && !hw_pending_stencil_) return;
  const uint32_t mask = (hw_pending_depth_ ? 0x100u : 0u) | (hw_pending_stencil_ ? 0x400u : 0u);
  hw_pending_depth_ = hw_pending_stencil_ = false;
  // the CPU clear with the values of then, over the whole buffer
  const float saved_depth = clear_depth_;
  const int32_t saved_stencil = clear_stencil_;
  const uint32_t saved_mask = swmask_[0];
  const bool saved_dmask = dmask_, saved_scissor = scissor_test_;
  clear_depth_ = hw_pending_depth_value_;
  clear_stencil_ = hw_pending_stencil_value_;
  swmask_[0] = hw_pending_stencil_mask_;
  dmask_ = true;
  scissor_test_ = false;
  const uint32_t saved_fb = draw_fb_;
  draw_fb_ = 0;
  hw_clearing_cpu_ = true;
  clear(mask);
  hw_clearing_cpu_ = false;
  draw_fb_ = saved_fb;
  clear_depth_ = saved_depth;
  clear_stencil_ = saved_stencil;
  swmask_[0] = saved_mask;
  dmask_ = saved_dmask;
  scissor_test_ = saved_scissor;
}

// Called after a clear of the default framebuffer ran on the CPU: if it covered the drawing buffer, the device is cleared the same way and the two agree.
void GlContext::hw_after_clear(uint32_t mask, bool whole) {
  IAccelerator* acc = hw_accelerator();
  const bool color = (mask & 0x4000) != 0 && cmask_[0] && cmask_[1] && cmask_[2] && cmask_[3];
  const bool depth = ddepth_->defined();
  if (!acc || !whole || !color || !hw_target(acc)) {
    if (hw_valid_) hw_stale_why_ = !whole ? "a clear of part of the default framebuffer (on the CPU)" : "a clear of the default framebuffer the device does not do (on the CPU)";
    hw_valid_ = false;
    return;
  }
  float rgba[4] = {clear_color_[0], clear_color_[1], clear_color_[2], clear_color_[3]};
  if (!attrs_.alpha) rgba[3] = 1;
  // The device depth is cleared with the color. A clear of the color alone starts a new picture on the device (hw_valid_ was false) with a depth of 1, the value of
  // the drawing buffer's first frame; when the picture was already the device's, a color-only clear leaves its depth alone.
  const bool depth_asked = (mask & 0x100) != 0 && dmask_;
  const bool clear_depth = depth && (depth_asked || !hw_valid_);
  const float d = depth_asked ? (clear_depth_ < 0 ? 0 : (clear_depth_ > 1 ? 1 : clear_depth_)) : 1.0f;
  const bool was_valid = hw_valid_;
  hw_valid_ = acc->clear(hw_target_, true, rgba, clear_depth, d);
  hw_ahead_ = false;   // def_color_ was just cleared to the same color
  if (clear_depth || !was_valid) hw_depth_stale_ = false;      // (a new picture: its depth is the clear's, as above)
  // (a new picture whose depth was not cleared: the CPU's depth goes up where the device takes it, else the device's 1 is newer than the CPU's)
  if (hw_valid_ && clear_depth && !depth_asked) hw_depth_ahead_ = !hw_write_depth(acc);
  if (hw_valid_ && depth_asked) hw_depth_ahead_ = false;
  const bool stencil_asked = (mask & 0x400) != 0 && ddepth_->defined() && ddepth_->info->store == Store::DepthStencil;
  if (hw_valid_ && stencil_asked && attrs_.stencil) {
    if ((swmask_[0] & 255) == 255 && acc->limits().stencil && acc->clear_stencil(hw_target_, clear_stencil_, 255)) hw_stencil_stale_ = false;
    else hw_stencil_stale_ = true;
  } else if (hw_valid_ && stencil_asked) {
    hw_stencil_stale_ = false;
  }
}

bool GlContext::hw_program(ProgramObj& p, IAccelerator& acc, bool stipple) {
  // (a program with tessellation stages is translated for one patch size: the control stage's input, or the evaluation stage's without one)
  const bool tess = p.extra[kStageTessEval] != nullptr;
  const bool clip = desktop.active && desktop.clip_mask != 0;
  const bool alpha = desktop.active && desktop.alpha_test;
  const bool two_side = desktop.active && desktop.two_side_color && p.back_count;
  const bool clamp_vertex = desktop.clamp_vertex_color;
  const int32_t pid = p.fsm ? p.fsm->find_global("gl_PrimitiveID") : -1;
  const uint32_t pid_divisor = pid >= 0 && p.fsm->globals[static_cast<uint64_t>(pid)]->referenced ? desktop.primitive_id_divisor : 1;
  if (p.accel_tried && ((tess && p.accel_patch_vertices != desktop.patch_vertices) || (clip && !p.accel_clip) || p.accel_alpha != alpha ||
                         (alpha && p.accel_alpha_func != desktop.alpha_func) || p.accel_stipple != stipple || p.accel_two_side != two_side ||
                         p.accel_clamp_vertex != clamp_vertex || p.accel_prim_id_divisor != pid_divisor)) {
    const char* why = p.accel_why;
    p.release_accel();
    p.accel_why = why;
  }
  if (p.accel_tried) return p.accel_program != 0;
  p.accel_tried = true;
  p.accel = &acc;
  p.accel_patch_vertices = desktop.patch_vertices;
  p.accel_clip = clip;
  p.accel_alpha = alpha;
  p.accel_alpha_func = desktop.alpha_func;
  p.accel_stipple = stipple;
  p.accel_two_side = two_side;
  p.accel_clamp_vertex = clamp_vertex;
  p.accel_prim_id_divisor = pid_divisor;
  if (!p.vsm || !p.fsm) return false;
  List<TgsiLink> links(a_);
  for (const VaryingLink& l : p.links) {
    // (a clamped colour is saturated in the shader: built with clamping on, see hw_draw)
    TgsiLink tl{l.vs_slot, l.fs_slot, l.count, l.clamp && clamp_vertex};
    tl.flat = l.flat || (desktop.active && desktop.flat_shade && l.var_offset >= desktop.flat_first && l.var_offset < desktop.flat_first + desktop.flat_count);
    if (!links.push_back(tl)) [[unlikely]] return false;
  }
  List<TgsiBackColor> backs(a_);
  if (two_side) {
    for (uint32_t i = 0; i < p.back_count && i < 2; ++i) {
      const ProgramObj::BackColor& bc = p.back_colors[i];
      const VaryingLink* fl = nullptr;
      for (const VaryingLink& l : p.links)
        if (l.var_offset == bc.front) {
          fl = &l;
          break;
        }
      if (!fl) continue;
      const bool flat = fl->flat || (desktop.flat_shade && fl->var_offset >= desktop.flat_first && fl->var_offset < desktop.flat_first + desktop.flat_count);
      if (!backs.push_back(TgsiBackColor{fl->vs_slot, bc.src, bc.clamp && clamp_vertex, flat})) [[unlikely]] return false;
    }
  }
  UniquePointer<TgsiProgram> t = UniquePointer<TgsiProgram>::make(a_, a_);
  if (!t) [[unlikely]] return false;
  const AccelLimits al = acc.limits();
  TgsiLimits limits;
  limits.const_rows = al.const_rows;
  limits.attributes = al.attributes;
  limits.varyings = al.varyings;
  limits.control_varyings = al.control_varyings;
  limits.samplers = al.textures;
  limits.colors = al.image_colors ? al.image_colors : 1;
  TgsiStages stages;
  List<TgsiOutput> outputs(a_);
  for (const ProgramObj::Output& o : p.outputs) {
    if (o.index != 0) return false;      // dual-source blending output: the CPU draws it
    if (!outputs.push_back(TgsiOutput{o.slot, o.location, o.type.base})) [[unlikely]] return false;
  }
  stages.outputs = outputs.view();
  stages.frag_color_broadcast = p.frag_writes_all;
  List<TgsiCapture> captures(a_);
  for (const TfPiece& piece : p.tf_plan) {
    TgsiCapture cap{piece.src, piece.count, piece.binding, piece.offset, piece.stream};
    if (!captures.push_back(cap)) [[unlikely]] return false;
  }
  stages.captures = captures.view();
  for (uint32_t b = 0; b < 4; ++b) stages.stream_output_stride[b] = p.tf_stride[b];
  stages.gs = p.extra[kStageGeometry] ? p.extra[kStageGeometry]->module.get() : nullptr;
  stages.tcs = p.extra[kStageTessControl] ? p.extra[kStageTessControl]->module.get() : nullptr;
  stages.tes = tess ? p.extra[kStageTessEval]->module.get() : nullptr;
  stages.patch_vertices = desktop.patch_vertices;
  stages.clip = clip;
  stages.alpha_test = alpha;
  stages.alpha_func = desktop.alpha_func;
  stages.polygon_stipple = stipple;
  stages.prim_id_divisor = p.accel_prim_id_divisor;
  stages.back_colors = backs.view();
  if ((stages.gs && !al.geometry) || (stages.tes && !al.tessellation)) {
    p.accel_why = "geometry or tessellation shaders on a device without them";
    if (acc.ensure_fallback(p.accel_why)) {
      p.accel_tried = false;
      return hw_program(p, acc, stipple);
    }
    return false;
  }
  if (!translate_program_to_tgsi(a_, *p.vsm, *p.fsm, stages, links.view(), t.get(), &p.accel_why, limits)) {
    // (the first few programs the device refuses: why, and the source line it was at, for the log - see set_accelerator_log)
    if (accelerator_log() && hw_logged_ < kMaxLoggedPrograms && t->fail_line) {
      ++hw_logged_;
      static constexpr uint32_t kTypes[5] = {0x8B31, 0x8B30, 0x8DD9, 0x8E88, 0x8E87};      // (vertex, fragment, geometry, control, evaluation)
      const ShaderObj* so = t->fail_stage < 5 ? shader_at(p.first_of(kTypes[t->fail_stage])) : nullptr;
      StringView line;
      if (so) {
        const StringView src = so->source.view();
        uint32_t at = 1;
        uint64_t start = 0;
        for (uint64_t i = 0; i < src.size() && at < t->fail_line; ++i)
          if (src[i] == '\n') {
            ++at;
            start = i + 1;
          }
        uint64_t end = start;
        while (end < src.size() && src[end] != '\n') ++end;
        if (at == t->fail_line) line = src.substr(start, end - start < 200 ? end - start : 200);
      }
      accelerator_log()(p.accel_why ? p.accel_why : "refused", t->fail_stage, t->fail_line, line);
    }
    if (acc.ensure_fallback(p.accel_why ? p.accel_why : "the shader translator refused a shader")) {
      p.accel_tried = false;
      return hw_program(p, acc, stipple);
    }
    return false;
  }
  p.accel_why = "the device refused the shaders";
  AccelStages as;
  as.gs = t->gs.size() ? t->gs.c_str() : nullptr;
  as.tcs = t->tcs.size() ? t->tcs.c_str() : nullptr;
  as.tes = t->tes.size() ? t->tes.c_str() : nullptr;
  as.gs_input = t->gs_input;
  as.gs_output = t->gs_output;
  as.gs_max_vertices = t->gs_max_vertices;
  as.gs_invocations = t->gs_invocations;
  as.patch_vertices = t->patch_vertices;
  as.tcs_vertices = t->tcs_vertices;
  as.tess_domain = t->tess_domain;
  as.tess_partitioning = t->tess_partitioning;
  as.tess_output = t->tess_output;
  if (t->stream_output.count() > kAccelMaxStreamOutputEntries) {
    p.accel_why = "too many transform feedback entries";
    return false;
  }
  as.stream_output_count = static_cast<uint32_t>(t->stream_output.count());
  for (uint64_t k = 0; k < t->stream_output.count(); ++k) {
    const TgsiStreamOutput& e = t->stream_output[k];
    as.stream_output[k] = AccelStreamOutputEntry{e.stream, e.buffer, e.output, e.start_component, e.component_count};
  }
  for (uint32_t b = 0; b < kAccelMaxStreamOutputBuffers; ++b) as.stream_output_stride[b] = t->stream_output_stride[b];
  p.accel_program = acc.create_program_stages(t->vs.c_str(), t->fs.c_str(), static_cast<uint32_t>(t->attributes.count()), t->varyings, static_cast<uint32_t>(t->samplers.count()), as);
  if (p.accel_program) {
    p.accel_alpha_row = -1;
    for (uint64_t k = 0; k < t->constants.count(); ++k)
      if (t->constants[k].stage == kTgsiAlphaRef) p.accel_alpha_row = t->constants[k].row;
    p.tgsi = static_cast<UniquePointer<TgsiProgram>&&>(t);
    p.hw_const_planned = false;      // (the rows of the translation before)
    p.accel_why = nullptr;
  } else {
    const char* refused = acc.last_failure();
    if (refused && refused[0]) {
      p.accel_why = refused;
      // (the device's exact reason: why the shaders were refused, and in which stage, for the log - see set_accelerator_log)
      if (accelerator_log() && hw_logged_ < kMaxLoggedPrograms) {
        ++hw_logged_;
        accelerator_log()(refused, acc.last_failure_stage(), 0, StringView());
      }
    }
    if (acc.ensure_fallback(p.accel_why ? p.accel_why : "the device refused the shaders")) {
      p.accel_tried = false;
      return hw_program(p, acc, stipple);
    }
  }
  return p.accel_program != 0;
}

// Tries to run a draw on the accelerator. False: not done (nothing was drawn), the caller draws on the CPU.
bool GlContext::hw_draw(ProgramObj& p, const Target& target, uint32_t mode, int32_t first, int32_t count, uint32_t index_type, const uint8_t* idx, bool indexed,
                        int32_t instances) {
  const char* why = nullptr;
  bool done = hw_draw_inner(p, target, mode, first, count, index_type, idx, indexed, instances, &why);
  if (!done) {
    IAccelerator* acc = hw_accelerator();
    if (acc && acc->ensure_fallback(why ? why : "the hardware adapter refused the draw")) {
      if (p.accel_tried && !p.accel_program) p.accel_tried = false;
      why = nullptr;
      done = hw_draw_inner(p, target, mode, first, count, index_type, idx, indexed, instances, &why);
    }
  }
  if (done) {
    ++hw_stats_.gpu_draws;
  } else {
    hw_stats_.refused(why ? why : "refused");
  }
  return done;
}

namespace {
// Two 64-bit hashes of words and bytes, fed together (the kept vertex data's identity: GlContext::HwVertexEntry).
struct LayoutHash {
  uint64_t h[2] = {0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full};
  void word(uint64_t v) {
    h[0] = (h[0] ^ v) * 0xFF51AFD7ED558CCDull;
    h[0] ^= h[0] >> 32;
    h[1] = (h[1] + v) * 0x9FB21C651E98DF25ull;
    h[1] ^= h[1] >> 29;
  }
  // (`size` bytes at `bytes`: the caller's range of a buffer's or the indices' bytes, read a word at a time)
  void bytes(const uint8_t* bytes, uint64_t size) {
    word(size);
    // (a long range - a draw's vertices - goes through four sums that do not wait for each other, 32 bytes a round, and the sums are then fed in: a
    // draw whose buffer was written again with the same bytes is known by reading them, which this is most of)
    if (size >= 64) {
      uint64_t sums[4] = {0x9E3779B185EBCA87ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull, 0x85EBCA77C2B2AE63ull};
      for (; size >= 32; bytes += 32, size -= 32) {
        uint64_t v[4];
        __builtin_memcpy(v, bytes, 32);
        for (int i = 0; i < 4; ++i) {
          const uint64_t mixed = sums[i] + v[i] * 0xC2B2AE3D27D4EB4Full;
          sums[i] = ((mixed << 31) | (mixed >> 33)) * 0x9E3779B185EBCA87ull;
        }
      }
      for (const uint64_t sum : sums) word(sum);
    }
    for (; size >= 8; bytes += 8, size -= 8) {
      uint64_t v;
      __builtin_memcpy(&v, bytes, 8);
      word(v);
    }
    if (size) {
      uint64_t v = 0;
      __builtin_memcpy(&v, bytes, size);
      word(v);
    }
  }
};
}  // namespace

namespace {
// A normalized unsigned byte as the float it stands for (i / 255, as the division gives it).
struct ByteFloats {
  uint32_t bits[256];
  constexpr ByteFloats() : bits() {
    for (uint32_t i = 0; i < 256; ++i) bits[i] = __builtin_bit_cast(uint32_t, static_cast<float>(i) / 255.0f);
  }
};
constexpr ByteFloats kByteFloats;

// One element of a float attribute of N components into its four lanes (the components, then 0, 0, 1). `from` has N floats, `to` room for four
// lanes: the callers' loops stay inside the buffer and the vertex data, which they checked (hw_draw_inner).
template <uint32_t N>
inline void float_lanes(const uint8_t* from, uint8_t* to) {
  uint32_t lanes[4] = {0, 0, 0, 0x3F800000u};
  __builtin_memcpy(lanes, from, N * 4);
  __builtin_memcpy(to, lanes, 16);
}
// A half float's bits as the float's: an ordinary number is its sign, its exponent moved to the float's bias and its fraction at the top of the
// float's (the same as shader::half_to_float, which the zeros, the numbers below the least ordinary one, the infinities and the NaNs go to).
inline uint32_t half_bits(uint16_t h) {
  const uint32_t exponent = (h >> 10) & 31u;
  if (exponent - 1u < 30u) return (uint32_t{h} & 0x8000u) << 16 | (exponent + 112u) << 23 | (uint32_t{h} & 0x3FFu) << 13;
  return f2u(shader::half_to_float(h));
}
// ... and one element of a half float attribute of N components, as float_lanes.
template <uint32_t N>
inline void half_lanes(const uint8_t* from, uint8_t* to) {
  uint16_t halves[N];
  __builtin_memcpy(halves, from, N * 2);
  uint32_t lanes[4] = {0, 0, 0, 0x3F800000u};
  for (uint32_t i = 0; i < N; ++i) lanes[i] = half_bits(halves[i]);
  __builtin_memcpy(to, lanes, 16);
}
}  // namespace

GlContext::HwVertexEntry* GlContext::hw_vertex_find_stamped(const uint64_t stamps[2]) {
  HwVertexEntry** at = hw_vertex_by_stamps_.find(stamps[0]);
  if (!at || !(*at)->stamped || (*at)->stamps[0] != stamps[0] || (*at)->stamps[1] != stamps[1]) return nullptr;
  (*at)->used = ++hw_vertex_clock_;
  return *at;
}

GlContext::HwVertexEntry* GlContext::hw_vertex_find(uint64_t state, const uint64_t data[2]) {
  HwVertexEntry** at = hw_vertex_by_data_.find(state ^ data[0]);
  if (!at || (*at)->state != state || (*at)->data[0] != data[0] || (*at)->data[1] != data[1]) return nullptr;
  (*at)->used = ++hw_vertex_clock_;
  return *at;
}

// The entry is the one of a draw with these stamps from now on (and of its earlier stamps no more).
void GlContext::hw_vertex_stamp(HwVertexEntry& e, const uint64_t stamps[2]) {
  if (e.stamped) {
    HwVertexEntry** old = hw_vertex_by_stamps_.find(e.stamps[0]);
    if (old && *old == &e) hw_vertex_by_stamps_.remove(e.stamps[0]);
  }
  e.stamps[0] = stamps[0], e.stamps[1] = stamps[1];
  e.stamped = hw_vertex_by_stamps_.put(stamps[0], &e);      // (no memory: found by its bytes alone)
}

// The device's copies of the kept vertex data are given back (the entries stay: the next accelerator is asked for its own).
void GlContext::hw_vertex_release() {
  for (const UniquePointer<HwVertexEntry>& e : hw_vertex_cache_) {
    if (e->device && hw_vertex_owner_) hw_vertex_owner_->release_vertices(e->device);
    e->device = 0;
    e->device_asked = false;
  }
  hw_vertex_owner_ = nullptr;
}

// Before an entry goes: nothing looks it up any more, and the device's copy of it is given back.
void GlContext::hw_vertex_forget(HwVertexEntry& e) {
  if (e.device && hw_vertex_owner_) hw_vertex_owner_->release_vertices(e.device);
  e.device = 0;
  if (e.stamped) {
    HwVertexEntry** at = hw_vertex_by_stamps_.find(e.stamps[0]);
    if (at && *at == &e) hw_vertex_by_stamps_.remove(e.stamps[0]);
  }
  HwVertexEntry** at = hw_vertex_by_data_.find(e.state ^ e.data[0]);
  if (at && *at == &e) hw_vertex_by_data_.remove(e.state ^ e.data[0]);
}

void GlContext::hw_vertex_keep(uint64_t state, const uint64_t data[2], const uint64_t* stamps, uint64_t vertices, uint8_t topology, ConstByteView bytes) {
  if (bytes.size() > kHwVertexEntryBytes) return;      // (one very large draw would push everything else out)
  // room: the least lately used go
  // (not one at a time: finding the least lately used reads every entry, and a scene with vertices that are new each frame makes room for every such draw -
  // so everything not taken in the oldest eighth of the time the entries span goes at once, which is the least lately used one at least)
  while (hw_vertex_cache_.count() && (hw_vertex_bytes_ + bytes.size() > kHwVertexCacheBytes || hw_vertex_cache_.count() >= kHwVertexEntries)) {
    uint64_t oldest = ~uint64_t{0}, newest = 0;
    for (const UniquePointer<HwVertexEntry>& e : hw_vertex_cache_) {
      oldest = e->used < oldest ? e->used : oldest;
      newest = e->used > newest ? e->used : newest;
    }
    const uint64_t until = oldest + (newest - oldest) / 8;
    uint64_t stay = 0;
    for (uint64_t i = 0; i < hw_vertex_cache_.count(); ++i) {
      if (hw_vertex_cache_[i]->used <= until) {
        hw_vertex_bytes_ -= hw_vertex_cache_[i]->bytes.size();
        hw_vertex_forget(*hw_vertex_cache_[i]);
        continue;
      }
      if (stay != i) hw_vertex_cache_[stay] = util::move(hw_vertex_cache_[i]);
      ++stay;
    }
    while (hw_vertex_cache_.count() > stay) hw_vertex_cache_.remove_at(hw_vertex_cache_.count() - 1);      // (the emptied places at the end)
  }
  UniquePointer<HwVertexEntry> e = UniquePointer<HwVertexEntry>::make(a_, a_);
  if (!e || !e->bytes.append(bytes)) return;      // (no memory to keep it: the next such draw lays it out again)
  e->state = state;
  e->data[0] = data[0], e->data[1] = data[1];
  e->vertices = vertices;
  e->topology = topology;
  e->used = ++hw_vertex_clock_;
  const uint64_t size = e->bytes.size();
  HwVertexEntry* kept = e.get();
  if (!hw_vertex_cache_.push_back(util::move(e))) return;
  hw_vertex_bytes_ += size;
  // (an entry that cannot be listed is never found, and goes like any other)
  if (hw_vertex_by_data_.put(state ^ data[0], kept) && stamps) hw_vertex_stamp(*kept, stamps);
}

bool GlContext::hw_draw_inner(ProgramObj& p, const Target& target, uint32_t mode, int32_t first, int32_t count, uint32_t index_type, const uint8_t* idx, bool indexed,
                              int32_t instances, const char** why) {
  const auto no = [why](const char* reason) { *why = reason; return false; };
  IAccelerator* acc = hw_accelerator();
  if (!acc) return no("no accelerator");
  // The default framebuffer's picture (hw_target_), or a framebuffer object's images (their device copies, Image::hw).
  const bool fbo = !target.is_default;
  const bool ms_fbo = fbo && target.ss > 1;
  if (!fbo && (draw_fb_ != 0 || !default_draw_back_ || target.color[0] != dcolor_ || target.color_count != 1 || !dcolor_->defined() || desktop.front_also))
    return no("not one default colour buffer");
  if (fbo) {
    if (acc->limits().image_colors == 0) return no("framebuffer objects on a device without images");
    if (ms_fbo && acc->limits().multisample < 4) return no("a multisampled framebuffer object on a device without multisampling");
  }
  if (instances < 1) return no("instancing");
  if (instances != 1 && !acc->limits().instancing) return no("instancing");
  const AccelLimits limits = acc->limits();
  // Flat varyings take the GL provoking vertex (last, or first with GL_FIRST_VERTEX_CONVENTION): the device selects it when it can; a device that can
  // only take the first vertex gets the draw's primitives rotated for the last-vertex convention (its stages' outputs cannot be rotated).
  bool any_flat = false;
  for (const VaryingLink& l : p.links)
    any_flat = any_flat || l.flat ||
               (desktop.active && desktop.flat_shade && l.var_offset >= desktop.flat_first && l.var_offset < desktop.flat_first + desktop.flat_count);
  const bool want_last = !(desktop.active && desktop.first_vertex_convention);
  const bool rotate_flat = any_flat && want_last && !limits.provoking_last;
  // What the rasterizer gets: the last stage's primitives (the geometry shader's, the tessellator's, or the draw's own).
  const ExtraStage* gs = p.extra[kStageGeometry].get();
  const ExtraStage* tes = p.extra[kStageTessEval].get();
  uint32_t raster = mode;
  if (gs) raster = gs->module->gs_output == 0 ? 0 : (gs->module->gs_output == 3 ? 1 : 4);
  else if (tes) raster = tes->module->tes_point_mode ? 0 : (tes->module->tes_mode == 0x8E7A ? 1 : 4);
  const bool lines = raster >= 1 && raster <= 3, points = raster == 0;
  if ((lines || points) && !limits.lines) return no("points or lines");
  if (lines && desktop.active && desktop.line_stipple) return no("wide or stippled lines");
  if (lines && line_width_ > 1.0f && !limits.line_modes) return no("wide or stippled lines");
  bool writes_psize = false, point_coord_used = false;
  if (points) {
    const shader::Module& last = p.last_module();
    const int32_t ps = last.find_builtin_global(shader::kBvPointSize);
    writes_psize = ps >= 0 && last.globals[static_cast<uint64_t>(ps)]->referenced;
    const int32_t pc = p.fsm->find_builtin_global(shader::kBvPointCoord);
    point_coord_used = pc >= 0 && p.fsm->globals[static_cast<uint64_t>(pc)]->referenced;
    if ((writes_psize || point_coord_used) && !limits.point_size) return no("a point size");
    if (desktop.active && (desktop.point_size != 1.0f || desktop.point_sprite || desktop.point_atten[1] != 0 || desktop.point_atten[2] != 0) && !limits.point_size)
      return no("a point size");
  }
  if ((tf_active_ || rasterizer_discard_) && !limits.stream_output) return no("transform feedback or rasterizer discard");
  if (desktop.active && desktop.clip_mask && (!limits.clip_distances || !desktop.clip_indexed || (desktop.clip_mask & ~0xFFu))) return no("clip planes");
  for (uint32_t slot = 0; slot < 3; ++slot) {
    if (!query_active_[slot]) continue;
    const QueryObj* q = query_at(query_active_[slot]);
    if (!q || !q->accel_query || !q->accel_query_owner) return no("an occlusion query");
  }
  for (uint32_t q : prim_queries_[0]) if (q) {
    const QueryObj* qo = query_at(q);
    if (!qo || !qo->accel_query || !qo->accel_query_owner) return no("a primitive query");
  }
  for (uint32_t q : prim_queries_[1]) if (q) {
    const QueryObj* qo = query_at(q);
    if (!qo || !qo->accel_query || !qo->accel_query_owner) return no("a primitive query");
  }
  if (desktop.active) {
    if (desktop.logic_op && !limits.logic_ops) return no("a logic op");
    if (desktop.depth_clamp && !limits.depth_clamp) return no("depth clamp");
    if ((desktop.per_buffer_masks || desktop.per_buffer_blend) && !(limits.independent_blend && limits.blend_state)) return no("per-buffer blending or masks");
  }
  if (stencil_test_ && (!fbo ? !(attrs_.stencil && limits.stencil) : !limits.stencil)) return no("the stencil test");
  const uint8_t bias_modes = static_cast<uint8_t>((offset_fill_ ? 1 : 0) | (desktop.active && desktop.offset_line ? 2 : 0) | (desktop.active && desktop.offset_point ? 4 : 0));
  if (bias_modes && !limits.depth_bias) return no("polygon offset");
  if (alpha_to_coverage_ || sample_coverage_en_) return no("sample coverage");
  const uint8_t color_mask = static_cast<uint8_t>((cmask_[0] ? 1 : 0) | (cmask_[1] ? 2 : 0) | (cmask_[2] ? 4 : 0) | (cmask_[3] ? 8 : 0));
  const bool depth = fbo ? target.depth != nullptr : ddepth_->defined();
  const bool depth_test = depth_test_ && depth;
  const bool dst_alpha = fbo || attrs_.alpha;      // (a framebuffer object's images without alpha read it as 1, as the device's do: see channels_kept)
  // Blending, the colour mask and the depth function: the device's own state when it has it; else only source over destination, every channel and LEQUAL
  // (LESS is taken as LEQUAL: they differ only for equal depths).
  bool custom = false;
  bool blend_uses_constant = false;
  uint8_t factors[4] = {1, 0, 1, 0}, ops[2] = {0, 0};
  if (limits.blend_state) {
    if (blend_) {
      if (!factor(blend_sr_, &factors[0]) || !factor(blend_dr_, &factors[1]) || !factor(blend_sa_, &factors[2]) || !factor(blend_da_, &factors[3])) return no("a blend factor");
      for (uint8_t f : factors) blend_uses_constant |= f >= 11 && f <= 14;
      if (blend_uses_constant && !limits.blend_constant) return no("a blend factor");
      if (!equation(blend_eq_rgb_, &ops[0]) || !equation(blend_eq_a_, &ops[1])) return no("a blend equation");
      // (a drawing buffer without alpha reads its alpha as 1: the device's image keeps whatever was written there)
      if (!dst_alpha)
        for (uint8_t f : factors) if (f == 8 || f == 9 || f == 10) return no("a destination alpha factor without alpha");
    }
    custom = true;
  } else {
    if (color_mask != 15) return no("a colour mask");
    if (depth_test && dfunc_ != 0x0201 && dfunc_ != 0x0203) return no("a depth function");
    if (blend_) {
      const bool add = blend_eq_rgb_ == 0x8006 && blend_eq_a_ == 0x8006;
      const bool over = blend_sr_ == 0x0302 && blend_dr_ == 0x0303;
      const bool alpha_same = blend_sa_ == blend_sr_ && blend_da_ == blend_dr_;
      if (!add || !over || (dst_alpha && !alpha_same)) return no("a blend function");
    }
  }
  const bool stipple = desktop.active && desktop.polygon_stipple && !lines && !points && desktop.polygon_mode_front == 0x1B02 && desktop.polygon_mode_back == 0x1B02;
  if (!hw_program(p, *acc, stipple) || !p.tgsi) return no(p.accel_why ? p.accel_why : "the shaders");
  const TgsiProgram& t = *p.tgsi;
  AccelAttachments att;
  AccelImage* copies[kMaxDrawBuffers] = {};
  AccelImage* dcopy = nullptr;
  if (!fbo) {
    if (!hw_target(acc)) return no("no device target");
    // A device picture that is out of date is written up from the CPU's before the draw (hw_upload), but not its depth: a draw with the depth test then stays here.
    // (with AccelLimits::depth_transfer hw_upload writes the depth up too)
    if (depth_test && hw_valid_ && hw_depth_stale_) return no("the device depth is out of date");
    if (stencil_test_ && hw_valid_ && hw_stencil_stale_) return no("the device stencil is out of date");
    if (depth_test && !hw_valid_ && !limits.depth_transfer) return no("the device picture is out of date");
    if (!hw_valid_ && !acc->limits().color_upload) return no("the device picture is out of date");
  } else {
    // A framebuffer object: its images' device copies, made or brought up to date (a colour image's pixels are written up when they are newer; a depth image's
    // cannot be, and a draw that needs the depth then stays here until the device clears it).
    uint32_t n = 0;
    if (!hw_fbo_colors(target, &n, why)) return false;
    if (n > acc->limits().image_colors) return no("more draw buffers than the device has");
    bool gap = false;
    for (uint32_t i = 0; i < n; ++i) gap = gap || !target.color[i];
    if (gap && !acc->limits().draw_buffer_gaps) return no("a draw buffer without an image between two with one");
    for (uint32_t i = 0; i < n; ++i) {
      if (!target.color[i]) continue;
      Image& im = *target.color[i];
      AccelFormat f;
      if (!hw_format(im, &f, why)) return false;
      if (f == AccelFormat::Depth || f == AccelFormat::DepthStencil) return no("an image format the device does not have");
      const uint8_t out_kind = i < kTgsiMaxColors ? t.color_kind[i] : 0;
      const bool target_integer = im.info->store == Store::I32x4 || im.info->store == Store::U32x4;
      if ((out_kind == 0 && target_integer) || (out_kind == 1 && im.info->store != Store::I32x4) || (out_kind == 2 && im.info->store != Store::U32x4))
        return no("a fragment output type that does not match the target");
      if (channels_kept(im) != 15) return no("a colour image without alpha");      // (its alpha must stay 1: a mask per image the state here does not have yet)
      copies[i] = hw_image(im, f, why);
      if (!copies[i]) return false;
      if (target.layered && copies[i]->layers < target.layers) return no("a layered framebuffer object the device cannot draw");
      if (!hw_current(im, *copies[i])) return no("the device refused an image");
      att.colors[i] = copies[i]->handle;
      if (copies[i]->layers > 1) {
        att.color_layers[i] = target.layered ? 0 : target.layer[i];
        att.color_layer_counts[i] = target.layered ? target.layers : 1;
      }
    }
    att.color_count = n;
    if (depth && (depth_test || dmask_ || stencil_test_)) {
      Image& dim = *target.depth;
      if (dim.w != target.w || dim.h != target.h) return no("framebuffer images of different sizes, or a layer of a texture");
      // (a layer of a depth array: hw_fbo_clear)
      if (dim.d == 1 ? target.depth_layer != 0 : target.depth_layer >= dim.d) return no("framebuffer images of different sizes, or a layer of a texture");
      AccelFormat dformat;
      if (!hw_format(dim, &dformat, why)) return false;
      if (stencil_test_ && (dformat != AccelFormat::DepthStencil || target.stencil != target.depth)) return no("the stencil test");
      dcopy = hw_image(dim, dformat, why);
      if (!dcopy) return false;
      if (target.layered && dcopy->layers < target.layers) return no("a layered framebuffer object the device cannot draw");
      if (dcopy->layers > 1) {
        att.depth_layer = target.layered ? 0 : target.depth_layer;
        att.depth_layer_count = target.layered ? target.layers : 1;
      }
      if (!hw_current(dim, *dcopy)) {
        if (depth_test || stencil_test_) return no("the device depth is out of date");
        dcopy = nullptr;      // (no test: drawn without the depth, which stays out of date on the device until it is cleared there)
      } else {
        att.depth = dcopy->handle;
      }
    }
    if (n == 0 && !dcopy) return no("a framebuffer object without images the draw writes");
    if (n == 0 && !custom) return no("a depth-only draw on a device without a colour mask");
  }
  if (t.no_color && !custom) return no("a fragment shader without a color output");      // (its draws mask every channel: the device's colour mask)
  if (t.uses_frag_coord && target.ss != 1 && !ms_fbo) return no("gl_FragCoord on an antialiased drawing buffer");
  if (fbo && t.color_outputs > att.color_count && att.color_count) {}      // (outputs past the images: the device drops them, as GL does)

  // the attributes of the translated shader, in the order of its IN[] registers
  Vao* vao = current_vao_ptr();
  const VertexAttrib* attribs[kTgsiMaxAttributes] = {};
  uint32_t instanced = 0;      // (bit k: IN[k] steps per instance)
  const uint32_t nattr = static_cast<uint32_t>(t.attributes.count());
  if (nattr == 0 || nattr > kTgsiMaxAttributes) return no("the number of attributes");
  for (uint32_t k = 0; k < nattr; ++k) {
    if (t.attributes[k].slot == kTgsiNoAttribute || t.attributes[k].slot == kTgsiVertexId) continue;      // (zeros, or the vertex's number: below)
    const AttribInfo* info = nullptr;
    for (const auto& ai : p.attribs)
      if (ai->slot == t.attributes[k].slot) info = ai.get();
    // (the fixed-function arrays of desktop GL are the slots past kMaxAttribs)
    if (!info || info->location < 0 || static_cast<uint32_t>(info->location) >= (desktop.active ? kMaxAttribSlots : kMaxAttribs)) return no("an attribute location");
    attribs[k] = &vao->attribs[info->location];
    if (attribs[k]->divisor && attribs[k]->enabled) {      // (a per-instance array: its values follow the vertices, one per instance - see below)
      if (!limits.instancing) return no("an instanced attribute");
      instanced |= 1u << k;
    }
  }

  // Resident buffer streams (AccelLimits::resident_buffers): the GL buffers are device allocations, bound in place with the attributes' own formats.
  uint8_t topology = static_cast<uint8_t>(points ? 2 : (lines ? 1 : 0));
  uint32_t kept_device = 0;      // (the device's copy of the vertex data, when it has one)
  ConstByteView vertex_data;      // (the draw's vertex data: `vertices`, or what an earlier draw of the same vertices left)
  uint64_t drawn_vertices = 0;
  bool use_streams = false;
  ByteBuffer vertices(a_);
  AccelStreams streams;
  {
    bool ok = limits.resident_buffers && !p.has_extra() && nattr > 0 && nattr <= limits.vertex_buffers && nattr <= kAccelMaxStreamBuffers;
    if (mode != 0 && mode != 1 && mode != 4 && mode != 5 && mode != 6) ok = false;
    if (indexed && index_type != 0x1403 && index_type != 0x1405) ok = false;
    if (desktop.base_instance != 0) ok = false;
    if (rotate_flat) ok = false;
    if (ok) {
      streams.attr_count = static_cast<uint8_t>(nattr);
      streams.buffer_count = static_cast<uint8_t>(nattr);
      streams.topology = mode == 4 ? 0 : (mode == 5 ? 1 : (mode == 6 ? 2 : (mode == 1 ? 3 : 5)));
      for (uint32_t k = 0; k < nattr && ok; ++k) {
        if (!attribs[k] || !attribs[k]->enabled || t.attributes[k].convert != kTgsiAsIs || t.attributes[k].slot == kTgsiVertexId || t.attributes[k].slot == kTgsiNoAttribute) {
          ok = false;
          break;
        }
        const VertexAttrib& at = *attribs[k];
        Buffer* b = buffer_at(at.buffer);
        const uint32_t comps = at.bgra && at.size > 4 ? 4u : at.size;
        if (!b || b->data.size() == 0 || comps == 0 || comps > 4 || at.offset > 0xFFFFFFFFull) {
          ok = false;
          break;
        }
        uint8_t fmt = 0xFF;
        if (at.type == 0x1406 && !at.bgra) fmt = static_cast<uint8_t>(comps - 1);
        else if (at.type == 0x140B && !at.bgra) fmt = static_cast<uint8_t>(36 + comps - 1);
        else if (at.type == 0x1401 && at.normalized) fmt = at.bgra ? 48 : static_cast<uint8_t>(4 + comps - 1);
        else if (at.type == 0x1403 && at.normalized && !at.bgra) fmt = static_cast<uint8_t>(20 + comps - 1);
        else if (at.type == 0x1402 && at.normalized && !at.bgra) fmt = static_cast<uint8_t>(24 + comps - 1);
        else if (at.type == 0x1400 && at.normalized && !at.bgra) fmt = static_cast<uint8_t>(8 + comps - 1);
        if (fmt == 0xFF || (at.bgra && comps != 4)) {
          ok = false;
          break;
        }
        const uint32_t esize = vertex_attrib_element_bytes(at);
        const uint32_t stride = at.stride ? at.stride : esize;
        if (!stride || stride > 2048 || at.offset + esize > b->data.size() || at.offset + esize > stride || (at.divisor && !limits.instancing)) {
          ok = false;
          break;
        }
        uint32_t handle = 0;
        if (!hw_buffer(*b, *acc, 1, &handle)) {
          ok = false;
          break;
        }
        streams.buffer[k] = handle;
        streams.offset[k] = 0;
        streams.stride[k] = stride;
        streams.attrs[k].format = fmt;
        streams.attrs[k].offset = static_cast<uint32_t>(at.offset);
        streams.attrs[k].divisor = at.divisor ? at.divisor : 1;
      }
      if (ok && indexed) {
        const Vao* v = current_vao_ptr();
        Buffer* eb = v ? buffer_at(v->element_buffer) : nullptr;
        const uint32_t ibytes = index_type == 0x1403 ? 2u : 4u;
        const ConstByteView all = eb ? eb->data.view() : ConstByteView();
        if (!eb || !idx || idx < all.data() || static_cast<uint64_t>(idx - all.data()) > all.size() ||
            uint64_t{static_cast<uint32_t>(count)} * ibytes > all.size() - static_cast<uint64_t>(idx - all.data()) ||
            static_cast<uint64_t>(idx - all.data()) % ibytes || static_cast<uint64_t>(idx - all.data()) > 0xFFFFFFFFull) {
          ok = false;
        } else {
          uint32_t handle = 0;
          if (!hw_buffer(*eb, *acc, 2, &handle)) {
            ok = false;
          } else {
            streams.index_buffer = handle;
            streams.index_offset = static_cast<uint64_t>(idx - all.data());
            streams.index_32 = ibytes == 4 ? 1 : 0;
            const bool restarts = !desktop.active || desktop.primitive_restart || desktop.primitive_restart_fixed;
            const uint32_t max_idx = ibytes == 2 ? 0xFFFFu : 0xFFFFFFFFu;
            const uint32_t restart = !desktop.active || desktop.primitive_restart_fixed ? max_idx : desktop.restart_index;
            if (restarts && restart != max_idx) ok = false;
            else streams.strip_cut = restarts ? 3 : 0;
          }
        }
      }
      if (ok) {
        streams.first = static_cast<uint32_t>(first);
        streams.vertex_offset = desktop.base_vertex;
      }
    }
    use_streams = ok;
    if (use_streams) {
      drawn_vertices = static_cast<uint32_t>(count);
      vertex_data = ConstByteView();
    }
  }
  if (!use_streams) {
  // the primitives of the draw, as a list of vertex indices (the primitive modes and restart markers of the software path)
  const uint32_t fixed_restart = index_type == 0x1401 ? 0xFF : (index_type == 0x1403 ? 0xFFFF : 0xFFFFFFFFu);
  const bool restarts = indexed && (!desktop.active || desktop.primitive_restart || desktop.primitive_restart_fixed);
  const uint32_t restart = !desktop.active || desktop.primitive_restart_fixed ? fixed_restart : desktop.restart_index;
  auto index_at = [&](int32_t i) -> int64_t {
    if (!indexed) return int64_t{first} + i;
    const uint32_t v = read_index_value(idx + uint64_t{static_cast<uint32_t>(i)} * (index_type == 0x1401 ? 1 : (index_type == 0x1403 ? 2 : 4)), index_type);
    if (restarts && v == restart) return -1;
    const int64_t rebased = static_cast<int64_t>(v) + desktop.base_vertex;
    return rebased < 0 ? 0 : rebased;
  };
  List<int64_t> tris(a_);
  // (room for the draw's indices at once: a list or strip of triangles has no more vertices than three an index)
  if (count > 0 && !tris.reserve(uint64_t{static_cast<uint32_t>(count)} < kMaxAccelVertices ? uint64_t{static_cast<uint32_t>(count)} : kMaxAccelVertices)) return no("out of memory");
  // (a device that can only take the first vertex gets the last vertex moved to the start, which keeps the winding)
  if (rotate_flat && p.has_extra()) return no("flat varyings with the last vertex convention");      // (the provoking vertex is then the last stage's: nothing to rotate)
  auto tri = [&](int32_t i0, int32_t i1, int32_t i2) {
    const int64_t a0 = index_at(i0), a1 = index_at(i1), a2 = index_at(i2);
    if (a0 < 0 || a1 < 0 || a2 < 0) return true;
    if (rotate_flat) return tris.push_back(a2) && tris.push_back(a0) && tris.push_back(a1);
    return tris.push_back(a0) && tris.push_back(a1) && tris.push_back(a2);
  };
  auto seg = [&](int32_t i0, int32_t i1) {
    const int64_t a0 = index_at(i0), a1 = index_at(i1);
    if (a0 < 0 || a1 < 0) return true;
    if (rotate_flat) return tris.push_back(a1) && tris.push_back(a0);
    return tris.push_back(a0) && tris.push_back(a1);
  };
  bool ok = true;
  topology = static_cast<uint8_t>(points ? 2 : (lines ? 1 : 0));
  // The draw's vertex data as an earlier draw of the same vertices laid it out (hw_vertex_cache_): looked for by everything the layout below reads - the
  // arrays, how the draw walks them, and the index and vertex bytes themselves. Left out (laid out each time) when an array would be read past its buffer:
  // the layout says so.
  uint64_t layout_state = 0, layout_data[2] = {0, 0}, layout_stamps[2] = {0, 0};
  bool layout_known = false, stamps_known = false;
  HwVertexEntry* kept = nullptr;
  if (count > 0) {
    const uint32_t index_bytes = index_type == 0x1401 ? 1u : (index_type == 0x1403 ? 2u : 4u);
    // what shapes the layout, and the stamps of the buffers it reads
    LayoutHash state, stamps, names;      // (`names`: the buffers read, by name - with `state`, which draw this is: hw_dynamic_)
    const uint64_t shape[] = {uint64_t{mode}, static_cast<uint64_t>(static_cast<uint32_t>(first)), static_cast<uint64_t>(static_cast<uint32_t>(count)), uint64_t{index_type},
                             uint64_t{indexed}, static_cast<uint64_t>(static_cast<uint32_t>(instances)), uint64_t{instanced}, uint64_t{desktop.base_instance},
                             static_cast<uint64_t>(static_cast<int64_t>(desktop.base_vertex)), uint64_t{restarts}, uint64_t{restart}, uint64_t{rotate_flat}, uint64_t{nattr},
                             uint64_t{p.has_extra()}, uint64_t{tes != nullptr}, uint64_t{gs ? gs->module->gs_input : 0xFFu}, uint64_t{desktop.patch_vertices},
                             uint64_t{topology}};
    for (const uint64_t v : shape) state.word(v);
    stamps_known = true;
    for (uint32_t k = 0; k < nattr; ++k) {
      state.word(uint64_t{t.attributes[k].slot} | (uint64_t{t.attributes[k].convert} << 32));
      if (!attribs[k]) {
        state.word(1);
        continue;
      }
      const VertexAttrib& at = *attribs[k];
      state.word(2 | (uint64_t{at.enabled} << 8) | (uint64_t{at.normalized} << 9) | (uint64_t{at.bgra} << 10) | (uint64_t{at.size} << 16) | (uint64_t{at.type} << 32));
      if (!at.enabled) {      // (its current value)
        state.word(at.cur_is_int);
        for (int i = 0; i < 4; ++i) state.word(at.cur_is_int ? static_cast<uint64_t>(static_cast<uint32_t>(at.cur_i[i])) : uint64_t{f2u(at.cur_f[i])});
        continue;
      }
      const uint32_t esize = vertex_attrib_element_bytes(at);
      state.word(uint64_t{at.stride ? at.stride : esize} | (uint64_t{at.divisor} << 32));
      state.word(at.offset);
      const Buffer* b = buffer_at(at.buffer);
      names.word(at.buffer);
      if (!b) stamps_known = false;
      else stamps.word(b->stamp);
    }
    if (indexed) {
      // (the indices: the element array buffer's, by where in it they start)
      const Vao* vao = current_vao_ptr();
      const Buffer* eb = vao ? buffer_at(vao->element_buffer) : nullptr;
      names.word(vao ? vao->element_buffer : 0u);
      const ConstByteView all = eb ? eb->data.view() : ConstByteView();
      const uint64_t need = uint64_t{static_cast<uint32_t>(count)} * index_bytes;
      if (!eb || idx < all.data() || static_cast<uint64_t>(idx - all.data()) > all.size() || need > all.size() - static_cast<uint64_t>(idx - all.data())) {
        stamps_known = false;
      } else {
        stamps.word(eb->stamp);
        stamps.word(static_cast<uint64_t>(idx - all.data()));
      }
    }
    layout_state = state.h[0] ^ (state.h[1] << 1);
    if (stamps_known) {
      stamps.word(state.h[0]);
      stamps.word(state.h[1]);
      layout_stamps[0] = stamps.h[0], layout_stamps[1] = stamps.h[1];
      kept = hw_vertex_find_stamped(layout_stamps);
    }
    // A draw whose bytes were new the last few times is not looked for by them (hw_dynamic_), but once in a while.
    HwDynamicDraw* dynamic = nullptr;
    bool skip = false;
    if (!kept) {
      const uint64_t key = (names.h[0] ^ (names.h[1] << 1)) | 1;      // (never 0: an unused slot's)
      dynamic = &hw_dynamic_[(key >> 24) % kHwDynamicDraws];
      if (dynamic->key != key) *dynamic = HwDynamicDraw{key, 0, 0};
      skip = dynamic->misses >= kHwDynamicMisses;
      if (skip && ++dynamic->skipped >= kHwDynamicRetry) {
        dynamic->skipped = 0;
        skip = false;
      }
      hw_stats_.vertex_dynamic += skip;
      // (not looked for by its bytes, but kept by its stamps when it has them: the other draws of the same vertices before the buffers are written again -
      // the passes of a frame - take it)
      if (skip && stamps_known) {
        layout_data[0] = layout_stamps[0], layout_data[1] = layout_stamps[1];
        layout_known = true;
      }
    }
    if (!kept && !skip) {
    // A buffer written since (or a draw not seen before): the bytes say whether it is a draw there is an entry of.
    ++hw_stats_.vertex_hashes;
    // the vertices the draw reads: the least and the greatest (a restart marker is none)
    uint64_t least = ~uint64_t{0}, greatest = 0;
    if (!indexed) {
      least = static_cast<uint64_t>(first < 0 ? 0 : first);
      greatest = least + static_cast<uint32_t>(count) - 1;
    } else {
      for (int32_t i = 0; i < count; ++i) {
        const uint32_t v = read_index_value(idx + uint64_t{static_cast<uint32_t>(i)} * index_bytes, index_type);
        if (restarts && v == restart) continue;
        const int64_t rebased = static_cast<int64_t>(v) + desktop.base_vertex;
        const uint64_t at = rebased < 0 ? 0u : static_cast<uint64_t>(rebased);
        if (at < least) least = at;
        if (at > greatest) greatest = at;
      }
    }
    LayoutHash data;
    bool readable = least <= greatest || indexed;      // (an indexed draw of restart markers alone reads no vertex)
    for (uint32_t k = 0; k < nattr && readable; ++k) {
      if (!attribs[k] || !attribs[k]->enabled) continue;
      const VertexAttrib& at = *attribs[k];
      const Buffer* b = buffer_at(at.buffer);
      const uint32_t esize = vertex_attrib_element_bytes(at);
      const uint32_t stride = at.stride ? at.stride : esize;
      // the elements of the array the draw reads: of the vertices, or of the instances
      const bool per_inst = (instanced & (1u << k)) != 0;
      uint64_t lo = least, hi = greatest;
      if (per_inst) {
        lo = desktop.base_instance;
        hi = (static_cast<uint32_t>(instances) - 1) / at.divisor + uint64_t{desktop.base_instance};
      } else if (least > greatest) {
        continue;      // (no vertex: nothing of it is read)
      }
      if (!b || hi > (uint64_t{1} << 32) || at.offset > b->data.size() || hi * stride + esize > b->data.size() - at.offset) {
        readable = false;
        break;
      }
      // (inside the buffer: checked just above)
      data.bytes(b->data.view().data() + at.offset + lo * stride, (hi - lo) * stride + esize);
    }
    if (readable) {
      if (indexed) data.bytes(idx, uint64_t{static_cast<uint32_t>(count)} * index_bytes);      // (the caller's `count` indices)
      layout_data[0] = data.h[0], layout_data[1] = data.h[1];
      layout_known = true;
      HwVertexEntry* found = hw_vertex_find(layout_state, layout_data);
      if (found && stamps_known) hw_vertex_stamp(*found, layout_stamps);      // (the next draw of it finds it without reading the bytes)
      kept = found;
      dynamic->misses = found ? 0 : static_cast<uint8_t>(dynamic->misses + (dynamic->misses < 255));
    }
    }
  }
  if (kept) {
    topology = kept->topology;
    drawn_vertices = kept->vertices;
    vertex_data = kept->bytes.view();
    ++hw_stats_.vertex_reuses;
    // Vertices drawn again: the device keeps them from here on, and the draws of them send nothing.
    if (limits.kept_vertices) {
      if (!hw_vertex_owner_ || !hw_vertex_owner_->same_device(acc)) {
        hw_vertex_release();
        hw_vertex_owner_ = acc;
      }
      if (!kept->device && !kept->device_asked) {
        kept->device = acc->keep_vertices(kept->bytes.view());
        kept->device_asked = true;
      }
      kept_device = kept->device;
    }
  } else {
  if (p.has_extra()) {
    // The draw's primitives as the first stage after the vertex shader takes them: patches for tessellation, the geometry shader's input primitive (lists of the
    // device's topologies; adjacency strips become lists as the CPU makes them).
    uint32_t takes;      // the GL primitive the stages take (as gs_input numbers them)
    if (tes) {
      if (mode != 0xE) return no("a primitive the program does not take");
      if (!limits.tessellation || desktop.patch_vertices < 1 || desktop.patch_vertices > 32) return no("patches the device cannot take");
      takes = 0xE;
      topology = 3;
    } else {
      takes = mode == 0 ? 0 : (mode <= 3 ? 1 : (mode <= 6 ? 4 : (mode <= 0xB ? 0xA : (mode <= 0xD ? 0xC : 0xE))));
      if (!gs || takes != gs->module->gs_input) return no("a primitive the program does not take");      // (an error: the CPU path says so)
      topology = static_cast<uint8_t>(takes == 0 ? 2 : takes == 1 ? 1 : takes == 0xA ? 4 : takes == 0xC ? 5 : 0);
    }
    if (!limits.geometry && gs) return no("geometry shaders on a device without them");
    auto vertex = [&](int32_t i) -> int64_t { return index_at(i); };
    auto primitive = [&](const int32_t* pos, uint32_t n) {
      for (uint32_t k = 0; k < n && ok; ++k) ok = tris.push_back(index_at(pos[k]));
      if (tris.count() > kMaxAccelVertices) ok = false;
    };
    assemble_primitives(mode, count, desktop.patch_vertices, vertex, primitive);
  } else if (mode == 0) {
    for (int32_t i = 0; i < count && ok; ++i) {
      const int64_t v = index_at(i);
      if (v >= 0) ok = tris.push_back(v);
      if (tris.count() > kMaxAccelVertices) ok = false;
    }
  } else if (mode == 1) {
    for (int32_t i = 0; i + 1 < count && ok; i += 2) ok = seg(i, i + 1);
  } else if (mode == 2 || mode == 3) {      // a loop or a strip, each piece between restarts
    int32_t start = 0;
    for (int32_t i = 0; i <= count && ok; ++i) {
      if (i < count && index_at(i) >= 0) {
        if (i > start) ok = seg(i - 1, i);
      } else {
        if (mode == 2 && i - start > 2) ok = seg(i - 1, start);
        start = i + 1;
      }
      if (tris.count() > kMaxAccelVertices) ok = false;
    }
  } else if (mode == 4) {
    for (int32_t i = 0; i + 2 < count && ok; i += 3) ok = tri(i, i + 1, i + 2);
  } else {
    int32_t start = 0;
    for (int32_t i = 0; i <= count && ok; ++i) {
      if (i < count && index_at(i) >= 0) {
        if (i >= start + 2) {
          if (mode == 5) ok = ((i - start - 2) & 1) ? tri(i - 1, i - 2, i) : tri(i - 2, i - 1, i);
          else ok = tri(start, i - 1, i);
        }
      } else {
        start = i + 1;
      }
      if (tris.count() > kMaxAccelVertices) ok = false;
    }
  }
  if (!ok) return no("too many vertices");
  if (tris.count() == 0) return true;

  // vertex data: four floats per attribute per vertex (IN[] order, the per-instance ones left out), then four per per-instance attribute per instance.
  // Laid out an attribute at a time: what an attribute is - its buffer, its stride, how its type becomes floats - is worked out once, the buffer's end is
  // checked once against the largest element the draw reads, and the common types (floats, half floats, normalized bytes) are converted in a loop of their own.
  if (instanced && instanced == (nattr >= 32 ? ~0u : (1u << nattr) - 1u)) return no("an instanced draw without a per-vertex attribute");
  uint32_t per_vertex = 0, per_instance = 0;
  for (uint32_t k = 0; k < nattr; ++k) ++((instanced & (1u << k)) ? per_instance : per_vertex);
  const uint64_t vertex_count = tris.count(), instance_count = instanced ? static_cast<uint32_t>(instances) : 0u;
  const uint64_t vertex_bytes = vertex_count * per_vertex * 16, instance_bytes = instance_count * per_instance * 16;
  if (!vertices.put_zeros(vertex_bytes + instance_bytes)) return no("out of memory");
  uint32_t largest_vertex = 0;
  for (const int64_t v : tris.view())
    if (static_cast<uint32_t>(v) > largest_vertex) largest_vertex = static_cast<uint32_t>(v);
  {
    // (the lanes of element `e` of the attribute being laid out. Safe: `first_lane` is inside `vertices`, sized above for every element of every attribute, and
    // `step` bytes apart they stay inside it - element e < count of an attribute's `count` elements.)
    uint8_t* const all = vertices.writable_view().data();
    uint32_t vertex_slot = 0, instance_slot = 0;
    for (uint32_t k = 0; k < nattr; ++k) {
      const bool per_inst = (instanced & (1u << k)) != 0;
      const uint64_t count_k = per_inst ? instance_count : vertex_count;
      const uint64_t step = uint64_t{per_inst ? per_instance : per_vertex} * 16;
      uint8_t* const first_lane = all + (per_inst ? vertex_bytes + uint64_t{instance_slot++} * 16 : uint64_t{vertex_slot++} * 16);
      if (count_k == 0) continue;
      // (which element of its array vertex or instance `e` reads: the draw's index, or the instance's number over the divisor after the base instance)
      const uint32_t divisor = per_inst ? attribs[k]->divisor : 1u;
      const auto element = [&](uint64_t e) -> uint32_t { return per_inst ? static_cast<uint32_t>(e) / divisor + desktop.base_instance : static_cast<uint32_t>(tris[e]); };
      // (the same for a whole loop: `body(to, i)` with where element e's lanes go and which element of the array it reads - the choice between
      // vertices and instances made once, not for each element)
      const ArrayView<const int64_t> order = tris.view();
      const uint32_t base_instance = desktop.base_instance;
      const auto each = [&](auto&& body) {
        uint8_t* to = first_lane;
        if (per_inst) {
          for (uint64_t e = 0; e < count_k; ++e, to += step) body(to, static_cast<uint32_t>(e) / divisor + base_instance);
        } else {
          for (const int64_t index : order.first(count_k)) {
            body(to, static_cast<uint32_t>(index));
            to += step;
          }
        }
      };
      const auto put = [&](uint64_t e, const uint32_t lanes[4]) { __builtin_memcpy(first_lane + e * step, lanes, 16); };
      if (!attribs[k]) {
        if (t.attributes[k].slot != kTgsiVertexId) continue;      // (zeros)
        for (uint64_t e = 0; e < count_k; ++e) {
          const uint32_t lanes[4] = {element(e), 0, 0, 0};
          put(e, lanes);
        }
        continue;
      }
      const VertexAttrib& at = *attribs[k];
      const uint8_t convert = t.attributes[k].convert;
      if (!at.enabled) {      // (the attribute's current value, for every element)
        uint32_t lanes[4];
        if (convert != kTgsiAsIs) {
          for (int i = 0; i < 4; ++i) lanes[i] = at.cur_is_int ? static_cast<uint32_t>(at.cur_i[i]) : static_cast<uint32_t>(static_cast<int32_t>(at.cur_f[i]));
        } else {
          for (int i = 0; i < 4; ++i) lanes[i] = f2u(at.cur_is_int ? static_cast<float>(at.cur_i[i]) : at.cur_f[i]);
        }
        for (uint64_t e = 0; e < count_k; ++e) put(e, lanes);
        continue;
      }
      const Buffer* b = buffer_at(at.buffer);
      const uint32_t esize = vertex_attrib_element_bytes(at);
      const uint32_t stride = at.stride ? at.stride : esize;
      const uint32_t largest = per_inst ? static_cast<uint32_t>(count_k - 1) / divisor + desktop.base_instance : largest_vertex;
      if (!b || at.offset + uint64_t{largest} * stride + esize > b->data.size()) return no("an attribute past its buffer");
      // (element `i` of the array: inside the buffer for every i up to `largest`, checked above)
      const uint8_t* const source = b->data.view().data() + at.offset;
      if (convert != kTgsiAsIs) {      // an integer input: read as the CPU reads it, sent as raw integer bits
        for (uint64_t e = 0; e < count_k; ++e) {
          uint32_t lanes[4];
          read_vertex_attrib_int(at, source + uint64_t{element(e)} * stride, lanes);
          put(e, lanes);
        }
        continue;
      }
      const uint32_t comps = at.size < 4 ? at.size : 4u;
      const uint32_t one = f2u(1.0f);
      if (at.type == 0x1406 && !at.bgra) {      // GL_FLOAT: the components as they are, then 0, 0, 1
        // (a loop for each number of components: the copy is of a fixed size)
        switch (comps) {
          case 1: each([&](uint8_t* to, uint32_t i) { float_lanes<1>(source + uint64_t{i} * stride, to); }); break;
          case 2: each([&](uint8_t* to, uint32_t i) { float_lanes<2>(source + uint64_t{i} * stride, to); }); break;
          case 3: each([&](uint8_t* to, uint32_t i) { float_lanes<3>(source + uint64_t{i} * stride, to); }); break;
          default: each([&](uint8_t* to, uint32_t i) { float_lanes<4>(source + uint64_t{i} * stride, to); }); break;
        }
      } else if (at.type == 0x140B && !at.bgra) {      // GL_HALF_FLOAT
        switch (comps) {
          case 1: each([&](uint8_t* to, uint32_t i) { half_lanes<1>(source + uint64_t{i} * stride, to); }); break;
          case 2: each([&](uint8_t* to, uint32_t i) { half_lanes<2>(source + uint64_t{i} * stride, to); }); break;
          case 3: each([&](uint8_t* to, uint32_t i) { half_lanes<3>(source + uint64_t{i} * stride, to); }); break;
          default: each([&](uint8_t* to, uint32_t i) { half_lanes<4>(source + uint64_t{i} * stride, to); }); break;
        }
      } else if (at.type == 0x1401 && at.normalized) {      // GL_UNSIGNED_BYTE, normalized (colours; GL_BGRA puts red and blue the other way round)
        // (four bytes of an element: the common colour, each byte's float from a table; the lanes in the order the array has them, or with red and blue
        // the other way round)
        if (comps == 4) {
          const uint32_t red = at.bgra ? 2 : 0, blue = at.bgra ? 0 : 2;
          each([&](uint8_t* to, uint32_t i) {
            const uint8_t* bytes = source + uint64_t{i} * stride;
            const uint32_t lanes[4] = {kByteFloats.bits[bytes[red]], kByteFloats.bits[bytes[1]], kByteFloats.bits[bytes[blue]], kByteFloats.bits[bytes[3]]};
            __builtin_memcpy(to, lanes, 16);
          });
        } else {
          for (uint64_t e = 0; e < count_k; ++e) {
            const uint8_t* bytes = source + uint64_t{element(e)} * stride;
            uint32_t lanes[4] = {0, 0, 0, one};
            for (uint32_t i = 0; i < comps; ++i) lanes[i] = kByteFloats.bits[bytes[i]];
            if (at.bgra) { const uint32_t r = lanes[0]; lanes[0] = lanes[2]; lanes[2] = r; }
            put(e, lanes);
          }
        }
      } else {
        for (uint64_t e = 0; e < count_k; ++e) {
          uint32_t lanes[4];
          read_vertex_attrib(at, source + uint64_t{element(e)} * stride, lanes);
          put(e, lanes);
        }
      }
    }
  }

  drawn_vertices = tris.count();
  ++hw_stats_.vertex_layouts;
  if (layout_known) hw_vertex_keep(layout_state, layout_data, stamps_known ? layout_stamps : nullptr, drawn_vertices, topology, vertices.view());
  }      // (laid out)
  if (!kept) vertex_data = vertices.view();
  }

  // uniforms: the CONST rows (ProgramObj::hw_constants: zero where no constant is; the constants written into their rows, a stretch of them at a time)
  if (!p.hw_const_planned && !hw_plan_constants(p)) return no("out of memory");
  ByteBuffer& constants = p.hw_constants;
  {
    ByteView rows = constants.writable_view();
    for (const ProgramObj::HwConstRun& r : p.hw_const_runs) {
      if (r.single < 0) {
        const List<uint32_t>& shared = r.stage == 0 ? p.vs_shared : (r.stage == 1 ? p.fs_shared : p.extra[r.stage - 2]->shared);
        ArrayView<const uint32_t> words;
        ByteView into;
        if (!shared.view().try_subview(r.slot, r.words, &words) || !rows.try_subview(r.at, uint64_t{r.words} * 4, &into)) [[unlikely]] return no("uniforms that are not there");
        into.copy_from(words_as_bytes(words));      // (the device reads little-endian words, as they are kept)
        continue;
      }
      const TgsiConstant& c = t.constants[static_cast<uint64_t>(r.single)];
      uint32_t lanes[4] = {0, 0, 0, 0};
      bool have[4] = {false, false, false, false};
      if (c.stage == kTgsiClipPlanes) {      // (the user clip planes, eye space)
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) lanes[i] = f2u(c.slot / 4 < 8 ? desktop.clip_planes[c.slot / 4][i] : 0.0f), have[i] = true;
      } else if (c.stage == kTgsiPatchLevels) {      // (the default tessellation levels: outer, then inner)
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) {
          const uint32_t at = c.slot + i;
          lanes[i] = f2u(at < 4 ? desktop.patch_outer[at] : (at < 6 ? desktop.patch_inner[at - 4] : 0.0f));
          have[i] = true;
        }
      } else if (c.stage == kTgsiAlphaRef) {      // (the alpha test's reference value)
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) lanes[i] = f2u(desktop.alpha_ref), have[i] = true;
      } else if (c.stage == kTgsiPolygonStipple) {      // (one pattern row: four 8-bit chunks, low bits first)
        const uint32_t bits = desktop.polygon_pattern[c.slot < 32 ? c.slot : 0];
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) lanes[i] = f2u(static_cast<float>((bits >> (8 * i)) & 0xFFu)), have[i] = true;
      } else if (c.stage == kTgsiStippleScale) {      // (window coordinates to pattern pixels)
        const float ss = target.ss ? static_cast<float>(target.ss) : 1.0f;
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) lanes[i] = f2u(1.0f / ss), have[i] = true;
      } else {
        const List<uint32_t>& shared = c.stage == 0 ? p.vs_shared : (c.stage == 1 ? p.fs_shared : p.extra[c.stage - 2]->shared);
        for (uint32_t i = 0; i < c.comps && i < 4; ++i) {
          if (c.slot + i >= shared.count()) continue;
          const uint32_t bits = shared[c.slot + i];
          // (integers as their raw bits; booleans as float 0.0 / 1.0)
          lanes[i] = c.convert == kTgsiFromBool ? f2u(bits ? 1.0f : 0.0f) : bits;
          have[i] = true;
        }
      }
      // (a constant fills the lanes it has of its row: the components from 0, as the rows were laid out - a later constant of the same lanes is the one kept)
      for (uint32_t i = 0; i < 4; ++i) {
        if (!have[i]) continue;
        ByteWriter w{rows.subview((uint64_t{c.row} * 4 + i) * 4, 4)};
        w.le32(lanes[i]);
      }
    }
  }

  const float ss = ms_fbo ? 1.0f : static_cast<float>(target.ss);
  AccelState st;
  st.multisample = ms_fbo;
  // the textures: each sampler uniform holds a texture unit
  st.texture_count = static_cast<uint32_t>(t.samplers.count());
  if (st.texture_count > kAccelMaxTextures) return no("too many textures");
  for (uint32_t k = 0; k < st.texture_count; ++k) {
    float params[16];
    const char* texture_why = "a texture the device cannot sample";
    bool sampled;
    if (t.samplers[k].dim == shader::kDimBuffer) {
      AccelTexelBuffer tb;
      sampled = hw_texel_buffer(t.samplers[k], static_cast<uint32_t>(t.samplers[k].slot < p.fs_shared.count() ? p.fs_shared[t.samplers[k].slot] : 0), &tb, &st.samplers[k], params, &texture_why);
      if (sampled) {
        st.texture_buffer_mask |= 1u << k;
        st.texel_buffers[k] = tb;
      }
    } else {
      if (t.samplers[k].slot >= p.fs_shared.count()) return no(texture_why);
      sampled = hw_texture_kept(t.samplers[k], static_cast<uint32_t>(p.fs_shared[t.samplers[k].slot]), &st.textures[k], &st.samplers[k], params, &texture_why);
    }
    if (!sampled) return no(texture_why);
    if (t.samplers[k].params < 0) continue;
    const uint64_t at = uint64_t{static_cast<uint32_t>(t.samplers[k].params)} * 16;      // (its rows: after the uniforms were packed)
    if (at + sizeof params > constants.size()) return no("a texture the device cannot sample");
    ByteView rows = constants.writable_view().subview(at, sizeof params);
    for (uint32_t i = 0; i < 16; ++i) {
      const uint32_t bits = f2u(params[i]);
      for (uint32_t b = 0; b < 4; ++b) rows[uint64_t{i} * 4 + b] = static_cast<uint8_t>(bits >> (8 * b));
    }
  }
  st.vp_x = static_cast<float>(vp_[0]) * ss;
  st.vp_y = static_cast<float>(vp_[1]) * ss;
  st.vp_w = static_cast<float>(vp_[2]) * ss;
  st.vp_h = static_cast<float>(vp_[3]) * ss;
  st.depth_near = depth_n_;
  st.depth_far = depth_f_;
  st.scissor = scissor_test_;
  if (scissor_test_) {
    const uint32_t sc_ss = ms_fbo ? 1u : target.ss;
    st.sc_x = sc_[0] * static_cast<int32_t>(sc_ss);
    st.sc_y = sc_[1] * static_cast<int32_t>(sc_ss);
    st.sc_w = static_cast<uint32_t>(sc_[2]) * sc_ss;
    st.sc_h = static_cast<uint32_t>(sc_[3]) * sc_ss;
  }
  st.cull = cull_ ? (cull_mode_ == 0x404 ? 1 : (cull_mode_ == 0x405 ? 2 : 3)) : 0;
  if (st.cull == 3 && !lines && !points) return true;   // both faces culled: nothing to draw
  if (!lines && !points && desktop.active) {
    const uint8_t front_fill = desktop.polygon_mode_front == 0x1B01 ? 1 : (desktop.polygon_mode_front == 0x1B00 ? 2 : 0);
    const uint8_t back_fill = desktop.polygon_mode_back == 0x1B01 ? 1 : (desktop.polygon_mode_back == 0x1B00 ? 2 : 0);
    if ((front_fill || back_fill) && !limits.polygon_modes) return no("a polygon fill mode");
    if ((front_fill == 2 || back_fill == 2) && !limits.polygon_point) return no("a point polygon fill mode");
    if (front_fill != back_fill && !limits.separate_fill_modes) return no("separate front and back fill modes");
    st.fill_mode = front_fill;
    st.back_fill_mode = back_fill;
    st.separate_fill = front_fill != back_fill;
  }
  st.front_ccw = front_face_ == 0x0901;
  st.depth_test = depth_test;
  st.depth_write = dmask_ && depth;
  st.depth_clamp = desktop.active && desktop.depth_clamp;
  if (fbo && !dcopy) st.depth_test = st.depth_write = false;
  // the stencil test (a framebuffer object's depth-stencil image on the device: one state for both faces)
  bool stencil_writes = false;
  if (stencil_test_) {
    static constexpr uint32_t kOps[8] = {0x1E00, 0, 0x1E01, 0x1E02, 0x1E03, 0x150A, 0x8507, 0x8508};      // (KEEP ZERO REPLACE INCR DECR INVERT INCR_WRAP DECR_WRAP)
    const auto op = [](uint32_t gl, uint8_t* out) {
      for (uint8_t k = 0; k < 8; ++k)
        if (kOps[k] == gl) {
          *out = k;
          return true;
        }
      return false;
    };
    if (sfunc_[0] != sfunc_[1] || sref_[0] != sref_[1] || (smask_[0] & 255) != (smask_[1] & 255) || sfail_[0] != sfail_[1] || sdpfail_[0] != sdpfail_[1] ||
        sdppass_[0] != sdppass_[1] || (swmask_[0] & 255) != (swmask_[1] & 255))
      return no("a stencil test of two faces");
    st.stencil_test = true;
    st.stencil_compare = static_cast<uint8_t>(sfunc_[0] >= 0x0200 && sfunc_[0] <= 0x0207 ? sfunc_[0] - 0x0200 : 7);
    if (!op(sfail_[0], &st.stencil_fail) || !op(sdpfail_[0], &st.stencil_depth_fail) || !op(sdppass_[0], &st.stencil_pass)) return no("a stencil operation");
    st.stencil_reference = static_cast<uint8_t>(sref_[0] < 0 ? 0 : (sref_[0] > 255 ? 255 : sref_[0]));
    st.stencil_read_mask = static_cast<uint8_t>(smask_[0] & 255);
    st.stencil_write_mask = static_cast<uint8_t>(swmask_[0] & 255);
    stencil_writes = st.stencil_write_mask && (st.stencil_fail || st.stencil_depth_fail || st.stencil_pass);
  }
  st.blend = blend_;
  st.topology = topology;
  st.instances = static_cast<uint32_t>(instances);
  if (bias_modes && (po_factor_ != 0 || po_units_ != 0)) {
    st.depth_bias_modes = bias_modes;
    st.depth_bias_factor = po_factor_;
    st.depth_bias_units = po_units_;
  }
  st.instanced = instanced;
  st.patch_vertices = topology == 3 ? desktop.patch_vertices : 0;
  st.clip_mask = desktop.active ? static_cast<uint8_t>(desktop.clip_mask) : 0;
  if (lines || points) st.cull = 0;      // (only polygons are culled)
  if (custom) {
    st.custom_blend = true;
    st.src_rgb = factors[0];
    st.dst_rgb = factors[1];
    st.src_alpha = factors[2];
    st.dst_alpha = factors[3];
    st.op_rgb = ops[0];
    st.op_alpha = ops[1];
    st.color_mask = t.no_color || (fbo && att.color_count == 0) ? 0 : color_mask;
    st.depth_compare = static_cast<uint8_t>(dfunc_ >= 0x0200 && dfunc_ <= 0x0207 ? dfunc_ - 0x0200 : 3);
  }
  // glBlendFunci / glColorMaski / glEnablei(GL_BLEND, i): each colour image's own blending and mask (AccelState::per_target)
  // (a framebuffer object without colour images writes none: its draws keep the mask of 0 above)
  if (desktop.active && (desktop.per_buffer_masks || desktop.per_buffer_blend) && (!fbo || att.color_count > 0)) {
    const uint32_t n = fbo ? att.color_count : 1;
    st.per_target = true;
    for (uint32_t i = 0; i < n && i < kAccelMaxColors; ++i) {
      AccelState::TargetBlend& tb = st.targets[i];
      const DesktopState::BufferBlend& bb = desktop.blend[i];
      tb.blend = desktop.per_buffer_blend ? bb.enabled : blend_;
      const uint32_t sr = desktop.per_buffer_blend ? bb.sr : blend_sr_, dr = desktop.per_buffer_blend ? bb.dr : blend_dr_;
      const uint32_t sa = desktop.per_buffer_blend ? bb.sa : blend_sa_, da = desktop.per_buffer_blend ? bb.da : blend_da_;
      const uint32_t er = desktop.per_buffer_blend ? bb.eq_rgb : blend_eq_rgb_, ea = desktop.per_buffer_blend ? bb.eq_a : blend_eq_a_;
      if (tb.blend) {
        if (!factor(sr, &tb.src_rgb) || !factor(dr, &tb.dst_rgb) || !factor(sa, &tb.src_alpha) || !factor(da, &tb.dst_alpha)) return no("a blend factor");
        if (!equation(er, &tb.op_rgb) || !equation(ea, &tb.op_alpha)) return no("a blend equation");
        for (uint8_t f : {tb.src_rgb, tb.dst_rgb, tb.src_alpha, tb.dst_alpha}) blend_uses_constant |= f >= 11 && f <= 14;
        if (blend_uses_constant && !limits.blend_constant) return no("a blend factor");
      }
      tb.color_mask = t.no_color ? 0 : (desktop.per_buffer_masks ? static_cast<uint8_t>(desktop.color_mask[i] & 15) : color_mask);
    }
    // (target 0 is also the pipeline's own state)
    st.blend = st.targets[0].blend;
    st.src_rgb = st.targets[0].src_rgb;
    st.dst_rgb = st.targets[0].dst_rgb;
    st.src_alpha = st.targets[0].src_alpha;
    st.dst_alpha = st.targets[0].dst_alpha;
    st.op_rgb = st.targets[0].op_rgb;
    st.op_alpha = st.targets[0].op_alpha;
    st.color_mask = st.targets[0].color_mask;
  }
  if (blend_uses_constant) {
    for (int k = 0; k < 4; ++k) st.blend_constant[k] = blend_color_[k];
  }
  // Flat varyings: the device's provoking_last (or the rotation of the primitives when the device cannot select the last vertex)
  st.provoking_last = want_last && limits.provoking_last;
  // Logic operations replace blending
  if (desktop.active && desktop.logic_op) {
    static constexpr uint8_t kLogic[16] = {0, 6, 12, 2, 13, 4, 10, 8, 9, 11, 5, 14, 3, 15, 7, 1};
    const uint32_t gl = desktop.logic_mode >= 0x1500 && desktop.logic_mode <= 0x150F ? desktop.logic_mode - 0x1500 : 3;
    st.logic_op_enable = true;
    st.logic_op = kLogic[gl];
    st.blend = false;
    for (uint32_t i = 0; i < kAccelMaxColors; ++i) st.targets[i].blend = false;
  }
  if (lines && line_width_ > 1.0f) st.line_mode = 2;      // QuadrilateralWide
  if (points) {
    const bool need_points = writes_psize || point_coord_used || (desktop.active && (desktop.point_size != 1.0f || desktop.point_sprite || desktop.point_atten[1] != 0 || desktop.point_atten[2] != 0));
    if (need_points) {
      st.points = true;
      st.point_size = desktop.active ? desktop.point_size : 1.0f;
      st.point_min = 0.0f;
      st.point_max = desktop.active && desktop.point_max > 1.0f ? (desktop.point_max > 256.0f ? 256.0f : desktop.point_max) : 1.0f;
      st.point_lower_left = desktop.active && desktop.point_origin == 0x8CA1;
    }
  }
  st.kept_vertices = kept_device;
  if (use_streams) {
    st.use_streams = true;
    st.streams = streams;
  }
  if (!kept_device && !use_streams) ++hw_stats_.vertex_sends;
  // Transform feedback and rasterizer discard through the device's stream output. The device writes entries one after another from the start of each record
  // with no destination offsets, so layouts with gaps are refused (the caller falls back); the GL bindings' offsets and ends become the stream output range.
  uint32_t tf_used = 0, tf_handle[4] = {}, tf_stride[4] = {}, tf_stream[4] = {};
  Buffer* tf_buf[4] = {};
  uint64_t tf_start[4] = {}, tf_end[4] = {};
  bool tf_draw = false;
  if (tf_active_ || rasterizer_discard_) {
    if (!tf_active_ || p.tf_plan.empty() || t.stream_output.count() == 0) return no("transform feedback without stream outputs");
    uint32_t next[4] = {0, 0, 0, 0};
    for (const TgsiStreamOutput& e : t.stream_output) {
      if (e.buffer >= 4 || e.stream >= 4) return no("a transform feedback output the device cannot take");
      if (e.record_offset != next[e.buffer]) return no("a transform feedback layout the device cannot take");      // (a gap in a record)
      next[e.buffer] += uint32_t{e.component_count} * 4;
    }
    for (uint32_t b = 0; b < 4; ++b) {
      tf_stride[b] = t.stream_output_stride[b];
      if (!next[b]) continue;
      if (tf_stride[b] < next[b] || tf_stride[b] % 4 || tf_stride[b] > 2048) return no("a transform feedback stride the device cannot take");
      const BufferBinding& bb = tf_bindings_[b];
      Buffer* buf = buffer_at(bb.buffer);
      if (!buf) return no("a transform feedback buffer that is not bound");
      if (bb.offset % 4) return no("a transform feedback buffer offset the device cannot take");
      uint64_t end = buf->data.size();
      if (bb.size && bb.offset <= end && bb.size < end - bb.offset) end = bb.offset + bb.size;
      if (bb.offset > end || tf_pos_[b] > end - bb.offset) return no("a transform feedback buffer range the device cannot take");
      end &= ~uint64_t{3};
      const uint64_t start = bb.offset + tf_pos_[b];
      if (start > end) return no("a transform feedback buffer range the device cannot take");
      for (uint32_t c = 0; c < b; ++c)
        if (tf_buf[c] == buf) return no("one buffer in two transform feedback bindings");
      uint32_t handle = 0;
      if (!hw_buffer(*buf, *acc, kAccelBufferStreamOutput, &handle)) return no("a transform feedback buffer on the device");
      tf_buf[b] = buf;
      tf_handle[b] = handle;
      tf_start[b] = start;
      tf_end[b] = end;
      for (const TgsiStreamOutput& e : t.stream_output)
        if (e.buffer == b) {
          tf_stream[b] = e.stream;
          break;
        }
      tf_used |= 1u << b;
    }
    tf_draw = true;
    st.stream_output = true;
    st.rasterizer_discard = rasterizer_discard_;
    st.stream_output_count = 4;
    for (uint32_t b = 0; b < 4; ++b) {
      st.stream_output_buffers[b] = AccelState::StreamOutputBinding{};
      if (tf_used >> b & 1) st.stream_output_buffers[b] = AccelState::StreamOutputBinding{tf_handle[b], tf_start[b], tf_end[b]};
    }
  }
  for (uint32_t row = 0; row < 2; ++row)
    for (uint32_t q : prim_queries_[row]) {
      if (!q) continue;
      const QueryObj* qo = query_at(q);
      if (!qo || !qo->accel_query || !qo->accel_query_owner) return no("a primitive query");
      if (!tf_draw) return no("a primitive query outside transform feedback");
    }
  // After the device draw: the bytes each binding wrote, into the GL buffer, and the positions and vertices captured.
  const auto tf_sync = [&]() -> bool {
    if (!tf_draw) return true;
    uint32_t counted = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      if (!(tf_used >> b & 1)) continue;
      uint64_t filled = tf_start[b];
      if (!acc->stream_output_position(tf_handle[b], &filled) || filled < tf_start[b] || filled > tf_end[b]) return false;
      const uint64_t bytes = filled - tf_start[b];
      Buffer* buf = tf_buf[b];
      if (bytes) {
        if (tf_start[b] > buf->data.size() || bytes > buf->data.size() - tf_start[b]) return false;
        ByteView all = buf->writable().writable_view();
        if (!acc->read_buffer(tf_handle[b], tf_start[b], all.subview(tf_start[b], bytes))) return false;
        buf->hw_stamp = buf->stamp;      // (the CPU copy is the device's now: no upload at the next use)
      }
      tf_pos_[b] += bytes;
      const uint32_t stream = tf_stream[b] & 3;
      if (!(counted & (1u << stream)) && tf_stride[b]) {
        counted |= 1u << stream;
        current_tf()->vertices[stream] += bytes / tf_stride[b];
      }
    }
    return true;
  };
  if (fbo) {
    // (a draw that samples one of its own images is the CPU's: the device refuses it, and nothing is drawn)
    for (uint32_t k = 0; k < st.texture_count; ++k) {
      for (uint32_t i = 0; i < att.color_count; ++i)
        if (att.colors[i] && st.textures[k] == att.colors[i]) return no("a texture the draw also renders into");
      if (dcopy && st.textures[k] == att.depth) return no("a texture the draw also renders into");
    }
    if (!acc->draw_images(att, p.accel_program, st, vertex_data, static_cast<uint32_t>(drawn_vertices), constants.view())) return no(acc->last_failure() ? acc->last_failure() : "the device failed the draw");
    if (!tf_sync()) return no("the stream output results");
    for (uint32_t i = 0; i < att.color_count; ++i) {
      if (!copies[i]) continue;
      copies[i]->set_ahead(true);
      if (copies[i]->samples > 1) copies[i]->cpu_seen = target.color[i]->version();
    }
    if (dcopy && (st.depth_write || stencil_writes)) {
      dcopy->set_ahead(true);
      dcopy->cleared = false;
      if (dcopy->samples > 1) dcopy->cpu_seen = target.depth->version();
    }
    ++version_;
    return true;
  }
  if (!hw_valid_ && !hw_upload(acc)) return no("the device picture is out of date");
  if (depth_test && hw_depth_stale_) return no("the device depth is out of date");      // (the upload's depth was refused)
  if (stencil_test_ && hw_stencil_stale_) return no("the device stencil is out of date");
  if (!acc->draw(hw_target_, p.accel_program, st, vertex_data, static_cast<uint32_t>(drawn_vertices), constants.view())) {
    hw_valid_ = false;   // the device may have drawn part of it: the caller reads the picture back and goes on on the CPU
    return no(acc->last_failure() ? acc->last_failure() : "the device failed the draw");
  }
  if (!tf_sync()) return no("the stream output results");
  hw_ahead_ = true;
  if (st.depth_write || stencil_writes) hw_depth_ahead_ = true;
  all_dirty_ = true;
  ++version_;
  return true;
}

}  // namespace webgl
