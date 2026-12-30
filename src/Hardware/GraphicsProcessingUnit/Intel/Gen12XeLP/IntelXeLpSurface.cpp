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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpSurface.hpp"

namespace hardware::intel_xelp {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kMaxFbSize = 16384;
constexpr uint64_t kPage = 4096;
constexpr uint8_t kMaxCcsMipTailSlot = 11;   // Wa_1207137018 (Gen9Skylake.md 11.2: slots above 11)

constexpr bool valid_samples(uint32_t s) { return s != 0 && s <= 16 && (s & (s - 1)) == 0; }
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }   // a: power of two

// log2 of the bytes per element (0 to 4), or -1.
int bytes_index(uint32_t bits_per_pixel) {
  switch (bits_per_pixel) {
    case 8: return 0;
    case 16: return 1;
    case 32: return 2;
    case 64: return 3;
    case 128: return 4;
    default: return -1;
  }
}

// Gen9Skylake.md 11.2: the Ys and Yf tile shapes in elements, by bytes per element (1, 2, 4, 8, 16).
constexpr uint16_t kYsWidth[5] = {256, 256, 128, 128, 64}, kYsHeight[5] = {256, 128, 128, 64, 64};
constexpr uint16_t kYfWidth[5] = {64, 64, 32, 32, 16}, kYfHeight[5] = {64, 32, 32, 16, 16};
// Ys at 2x, 4x, 8x, 16x divides the horizontal and vertical alignment by these.
constexpr uint8_t kYsMsaaDivW[5] = {1, 2, 2, 4, 4}, kYsMsaaDivH[5] = {1, 1, 2, 2, 4};

struct PlanePlan {
  bool main = false;
  bool ccs = false;
  bool clear_color = false;
  uint32_t main_of = 0;     // CCS: the main plane it covers
  uint32_t width_bytes = 0; // main: the bytes a row needs
  uint32_t rows = 0;        // main: rows (pixels); CCS: from the main plane
};
struct Plan {
  uint32_t planes = 0;
  PlanePlan plane[4];
};

MemStatus plan_of(const XeLpFbRequest& r, Plan* out) {
  if (r.width == 0 || r.height == 0 || r.width > kMaxFbSize || r.height > kMaxFbSize) [[unlikely]] return MemStatus::BadArgument;
  const bool two_plane = r.format != XeLpFbFormat::Packed;
  uint32_t bytes_per_pixel = 0;
  switch (r.format) {
    case XeLpFbFormat::Packed:
      if (r.bits_per_pixel != 8 && r.bits_per_pixel != 16 && r.bits_per_pixel != 32 && r.bits_per_pixel != 64) [[unlikely]]
        return MemStatus::BadArgument;
      bytes_per_pixel = r.bits_per_pixel / 8;
      break;
    case XeLpFbFormat::Nv12: bytes_per_pixel = 1; break;
    case XeLpFbFormat::P01x: bytes_per_pixel = 2; break;
  }
  const bool rc = r.modifier == kModYTiledGen12RcCcs, mc = r.modifier == kModYTiledGen12McCcs, cc = r.modifier == kModYTiledGen12RcCcsCc;
  if (!(rc || mc || cc)) [[unlikely]] return MemStatus::Unsupported;
  if (two_plane && !mc) [[unlikely]] return MemStatus::Unsupported;   // two-plane YUV only with media compression
  Plan p;
  const uint32_t row_bytes = r.width * bytes_per_pixel;
  if (two_plane) {
    // Y, UV (interleaved, half height: 2 x ceil(w / 2) samples per row), Y CCS, UV CCS.
    const uint32_t uv_bytes = 2 * ((r.width + 1) / 2) * bytes_per_pixel;
    p.planes = 4;
    p.plane[0] = {true, false, false, 0, row_bytes, r.height};
    p.plane[1] = {true, false, false, 1, uv_bytes, (r.height + 1) / 2};
    p.plane[2] = {false, true, false, 0, 0, 0};
    p.plane[3] = {false, true, false, 1, 0, 0};
  } else {
    p.planes = cc ? 3 : 2;
    p.plane[0] = {true, false, false, 0, row_bytes, r.height};
    p.plane[1] = {false, true, false, 0, 0, 0};
    if (cc) p.plane[2] = {false, false, true, 0, 0, 0};
  }
  *out = p;
  return MemStatus::Ok;
}

uint64_t main_rows(const PlanePlan& m) { return align_up(m.rows, kYTileRows); }

}  // namespace

// ---------------------------------------------------------------- CCS rules

XeLpCcsVerdict ccs_allowed(const XeLpSurfaceDesc& s) {
  if (s.bits_per_pixel == 0 || !valid_samples(s.samples)) [[unlikely]] return XeLpCcsVerdict::BadArgument;
  if (s.tiling != XeLpTiling::Y && s.tiling != XeLpTiling::Ys) return XeLpCcsVerdict::NotYTiled;
  if ((s.address & (kCcsMainAlign - 1)) != 0) return XeLpCcsVerdict::Misaligned;
  if (s.scanout && (s.pitch % kCcsMainPitchAlign) != 0) return XeLpCcsVerdict::ScanoutPitch;
  const bool d3 = s.dimension == XeLpDimension::D3;
  if (d3 && s.tiling == XeLpTiling::Ys && s.bits_per_pixel >= 64) return XeLpCcsVerdict::Ys3dWide;
  if (s.kind == XeLpSurfaceKind::Depth) {
    if (!s.hiz) return XeLpCcsVerdict::DepthWithoutHiz;
    if (s.hiz_write_through && s.samples > 1) return XeLpCcsVerdict::MultisampledWriteThrough;
  }
  if (s.kind == XeLpSurfaceKind::Stencil && s.samples > 1) return XeLpCcsVerdict::MultisampledStencil;
  if (d3 && s.mip_tail_last_slot != 0xFF && s.mip_tail_last_slot > kMaxCcsMipTailSlot) return XeLpCcsVerdict::MipTailTooLong;
  if (s.atomics) return XeLpCcsVerdict::Atomics;
  return XeLpCcsVerdict::Allowed;
}

bool fast_clear_allowed(const XeLpSurfaceDesc& s) {
  if (ccs_allowed(s) != XeLpCcsVerdict::Allowed || s.dimension == XeLpDimension::D3) return false;
  const bool small = s.width <= 256 && s.height <= 256 && s.bits_per_pixel <= 32;   // Wa_18020603990: cleared slowly
  return !small;
}

bool resolve_in_place_allowed(const XeLpSurfaceDesc& s) { return s.dimension != XeLpDimension::D3; }

bool resolve_before_sampling(const XeLpSurfaceDesc& s, bool fast_cleared) {
  return fast_cleared && s.samples > 1 && (s.bits_per_pixel == 8 || s.bits_per_pixel == 16);
}

XeLpColorAux color_ccs_usage(const XeLpIdentity& identity) {
  const bool early_tgl = identity.subplatform == Subplatform::TigerLake && identity.stepping <= Stepping::C0;
  return (early_tgl || identity.subplatform == Subplatform::Dg1) ? XeLpColorAux::FcvCcsE : XeLpColorAux::CcsE;
}

MemStatus image_alignment(const XeLpSurfaceDesc& s, XeLpAlignment* out) {
  if (out == nullptr || !valid_samples(s.samples)) [[unlikely]] return MemStatus::BadArgument;
  XeLpAlignment a;
  switch (s.kind) {
    case XeLpSurfaceKind::Depth:
      if (s.bits_per_pixel == 16) {
        const bool tall = s.samples == 1 || s.samples == 4 || s.samples == 16;
        a = tall ? XeLpAlignment{8, 8} : XeLpAlignment{16, 4};
      } else {
        a = {8, 4};
      }
      break;
    case XeLpSurfaceKind::Stencil: a = {16, 8}; break;
    case XeLpSurfaceKind::Color:
      if (s.tiling == XeLpTiling::Ys || s.tiling == XeLpTiling::Yf) {
        const int i = bytes_index(s.bits_per_pixel);
        if (i < 0) [[unlikely]] return MemStatus::BadArgument;
        if (s.tiling == XeLpTiling::Ys) {
          const uint32_t m = static_cast<uint32_t>(__builtin_ctz(s.samples));   // 0 to 4
          a = {uint32_t{kYsWidth[i]} / kYsMsaaDivW[m], uint32_t{kYsHeight[i]} / kYsMsaaDivH[m]};
        } else {
          a = {kYfWidth[i], kYfHeight[i]};
        }
      } else if (s.dimension == XeLpDimension::D1 && s.tiling == XeLpTiling::Linear) {
        a = {64, 1};
      } else if (s.block_compressed) {
        a = {4, 4};
      } else {
        a = s.may_have_aux ? XeLpAlignment{16, 4} : XeLpAlignment{4, 4};
      }
      break;
  }
  *out = a;
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- framebuffer modifiers

MemStatus framebuffer_layout(const XeLpFbRequest& request, XeLpFbLayout* out) {
  if (out == nullptr) [[unlikely]] return MemStatus::BadArgument;
  Plan p;
  if (MemStatus s = plan_of(request, &p); s != MemStatus::Ok) [[unlikely]] return s;
  XeLpFbLayout l;
  l.planes = p.planes;
  uint64_t end = 0;
  for (uint32_t i = 0; i < p.planes; ++i) {
    const PlanePlan& pp = p.plane[i];
    XeLpFbPlane& plane = l.plane[i];
    if (pp.main) {
      plane.pitch = static_cast<uint32_t>(align_up(pp.width_bytes, kCcsMainPitchAlign));
      plane.offset = align_up(end, kCcsMainAlign);
      plane.bytes = uint64_t{plane.pitch} * main_rows(pp);
    } else if (pp.ccs) {
      const PlanePlan& m = p.plane[pp.main_of];
      plane.pitch = l.plane[pp.main_of].pitch / kCcsPitchDivisor;
      plane.offset = align_up(end, kPage);
      plane.bytes = uint64_t{plane.pitch} * (main_rows(m) / kYTileRows);
    } else {
      plane.pitch = kClearColorPitch;
      plane.offset = align_up(end, kCcsLineBytes);
      plane.bytes = kFbClearColorBytes;
    }
    end = plane.offset + plane.bytes;
  }
  l.total_bytes = align_up(end, kPage);
  *out = l;
  return MemStatus::Ok;
}

MemStatus check_framebuffer(const XeLpFbRequest& request, const XeLpFbLayout& layout, uint64_t buffer_bytes) {
  Plan p;
  if (MemStatus s = plan_of(request, &p); s != MemStatus::Ok) [[unlikely]] return s;
  if (layout.planes != p.planes) [[unlikely]] return MemStatus::Invalid;
  uint64_t need[4] = {};
  for (uint32_t i = 0; i < p.planes; ++i) {
    const PlanePlan& pp = p.plane[i];
    const XeLpFbPlane& plane = layout.plane[i];
    if (pp.main) {
      if (plane.pitch == 0 || (plane.pitch % kCcsMainPitchAlign) != 0 || plane.pitch < pp.width_bytes) [[unlikely]] return MemStatus::Invalid;
      if ((plane.offset & (kCcsMainAlign - 1)) != 0) [[unlikely]] return MemStatus::Invalid;
      need[i] = uint64_t{plane.pitch} * main_rows(pp);
    } else if (pp.ccs) {
      const XeLpFbPlane& main = layout.plane[pp.main_of];
      if (plane.pitch * uint64_t{kCcsPitchDivisor} != main.pitch || (plane.offset % kCcsLineBytes) != 0) [[unlikely]] return MemStatus::Invalid;
      need[i] = uint64_t{plane.pitch} * (main_rows(p.plane[pp.main_of]) / kYTileRows);
    } else {
      if (plane.pitch == 0 || (plane.pitch % kClearColorPitch) != 0 || (plane.offset % kCcsLineBytes) != 0) [[unlikely]] return MemStatus::Invalid;
      need[i] = kFbClearColorBytes;
    }
    if (need[i] > buffer_bytes || plane.offset > buffer_bytes - need[i]) [[unlikely]] return MemStatus::Invalid;
  }
  for (uint32_t i = 0; i < p.planes; ++i) {
    for (uint32_t j = i + 1; j < p.planes; ++j) {
      const uint64_t a = layout.plane[i].offset, b = layout.plane[j].offset;
      const bool apart = a + need[i] <= b || b + need[j] <= a;   // (no overflow: both ends are inside the buffer)
      if (!apart) [[unlikely]] return MemStatus::Invalid;
    }
  }
  return MemStatus::Ok;
}

// ---------------------------------------------------------------- clear colour

bool write_clear_color(ArrayView<uint8_t> block, const XeLpClearColor& c) {
  if (block.size() < kFbClearColorBytes) [[unlikely]] return false;
  const uint32_t dwords[8] = {c.raw[0],
                              c.raw[1],
                              c.raw[2],
                              c.raw[3],
                              static_cast<uint32_t>(c.converted),
                              static_cast<uint32_t>(c.converted >> 32),
                              static_cast<uint32_t>(c.flags_3d),
                              static_cast<uint32_t>(c.flags_3d >> 32)};
  for (uint32_t i = 0; i < 8; ++i) {
    for (uint32_t b = 0; b < 4; ++b) block[4 * i + b] = static_cast<uint8_t>(dwords[i] >> (8 * b));
  }
  return true;
}

bool read_clear_color(ArrayView<const uint8_t> block, XeLpClearColor* out) {
  if (out == nullptr || block.size() < kFbClearColorBytes) [[unlikely]] return false;
  uint32_t d[8] = {};
  for (uint32_t i = 0; i < 8; ++i) {
    for (uint32_t b = 0; b < 4; ++b) d[i] |= uint32_t{block[4 * i + b]} << (8 * b);
  }
  XeLpClearColor c;
  for (uint32_t i = 0; i < 4; ++i) c.raw[i] = d[i];
  c.converted = uint64_t{d[4]} | (uint64_t{d[5]} << 32);
  c.flags_3d = uint64_t{d[6]} | (uint64_t{d[7]} << 32);
  *out = c;
  return true;
}

}  // namespace hardware::intel_xelp
