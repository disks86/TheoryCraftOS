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

#include "Graphics/Metafile/EmfPlusObjects.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "Utility/Utf16.hpp"

namespace graphics::metafile::emfplus {

namespace {

constexpr uint32_t kMaxBlend = 1u << 16, kMaxRegionNodes = 1u << 16, kMaxPalette = 256;

bool read_blend(ByteReader& r, bool colors, List<BlendStop>* out) {
  const uint32_t count = r.le32();
  if (!r.ok() || count == 0 || count > kMaxBlend || uint64_t{count} * 8 > r.remaining()) [[unlikely]] return false;
  if (!out->resize(count)) [[unlikely]] return false;
  for (BlendStop& s : *out) s.position = dclamp(read_float(r), 0, 1);
  for (BlendStop& s : *out) {
    if (colors) s.color = read_argb(r);
    else s.factor = dclamp(read_float(r), 0, 1);
  }
  return r.ok();
}

bool read_floats(ByteReader& r, List<double>* out, uint32_t limit) {
  const uint32_t count = r.le32();
  if (!r.ok() || count > limit || uint64_t{count} * 4 > r.remaining()) [[unlikely]] return false;
  if (!out->resize(count)) [[unlikely]] return false;
  for (double& d : *out) d = read_float(r);
  return r.ok();
}

// EmfPlusInteger7 (high bit clear, 7 bits) or EmfPlusInteger15 (high bit set, 15 bits big-endian), signed.
bool read_integer_r(ByteReader& r, int32_t* out) {
  const uint8_t b = r.u8();
  if (!r.ok()) [[unlikely]] return false;
  if (!(b & 0x80)) {
    *out = (b & 0x40) ? int32_t(b) - 0x80 : int32_t(b);
    return true;
  }
  const uint8_t c = r.u8();
  if (!r.ok()) [[unlikely]] return false;
  const int32_t v = ((b & 0x7F) << 8) | c;
  *out = (v & 0x4000) ? v - 0x8000 : v;
  return true;
}

}  // namespace

bool read_matrix(ByteReader& r, Matrix* m) {
  m->m11 = read_float(r), m->m12 = read_float(r), m->m21 = read_float(r), m->m22 = read_float(r), m->dx = read_float(r), m->dy = read_float(r);
  return r.ok();
}

bool read_points(ByteReader& r, uint32_t count, bool compressed, bool relative, List<PointF>* out) {
  out->clear();
  if (count > kMaxPoints || (!relative && uint64_t{count} * (compressed ? 4 : 8) > r.remaining()) || (relative && count > r.remaining())) [[unlikely]]
    return false;
  if (!out->reserve(count)) [[unlikely]] return false;
  int32_t x = 0, y = 0;
  for (uint32_t i = 0; i < count; ++i) {
    PointF p;
    if (relative) {
      int32_t dx = 0, dy = 0;
      if (!read_integer_r(r, &dx) || !read_integer_r(r, &dy)) [[unlikely]] return false;
      x += dx, y += dy;
      p = PointF{double(x), double(y)};
    } else if (compressed) {
      p.x = static_cast<int16_t>(r.le16());
      p.y = static_cast<int16_t>(r.le16());
    } else {
      p.x = read_float(r);
      p.y = read_float(r);
    }
    if (!out->push_back(p)) [[unlikely]] return false;
  }
  return r.ok();
}

bool read_rects(ByteReader& r, uint32_t count, bool compressed, List<RectF>* out) {
  out->clear();
  if (uint64_t{count} * (compressed ? 8 : 16) > r.remaining()) [[unlikely]] return false;
  if (!out->reserve(count)) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    RectF q;
    if (compressed) {
      q.x = static_cast<int16_t>(r.le16()), q.y = static_cast<int16_t>(r.le16());
      q.width = static_cast<int16_t>(r.le16()), q.height = static_cast<int16_t>(r.le16());
    } else {
      q.x = read_float(r), q.y = read_float(r), q.width = read_float(r), q.height = read_float(r);
    }
    if (!out->push_back(q)) [[unlikely]] return false;
  }
  return r.ok();
}

bool parse_path(ByteReader& r, Path* out) {
  out->points.clear();
  out->types.clear();
  if (!read_version(r)) [[unlikely]] return false;
  const uint32_t count = r.le32(), flags = r.le32();
  if (!r.ok() || count > kMaxPoints) [[unlikely]] return false;
  const bool relative = flags & 0x0800, compressed = !relative && (flags & 0x4000);
  if (!read_points(r, count, compressed, relative, &out->points)) [[unlikely]] return false;
  if (!out->types.reserve(count)) [[unlikely]] return false;
  if (relative) {   // EmfPlusPathPointTypeRLE: a run count (low 6 bits) and the type
    while (out->types.count() < count) {
      const uint8_t run = r.u8() & 0x3F, type = r.u8();
      if (!r.ok() || run == 0 || run > count - out->types.count()) [[unlikely]] return false;
      for (uint32_t i = 0; i < run; ++i)
        if (!out->types.push_back(type)) [[unlikely]] return false;
    }
  } else {
    const ConstByteView t = r.take(count);
    if (!r.ok() || !out->types.append(t)) [[unlikely]] return false;
  }
  return true;
}

bool flatten_path(const Path& path, const Matrix& m, double tolerance, Polygons* out) {
  const uint64_t n = path.points.count() < path.types.count() ? path.points.count() : path.types.count();
  bool open = false;
  PointF last{0, 0};
  for (uint64_t i = 0; i < n; ++i) {
    const uint8_t type = path.types[i];
    const PointF p = m.apply(path.points[i]);
    const uint8_t kind = type & kPointTypeMask;
    if (kind == kPointStart || !open) {
      if (!out->contours.push_back(Polygons::Contour{static_cast<uint32_t>(out->points.count()), 0, false}) || !out->add(p)) [[unlikely]] return false;
      open = true;
      last = p;
    } else if (kind == kPointBezier && i + 2 < n) {
      const PointF c2 = m.apply(path.points[i + 1]), e = m.apply(path.points[i + 2]);
      if (!add_bezier(out, last, p, c2, e, tolerance)) [[unlikely]] return false;
      last = e;
      i += 2;
    } else {
      if (!out->add(p)) [[unlikely]] return false;
      last = p;
    }
    if (path.types[i] & kPointClose) {
      out->close();
      open = false;
    }
  }
  return true;
}

bool parse_region(ByteReader& r, allocators::IAllocator& allocator, Region* out) {
  out->nodes.clear();
  out->paths.clear();
  if (!read_version(r)) [[unlikely]] return false;
  const uint32_t count = r.le32();   // RegionNodeCount: the nodes below the root
  if (!r.ok() || count >= kMaxRegionNodes) [[unlikely]] return false;
  // The nodes in prefix order: a combining node is followed by its left and its right subtree.
  struct Pending {
    uint32_t node;
    uint8_t slot;   // 0: the root, 1: a left child, 2: a right child
    uint32_t parent;
  };
  List<Pending> stack(allocator);
  if (!stack.push_back(Pending{0, 0, 0})) [[unlikely]] return false;
  while (stack.count() > 0) {
    const Pending p = stack[stack.count() - 1];
    (void)stack.remove_at(stack.count() - 1);
    if (out->nodes.count() > count) [[unlikely]] return false;
    const uint32_t index = static_cast<uint32_t>(out->nodes.count());
    Region::Node node;
    node.type = r.le32();
    if (!r.ok()) [[unlikely]] return false;
    if (p.slot == 1) out->nodes[p.parent].left = index;
    if (p.slot == 2) out->nodes[p.parent].right = index;
    switch (node.type) {
      case kNodeAnd: case kNodeOr: case kNodeXor: case kNodeExclude: case kNodeComplement:
        if (!out->nodes.push_back(node)) [[unlikely]] return false;
        // Right pushed first so that the left subtree comes next.
        if (!stack.push_back(Pending{0, 2, index}) || !stack.push_back(Pending{0, 1, index})) [[unlikely]] return false;
        break;
      case kNodeRect:
        node.rect = RectF{read_float(r), read_float(r), 0, 0};
        node.rect.width = read_float(r);
        node.rect.height = read_float(r);
        if (!r.ok() || !out->nodes.push_back(node)) [[unlikely]] return false;
        break;
      case kNodePath: {
        const uint32_t length = r.le32();
        if (!r.ok() || length > r.remaining()) [[unlikely]] return false;
        ByteReader sub(r.take(length));
        UniquePointer<Path> path = UniquePointer<Path>::make(allocator, allocator);
        if (!path || !parse_path(sub, path.get())) [[unlikely]] return false;
        node.path = static_cast<uint32_t>(out->paths.count());
        if (!out->paths.push_back(static_cast<UniquePointer<Path>&&>(path)) || !out->nodes.push_back(node)) [[unlikely]] return false;
        break;
      }
      case kNodeEmpty: case kNodeInfinite:
        if (!out->nodes.push_back(node)) [[unlikely]] return false;
        break;
      default:
        return false;
    }
  }
  return out->nodes.count() == uint64_t{count} + 1;
}

// --- images -------------------------------------------------------------------------------------------------------------------------

bool decode_pixels(ConstByteView data, uint32_t width, uint32_t height, int32_t stride, uint32_t format, ArrayView<const uint32_t> palette, Bitmap* out) {
  const uint32_t bpp = (format >> 8) & 0xFF;
  if (width == 0 || height == 0 || bpp == 0 || bpp > 64) [[unlikely]] return false;
  const uint64_t row_bytes = (uint64_t{width} * bpp + 7) / 8;
  const uint64_t pitch = static_cast<uint64_t>(stride < 0 ? -int64_t{stride} : int64_t{stride});
  if (pitch < row_bytes || pitch * (height - 1) + row_bytes > data.size()) [[unlikely]] return false;
  if (!out->create(width, height)) [[unlikely]] return false;
  const bool indexed = (format & 0x00010000u) != 0;
  for (uint32_t y = 0; y < height; ++y) {
    const uint64_t src_row = stride < 0 ? uint64_t(height - 1 - y) : y;
    const ConstByteView row = data.subview(src_row * pitch, row_bytes);
    ArrayView<uint32_t> dst = out->pixels.view().subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x) {
      uint32_t argb = 0;
      if (indexed) {
        const uint32_t bit = x * bpp;
        const uint32_t index = (row[bit / 8] >> (8 - bpp - (bit % 8))) & ((1u << bpp) - 1);
        argb = index < palette.size() ? palette[index] : 0xFF000000u;
        dst[x] = premultiply(argb);
        continue;
      }
      const uint64_t at = uint64_t{x} * (bpp / 8);
      switch (format) {
        case 0x00101004: {   // 16bpp grey scale
          const uint32_t g = row[at + 1];
          argb = 0xFF000000u | g << 16 | g << 8 | g;
          break;
        }
        case 0x00021005: {   // RGB555
          const uint32_t v = row[at] | row[at + 1] << 8;
          const uint32_t r5 = (v >> 10) & 31, g5 = (v >> 5) & 31, b5 = v & 31;
          argb = 0xFF000000u | ((r5 << 3) | (r5 >> 2)) << 16 | ((g5 << 3) | (g5 >> 2)) << 8 | ((b5 << 3) | (b5 >> 2));
          break;
        }
        case 0x00021006: {   // RGB565
          const uint32_t v = row[at] | row[at + 1] << 8;
          const uint32_t r5 = (v >> 11) & 31, g6 = (v >> 5) & 63, b5 = v & 31;
          argb = 0xFF000000u | ((r5 << 3) | (r5 >> 2)) << 16 | ((g6 << 2) | (g6 >> 4)) << 8 | ((b5 << 3) | (b5 >> 2));
          break;
        }
        case 0x00061007: {   // ARGB1555
          const uint32_t v = row[at] | row[at + 1] << 8;
          const uint32_t r5 = (v >> 10) & 31, g5 = (v >> 5) & 31, b5 = v & 31;
          argb = ((v & 0x8000) ? 0xFF000000u : 0) | ((r5 << 3) | (r5 >> 2)) << 16 | ((g5 << 3) | (g5 >> 2)) << 8 | ((b5 << 3) | (b5 >> 2));
          break;
        }
        case 0x00021808:   // RGB24: blue, green, red
          argb = 0xFF000000u | uint32_t{row[at + 2]} << 16 | uint32_t{row[at + 1]} << 8 | row[at];
          break;
        case 0x00022009:   // RGB32 (the fourth byte unused)
          argb = 0xFF000000u | uint32_t{row[at + 2]} << 16 | uint32_t{row[at + 1]} << 8 | row[at];
          break;
        case 0x0026200A:   // ARGB32
        case 0x000E200B:   // PARGB32
          argb = uint32_t{row[at + 3]} << 24 | uint32_t{row[at + 2]} << 16 | uint32_t{row[at + 1]} << 8 | row[at];
          break;
        case 0x0010300C:   // RGB48: 16 bits a channel, blue first
          argb = 0xFF000000u | uint32_t{row[at + 5]} << 16 | uint32_t{row[at + 3]} << 8 | row[at + 1];
          break;
        case 0x0034400D:   // ARGB64
        case 0x001A400E:   // PARGB64
          argb = uint32_t{row[at + 7]} << 24 | uint32_t{row[at + 5]} << 16 | uint32_t{row[at + 3]} << 8 | row[at + 1];
          break;
        default:
          return false;
      }
      if (format == 0x000E200B || format == 0x001A400E) {   // already premultiplied: keep the channels within alpha
        const uint32_t a = argb >> 24;
        const auto ch = [&](uint32_t c) { return c > a ? a : c; };
        dst[x] = (a << 24) | ch((argb >> 16) & 0xFF) << 16 | ch((argb >> 8) & 0xFF) << 8 | ch(argb & 0xFF);
      } else {
        dst[x] = premultiply(argb);
      }
    }
  }
  return true;
}

bool parse_image(ByteReader& r, allocators::IAllocator& allocator, Image* out) {
  if (!read_version(r)) [[unlikely]] return false;
  const uint32_t type = r.le32();
  if (!r.ok()) [[unlikely]] return false;
  if (type == 1) {   // ImageDataTypeBitmap: EmfPlusBitmap
    const uint32_t width = r.le32(), height = r.le32();
    const int32_t stride = static_cast<int32_t>(r.le32());
    const uint32_t format = r.le32(), data_type = r.le32();
    if (!r.ok()) [[unlikely]] return false;
    out->is_metafile = false;
    if (data_type == 1) {   // compressed: a PNG, JPEG, GIF, BMP, TIFF, ... file
      media::Image decoded(allocator);
      if (!media::decode_image(r.rest(), &decoded) || decoded.empty()) [[unlikely]] return false;
      if (!out->bitmap.create(decoded.width(), decoded.height())) [[unlikely]] return false;
      const ArrayView<uint32_t> src = decoded.frame(0);
      ArrayView<uint32_t> dst = out->bitmap.pixels.view();
      for (uint64_t i = 0; i < dst.size(); ++i) dst[i] = premultiply(src[i]);
    } else if (data_type == 0) {
      uint32_t palette[kMaxPalette] = {};
      uint32_t colors = 0;
      if (format & 0x00010000u) {   // indexed: an EmfPlusPalette first
        (void)r.le32();   // PaletteStyleFlags (alpha, grey scale, halftone: what the colours already say)
        colors = r.le32();
        if (!r.ok() || colors > kMaxPalette) [[unlikely]] return false;
        for (uint32_t i = 0; i < colors; ++i) palette[i] = read_argb(r);
        if (!r.ok()) [[unlikely]] return false;
      }
      if (!decode_pixels(r.rest(), width, height, stride, format, ArrayView<const uint32_t>(palette, colors), &out->bitmap)) [[unlikely]] return false;
    } else {
      return false;
    }
    out->width = out->bitmap.width;
    out->height = out->bitmap.height;
    return true;
  }
  if (type == 2) {   // ImageDataTypeMetafile: EmfPlusMetafile
    const uint32_t metafile_type = r.le32(), size = r.le32();
    if (!r.ok() || metafile_type < kMetafileWmf || metafile_type > kMetafileEmfPlusDual || size > r.remaining()) [[unlikely]] return false;
    out->is_metafile = true;
    out->metafile_type = metafile_type;
    out->metafile.clear();
    return out->metafile.append(r.take(size));
  }
  return false;
}

// --- custom line caps ---------------------------------------------------------------------------------------------------------------

namespace {
bool cap_path(ByteReader& r, allocators::IAllocator& allocator, Polygons* out) {
  const uint32_t length = r.le32();
  if (!r.ok() || length > r.remaining()) [[unlikely]] return false;
  ByteReader sub(r.take(length));
  Path path(allocator);
  return parse_path(sub, &path) && flatten_path(path, Matrix{}, 0.01, out);
}
}  // namespace

bool parse_custom_cap(ByteReader& r, allocators::IAllocator& allocator, CustomCap* out) {
  if (!read_version(r)) [[unlikely]] return false;
  const uint32_t type = r.le32();
  CapShape& s = out->shape;
  if (type == 0) {   // CustomLineCapDataTypeDefault: EmfPlusCustomLineCapData
    const uint32_t flags = r.le32();
    s.base_cap = static_cast<uint8_t>(r.le32());
    s.base_inset = read_float(r);
    s.stroke_start = static_cast<uint8_t>(r.le32());
    s.stroke_end = static_cast<uint8_t>(r.le32());
    s.stroke_join = static_cast<uint8_t>(r.le32());
    s.stroke_miter = read_float(r);
    s.width_scale = read_float(r);
    r.skip(16);   // FillHotSpot and StrokeHotSpot: reserved, MUST be ignored
    if (!r.ok()) [[unlikely]] return false;
    s.has_fill = flags & 0x01;
    s.has_outline = flags & 0x02;
    if (s.has_fill && !cap_path(r, allocator, &s.fill)) [[unlikely]] return false;
    if (s.has_outline && !cap_path(r, allocator, &s.outline)) [[unlikely]] return false;
    out->arrow = false;
    return true;
  }
  if (type == 1) {   // CustomLineCapDataTypeAdjustableArrow: EmfPlusCustomLineCapArrowData
    const double width = read_float(r), height = read_float(r), middle = read_float(r);
    const uint32_t fill = r.le32();
    s.stroke_start = static_cast<uint8_t>(r.le32());
    s.stroke_end = static_cast<uint8_t>(r.le32());
    s.stroke_join = static_cast<uint8_t>(r.le32());
    s.stroke_miter = read_float(r);
    s.width_scale = read_float(r);
    r.skip(16);
    if (!r.ok()) [[unlikely]] return false;
    // The arrow in cap units: the tip on the end point, the base `height` back along the line, `width` across, its middle pushed `middle`
    // towards the tip.
    const PointF arrow[4] = {{0, 0}, {-width / 2, -height}, {0, -height + middle}, {width / 2, -height}};
    s.has_fill = fill != 0;
    s.has_outline = fill == 0;
    out->arrow = true;
    return (s.has_fill ? s.fill.add_contour(arrow, true) : s.outline.add_contour(arrow, true));
  }
  return false;
}

// --- brushes and pens ---------------------------------------------------------------------------------------------------------------

bool parse_brush(ByteReader& r, allocators::IAllocator& allocator, Brush* out) {
  if (!read_version(r)) [[unlikely]] return false;
  out->type = r.le32();
  if (!r.ok()) [[unlikely]] return false;
  switch (out->type) {
    case kBrushSolid:
      out->color = read_argb(r);
      return r.ok();
    case kBrushHatch:
      out->hatch = r.le32();
      out->color = read_argb(r);
      out->color2 = read_argb(r);
      return r.ok() && out->hatch < 53;
    case kBrushTexture: {
      out->flags = r.le32();
      out->wrap = r.le32();
      if (!r.ok() || out->wrap > 4) [[unlikely]] return false;
      if ((out->flags & kBrushDataTransform) && !read_matrix(r, &out->transform)) [[unlikely]] return false;
      out->texture = UniquePointer<Image>::make(allocator, allocator);
      return out->texture && parse_image(r, allocator, out->texture.get()) && !out->texture->is_metafile;
    }
    case kBrushLinearGradient: {
      out->flags = r.le32();
      out->wrap = r.le32();
      out->rect = RectF{read_float(r), read_float(r), 0, 0};
      out->rect.width = read_float(r);
      out->rect.height = read_float(r);
      out->color = read_argb(r);
      out->color2 = read_argb(r);
      r.skip(8);   // Reserved1, Reserved2
      if (!r.ok() || out->wrap > 4) [[unlikely]] return false;
      if ((out->flags & kBrushDataTransform) && !read_matrix(r, &out->transform)) [[unlikely]] return false;
      out->presets = out->flags & kBrushDataPresetColors;
      if (out->presets && (out->flags & (kBrushDataBlendFactorsH | kBrushDataBlendFactorsV))) [[unlikely]] return false;
      if (out->presets && !read_blend(r, true, &out->blend)) [[unlikely]] return false;
      if ((out->flags & kBrushDataBlendFactorsH) && !read_blend(r, false, &out->blend)) [[unlikely]] return false;
      if ((out->flags & kBrushDataBlendFactorsV) && !read_blend(r, false, &out->blend_v)) [[unlikely]] return false;
      return true;
    }
    case kBrushPathGradient: {
      out->flags = r.le32();
      out->wrap = r.le32();
      out->color = read_argb(r);
      out->centre = PointF{read_float(r), read_float(r)};
      const uint32_t surround = r.le32();
      if (!r.ok() || out->wrap > 4 || surround > kMaxPoints || uint64_t{surround} * 4 > r.remaining()) [[unlikely]] return false;
      if (!out->surround.resize(surround)) [[unlikely]] return false;
      for (uint32_t& c : out->surround) c = read_argb(r);
      if (out->flags & kBrushDataPath) {   // EmfPlusBoundaryPathData
        const uint32_t size = r.le32();
        if (!r.ok() || size > r.remaining()) [[unlikely]] return false;
        ByteReader sub(r.take(size));
        if (!parse_path(sub, &out->boundary_path)) [[unlikely]] return false;
      } else {   // EmfPlusBoundaryPointData
        const uint32_t count = r.le32();
        if (!r.ok() || !read_points(r, count, false, false, &out->boundary)) [[unlikely]] return false;
      }
      if ((out->flags & kBrushDataTransform) && !read_matrix(r, &out->transform)) [[unlikely]] return false;
      out->presets = out->flags & kBrushDataPresetColors;
      if (out->presets && (out->flags & kBrushDataBlendFactorsH)) [[unlikely]] return false;
      if (out->presets && !read_blend(r, true, &out->blend)) [[unlikely]] return false;
      if ((out->flags & kBrushDataBlendFactorsH) && !read_blend(r, false, &out->blend)) [[unlikely]] return false;
      if (out->flags & kBrushDataFocusScales) {   // EmfPlusFocusScaleData: a count (2) and the scales
        const uint32_t count = r.le32();
        out->focus_x = read_float(r);
        out->focus_y = read_float(r);
        if (!r.ok() || count != 2) [[unlikely]] return false;
      }
      return r.ok();
    }
    default:
      return false;
  }
}

bool parse_pen(ByteReader& r, allocators::IAllocator& allocator, Pen* out) {
  if (!read_version(r)) [[unlikely]] return false;
  (void)r.le32();   // Type: MUST be zero
  out->flags = r.le32();
  out->unit = r.le32();
  out->width = read_float(r);
  if (!r.ok() || out->unit > kUnitMillimeter) [[unlikely]] return false;
  const uint32_t f = out->flags;
  if ((f & kPenTransform) && !read_matrix(r, &out->transform)) [[unlikely]] return false;
  if (f & kPenStartCap) out->start_cap = static_cast<uint8_t>(r.le32());
  if (f & kPenEndCap) out->end_cap = static_cast<uint8_t>(r.le32());
  if (f & kPenJoin) out->join = static_cast<uint8_t>(r.le32());
  if (f & kPenMiterLimit) out->miter_limit = read_float(r);
  if (f & kPenLineStyle) out->line_style = r.le32();
  if (f & kPenDashedLineCap) out->dash_cap = static_cast<uint8_t>(r.le32());
  if (f & kPenDashedLineOffset) out->dash_offset = read_float(r);
  if (!r.ok() || out->line_style > 5 || out->join > kJoinMiterClipped) [[unlikely]] return false;
  if ((f & kPenDashedLine) && !read_floats(r, &out->dashes, 1u << 16)) [[unlikely]] return false;
  if (f & kPenNonCenter) out->alignment = r.le32();
  if ((f & kPenCompoundLine) && !read_floats(r, &out->compound, 1u << 16)) [[unlikely]] return false;
  for (int end = 0; end < 2; ++end) {
    if (!(f & (end ? kPenCustomEndCap : kPenCustomStartCap))) continue;
    const uint32_t size = r.le32();
    if (!r.ok() || size > r.remaining()) [[unlikely]] return false;
    ByteReader sub(r.take(size));
    UniquePointer<CustomCap> cap = UniquePointer<CustomCap>::make(allocator, allocator);
    if (!cap || !parse_custom_cap(sub, allocator, cap.get())) [[unlikely]] return false;
    (end ? out->custom_end : out->custom_start) = static_cast<UniquePointer<CustomCap>&&>(cap);
  }
  if (!r.ok()) [[unlikely]] return false;
  return parse_brush(r, allocator, &out->brush);
}

bool parse_font(ByteReader& r, Font* out) {
  if (!read_version(r)) [[unlikely]] return false;
  out->em_size = read_float(r);
  out->unit = r.le32();
  out->style = r.le32();
  (void)r.le32();   // Reserved
  const uint32_t length = r.le32();
  if (!r.ok() || length > 32 || uint64_t{length} * 2 > r.remaining() || out->unit > kUnitMillimeter) [[unlikely]] return false;
  out->family.clear();
  ConstByteView name = r.take(uint64_t{length} * 2);
  for (uint32_t i = 0; i < length; ++i)   // (up to the first NUL)
    if (name[uint64_t{i} * 2] == 0 && name[uint64_t{i} * 2 + 1] == 0) {
      name = name.first(uint64_t{i} * 2);
      break;
    }
  if (!util::append_utf8_from_utf16le(&out->family, name)) [[unlikely]] return false;
  return r.ok();
}

bool parse_string_format(ByteReader& r, StringFormat* out) {
  if (!read_version(r)) [[unlikely]] return false;
  out->flags = r.le32();
  out->language = r.le32();
  out->alignment = r.le32();
  out->line_alignment = r.le32();
  out->digit_substitution = r.le32();
  out->digit_language = r.le32();
  out->first_tab = read_float(r);
  out->hotkey = r.le32();
  out->leading = read_float(r);
  out->trailing = read_float(r);
  out->tracking = read_float(r);
  out->trimming = r.le32();
  const uint32_t tabs = r.le32(), ranges = r.le32();
  if (!r.ok() || out->alignment > 2 || out->line_alignment > 2 || tabs > 4096 || ranges > 4096 || uint64_t{tabs} * 4 + uint64_t{ranges} * 8 > r.remaining())
    [[unlikely]]
    return false;
  if (!out->tabs.resize(tabs) || !out->ranges.resize(uint64_t{ranges} * 2)) [[unlikely]] return false;
  for (double& t : out->tabs) t = read_float(r);
  for (uint32_t& v : out->ranges) v = r.le32();
  return r.ok();
}

bool parse_image_attributes(ByteReader& r, ImageAttributes* out) {
  if (!read_version(r)) [[unlikely]] return false;
  (void)r.le32();   // Reserved1
  out->wrap = r.le32();
  out->clamp = read_argb(r);
  out->object_clamp = r.le32();
  (void)r.le32();   // Reserved2
  return r.ok() && out->wrap <= 4;
}

}  // namespace graphics::metafile::emfplus
