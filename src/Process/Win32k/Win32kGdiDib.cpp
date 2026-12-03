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
#include "Process/Win32k/Win32kGdiInternal.hpp"

// Device-independent bitmaps: BITMAPINFO parsing, DIB sections, CreateDIBitmap, GetDIBits, SetDIBitsToDevice, StretchDIBits and DIB brushes.
namespace process::win32k::gdi {

constexpr uint32_t kMaxDibDimension = 32768;
constexpr uint64_t kMaxDibBytes = 1u << 28;

uint64_t dib_stride(uint32_t width, uint32_t bpp) { return ((uint64_t{width} * bpp + 31) / 32) * 4; }

namespace {

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint32_t le16(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }

}  // namespace

bool read_bitmap_info(Call& c, uint64_t address, uint32_t usage, uint32_t max_info, DibInfo* out, const Dc* dc) {
  uint8_t h[124] = {};
  uint32_t size = 0;
  if (!c.read_u32(address, &size)) [[unlikely]] return false;
  if (size != 12 && size != 40 && size != 52 && size != 56 && size != 108 && size != 124) return false;
  if (max_info != 0 && max_info < size) return false;
  if (!c.read(address, ByteView(h, size))) [[unlikely]] return false;
  out->header_size = size;
  uint32_t clr_entries_size = 4;
  if (size == 12) {
    out->core = true;
    out->width = int32_t(le16(h + 4));
    out->height = int32_t(le16(h + 6));
    out->planes = le16(h + 8);
    out->bpp = le16(h + 10);
    clr_entries_size = 3;
  } else {
    out->width = int32_t(le32(h + 4));
    out->height = int32_t(le32(h + 8));
    out->planes = le16(h + 12);
    out->bpp = le16(h + 14);
    out->compression = le32(h + 16);
    out->size_image = le32(h + 20);
    out->x_ppm = int32_t(le32(h + 24));
    out->y_ppm = int32_t(le32(h + 28));
    out->clr_used = le32(h + 32);
    out->clr_important = le32(h + 36);
  }
  if (out->height < 0) { out->bottom_up = false; out->height = out->height == INT32_MIN ? INT32_MAX : -out->height; }
  else out->bottom_up = true;
  if (out->width <= 0 || out->height <= 0 || uint32_t(out->width) > kMaxDibDimension || uint32_t(out->height) > kMaxDibDimension) return false;
  if (out->planes != 1) return false;
  const uint32_t bpp = out->bpp;
  if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return false;
  if (out->compression > 3) return false;
  if (out->compression == 1 && (bpp != 8 || !out->bottom_up)) return false;
  if (out->compression == 2 && (bpp != 4 || !out->bottom_up)) return false;
  if (out->compression == 3 && bpp != 16 && bpp != 32) return false;
  if (dib_stride(uint32_t(out->width), bpp) * uint32_t(out->height) > kMaxDibBytes) [[unlikely]] return false;
  uint64_t table_at = address + size;
  uint32_t extra = 0;
  if (out->compression == 3) {
    if (size >= 52) { for (int i = 0; i < 3; ++i) out->masks[i] = le32(h + 40 + 4 * i); }
    else {
      uint8_t m[12];
      if (max_info != 0 && max_info < size + 12) return false;
      if (!c.read(address + size, ByteView(m, 12))) [[unlikely]] return false;
      for (int i = 0; i < 3; ++i) out->masks[i] = le32(m + 4 * i);
      extra = 12;
      table_at += 12;
    }
  } else if (size >= 52 && out->compression == 3) {
    for (int i = 0; i < 3; ++i) out->masks[i] = le32(h + 40 + 4 * i);
  }
  uint32_t count = 0;
  if (bpp <= 8) {
    count = out->clr_used ? out->clr_used : (1u << bpp);
    if (count > (1u << bpp)) return false;
  } else if (out->clr_used && usage != 2) {
    count = out->clr_used > 256 ? 256 : out->clr_used;      // an optimisation table for true colour: present but not used
  }
  const uint64_t bytes = usage == 1 ? uint64_t{count} * 2 : uint64_t{count} * clr_entries_size;
  out->colors_bytes = bytes;
  out->bits_offset = uint64_t{size} + extra + bytes;
  if (bpp <= 8) {
    if (usage == 2 || usage == 1) {
      Palette* pal = dc ? find_palette(dc->s.palette) : nullptr;
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t idx = i;
        if (usage == 1) { uint16_t w = 0; if (!c.read_u16(table_at + uint64_t{i} * 2, &w)) [[unlikely]] return false; idx = w; }
        out->colors.push_back(pal && idx < pal->entries.count() ? pal->entries[idx] & 0xFFFFFF : 0);
      }
    } else {
      for (uint32_t i = 0; i < count; ++i) {
        uint8_t q[4] = {};
        if (max_info != 0 && uint64_t{size} + extra + uint64_t{i + 1} * clr_entries_size > max_info) { out->colors.push_back(0); continue; }
        if (!c.read(table_at + uint64_t{i} * clr_entries_size, ByteView(q, clr_entries_size))) [[unlikely]] return false;
        out->colors.push_back(make_rgb(q[2], q[1], q[0]));
      }
    }
    while (out->colors.count() < (1u << bpp)) out->colors.push_back(0);
  }
  return true;
}

namespace {

// A DIB's pixels in a form Surface can read.
struct Decoded {
  explicit Decoded(allocators::IAllocator& a) : buf(a), colors(a) {}
  ByteBuffer buf;
  List<uint32_t> colors;
  Surface s;
};

bool rle_decode(const DibInfo& info, ConstByteView bits, Decoded* out) {
  const uint64_t stride = dib_stride(uint32_t(info.width), info.bpp);
  if (!out->buf.put_zeros(stride * uint32_t(info.height))) [[unlikely]] return false;
  ByteView dst = out->buf.writable_view();
  const bool rle4 = info.compression == 2;
  auto set = [&](int64_t x, int64_t y, uint32_t v) {
    if (x < 0 || y < 0 || x >= info.width || y >= info.height) return;
    if (!rle4) { dst[uint64_t(y) * stride + uint64_t(x)] = uint8_t(v); return; }
    const uint64_t o = uint64_t(y) * stride + uint64_t(x) / 2;
    dst[o] = uint8_t((x & 1) ? ((dst[o] & 0xF0) | (v & 0xF)) : ((dst[o] & 0x0F) | (v << 4)));
  };
  int64_t x = 0, y = 0;
  uint64_t i = 0;
  while (i + 1 < bits.size()) {
    const uint8_t n = bits[i], v = bits[i + 1];
    i += 2;
    if (n > 0) {
      for (uint32_t k = 0; k < n; ++k) set(x + k, y, rle4 ? ((k & 1) ? (v & 0xF) : (v >> 4)) : v);
      x += n;
    } else if (v == 0) { x = 0; ++y; }
    else if (v == 1) break;
    else if (v == 2) { if (i + 1 >= bits.size()) break; x += bits[i]; y += bits[i + 1]; i += 2; }
    else {
      const uint32_t bytes = rle4 ? (v + 1u) / 2 : v;
      if (bytes > bits.size() - i) break;
      for (uint32_t k = 0; k < v; ++k) set(x + k, y, rle4 ? ((k & 1) ? (bits[i + k / 2] & 0xF) : (bits[i + k / 2] >> 4)) : bits[i + k]);
      x += v;
      i += bytes + (bytes & 1);
    }
  }
  return true;
}

bool decode(allocators::IAllocator& al, const DibInfo& info, ConstByteView bits, Decoded* out) {
  const uint64_t stride = dib_stride(uint32_t(info.width), info.bpp);
  (void)al;
  if (info.compression == 1 || info.compression == 2) {
    if (!rle_decode(info, bits, out)) return false;
  } else {
    const uint64_t need = stride * uint32_t(info.height);
    if (bits.size() < need || !out->buf.append(bits.first(need))) [[unlikely]] return false;
  }
  for (uint32_t col : info.colors.view()) out->colors.push_back(col);
  out->s.bytes = out->buf.writable_view();
  out->s.width = info.width;
  out->s.height = info.height;
  out->s.bpp = info.bpp;
  out->s.stride = uint32_t(stride);
  out->s.bottom_up = info.bottom_up || info.compression == 1 || info.compression == 2;
  out->s.colors = ArrayView<const uint32_t>(out->colors.view());
  if (info.compression == 3) for (int i = 0; i < 3; ++i) out->s.masks[i] = info.masks[i];
  return out->s.valid();
}

bool read_bits(Call& c, uint64_t address, const DibInfo& info, uint32_t max_bits, uint32_t usage_rows, ByteBuffer* out) {
  uint64_t size = dib_stride(uint32_t(info.width), info.bpp) * usage_rows;
  if (info.compression == 1 || info.compression == 2) {
    size = info.size_image;
    if (size == 0) size = max_bits;
  }
  if (max_bits != 0 && size > max_bits) size = max_bits;
  if (size > kMaxDibBytes || !out->put_zeros(size)) [[unlikely]] return false;
  return size == 0 || c.read(address, out->writable_view());
}

// Writes `colors` (the colour table of a surface) into BITMAPINFO at `address`, after the header.
bool write_color_table(Call& c, uint64_t address, uint32_t header_size, ArrayView<const uint32_t> colors, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t col = i < colors.size() ? colors[i] : 0;
    if (!c.write_u32(address + header_size + uint64_t{i} * 4, cr_b(col) | cr_g(col) << 8 | cr_r(col) << 16)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace

bool decode_dib(const DibInfo& info, ConstByteView bits, List<uint32_t>* pixels) {
  allocators::IAllocator* al = alloc();
  if (!al) [[unlikely]] return false;
  Decoded d(*al);
  if (!decode(*al, info, bits, &d)) [[unlikely]] return false;
  for (int32_t y = 0; y < info.height; ++y) for (int32_t x = 0; x < info.width; ++x) if (!pixels->push_back(d.s.get(x, y))) [[unlikely]] return false;
  return true;
}

bool bitmap_from_dib(Call& c, Bitmap* b, const DibInfo& info, ConstByteView bits) {
  allocators::IAllocator* al = alloc();
  (void)c;
  if (!al) [[unlikely]] return false;
  Decoded d(*al);
  if (!decode(*al, info, bits, &d)) [[unlikely]] return false;
  dib_sync_in(*b);
  Surface dst = surface_of(*b);
  for (int32_t y = 0; y < b->height && y < info.height; ++y) for (int32_t x = 0; x < b->width && x < info.width; ++x) dst.put(x, y, d.s.get(x, y));
  dib_sync_out(*b);
  return true;
}

namespace {

uint64_t NtGdiCreateDIBSection(Call& c) {
  if (c.arg32(0) && !dc_arg(c, c.arg32(0))) return 0;
  const uint32_t usage = c.arg32(4), header_size = c.arg32(5);
  const uint64_t bits_ptr = c.arg(8);
  const uint64_t section = c.arg(1), offset = c.arg32(2);
  if (section != 0 && offset % 4 != 0) [[unlikely]] return c.fail(kErrorInvalidParameter);      // (the bits of a section begin on a DWORD)
  if (usage > 2) [[unlikely]] return c.fail(kErrorInvalidParameter);
  DibInfo info(*alloc());
  if (!read_bitmap_info(c, c.arg(3), usage, header_size, &info, c.arg32(0) ? find_dc(c.arg32(0)) : nullptr) || info.compression == 1 || info.compression == 2) [[unlikely]] return c.fail(kErrorInvalidParameter);
  const uint64_t bytes = dib_stride(uint32_t(info.width), info.bpp) * uint64_t(uint32_t(info.height));
  uint64_t view = 0, view_address = 0;
  if (section != 0 && !map_section_for_dib(c.process(), section, offset, bytes, &view, &view_address)) [[unlikely]] return c.fail(kErrorInvalidParameter);      // (first: it lets go of the lock)
  Bitmap* b = make_object<Bitmap>(kObjBitmap, c.pid());
  if (!b) [[unlikely]] {
    if (view != 0) unmap_view_later(c.process(), view);
    return c.fail(kErrorNotEnoughMemory);
  }
  b->width = info.width;
  b->height = info.height;
  b->bpp = info.bpp;
  b->dib = true;
  b->bottom_up = info.bottom_up;
  b->compression = info.compression;
  b->stride = uint32_t(dib_stride(uint32_t(info.width), info.bpp));
  b->x_ppm = uint32_t(info.x_ppm); b->y_ppm = uint32_t(info.y_ppm); b->clr_important = info.clr_important;
  b->dib_usage = usage;
  for (int i = 0; i < 3; ++i) b->masks[i] = info.masks[i];
  for (uint32_t col : info.colors.view()) b->colors.push_back(col);
  if (section != 0) use_dib_section_view(c.process(), *b, view, view_address);      // (the bitmap unmaps it from now on)
  if (!b->data.put_zeros(bytes)) [[unlikely]] { destroy_object(b->handle); return c.fail(kErrorNotEnoughMemory); }
  if (section != 0) {      // the bits are the section's, as they are (the program may have drawn into it already, or share it with another)
    b->section_handle = section;
    b->section_offset = uint32_t(offset);
    dib_sync_in(*b);
  } else {
    if (!allocate_dib_memory(c.process(), *b, bytes)) [[unlikely]] { destroy_object(b->handle); return c.fail(kErrorNotEnoughMemory); }
    dib_sync_out(*b);
  }
  if (bits_ptr != 0 && !c.write_u64(bits_ptr, b->user_address)) [[unlikely]] { destroy_object(b->handle); return c.fail(kErrorInvalidParameter); }
  return b->handle;
}

uint64_t NtGdiCreateDIBitmapInternal(Call& c) {
  Dc* dc = c.arg32(0) ? dc_arg(c, c.arg32(0)) : nullptr;
  if (c.arg32(0) && !dc) return 0;
  const int32_t w = c.argi(1), h = c.argi(2);
  const uint32_t init = c.arg32(3), usage = c.arg32(6), max_info = c.arg32(7), max_bits = c.arg32(8);
  if (w < 0 || h < 0) [[unlikely]] return c.fail(kErrorInvalidParameter);
  uint32_t bpp = 32;
  if (dc && dc->memory) if (Bitmap* cur = find_bitmap(dc->bitmap)) bpp = cur->bpp;
  Bitmap* b = (w == 0 || h == 0) ? new_bitmap(c.pid(), 1, 1, 1) : new_bitmap(c.pid(), w, h, bpp);
  if (!b) [[unlikely]] return c.fail(kErrorInvalidParameter);
  if ((init & 4) != 0 && c.arg(5) != 0 && c.arg(4) != 0) {
    DibInfo info(*alloc());
    ByteBuffer bits(*alloc());
    if (!read_bitmap_info(c, c.arg(5), usage, max_info, &info, dc) || !read_bits(c, c.arg(4), info, max_bits, uint32_t(info.height), &bits) || !bitmap_from_dib(c, b, info, bits.view())) [[unlikely]] {
      destroy_object(b->handle);
      return c.fail(kErrorInvalidParameter);
    }
  }
  return b->handle;
}

uint64_t NtGdiGetDIBitsInternal(Call& c) {
  Dc* dc = dc_arg(c, c.arg32(0));
  Bitmap* bm = static_cast<Bitmap*>(find_object(c.arg32(1), kObjBitmap));
  if (!dc || !bm) [[unlikely]] return c.fail(kErrorInvalidHandle);
  const uint32_t start = c.arg32(2), lines = c.arg32(3), usage = c.arg32(6), max_bits = c.arg32(7), max_info = c.arg32(8);
  const uint64_t bits = c.arg(4), info_at = c.arg(5);
  uint8_t hdr[40] = {};
  uint32_t hsize = 0;
  if (info_at == 0 || !c.read_u32(info_at, &hsize) || hsize < 40 || hsize > 124 || !c.read(info_at, ByteView(hdr, 40))) [[unlikely]] return c.fail(kErrorInvalidParameter);
  if (max_info != 0 && max_info < hsize) [[unlikely]] return c.fail(kErrorInvalidParameter);
  uint32_t req_bpp = le16(hdr + 14), req_comp = le32(hdr + 16);
  int32_t req_h = int32_t(le32(hdr + 8));
  dib_sync_in(*bm);
  Surface src = surface_of(*bm);
  if (bits == 0) {      // only the header (and colour table) is wanted
    const uint32_t bpp = req_bpp == 0 ? (bm->bpp == 16 ? 16 : bm->bpp) : req_bpp;
    uint8_t out[40] = {};
    auto p32 = [&](int o, uint32_t v) { for (int i = 0; i < 4; ++i) out[o + i] = uint8_t(v >> (8 * i)); };
    p32(0, hsize); p32(4, uint32_t(bm->width)); p32(8, req_h < 0 ? uint32_t(-bm->height) : uint32_t(bm->height));
    out[12] = 1; out[14] = uint8_t(bpp); out[15] = uint8_t(bpp >> 8);
    p32(16, req_bpp == 0 ? 0 : req_comp);
    p32(20, uint32_t(dib_stride(uint32_t(bm->width), bpp) * uint32_t(bm->height)));
    if (!c.write(info_at + 4, ConstByteView(out + 4, 36))) return 0;
    if (req_bpp == 0 && bpp <= 8 && usage == 0) write_color_table(c, info_at, hsize, src.colors, 1u << bpp);
    return 1;
  }
  if (req_bpp != 1 && req_bpp != 4 && req_bpp != 8 && req_bpp != 16 && req_bpp != 24 && req_bpp != 32) [[unlikely]] return c.fail(kErrorInvalidParameter);
  if (req_comp > 3 || (req_comp == 3 && req_bpp != 16 && req_bpp != 32) || req_comp == 1 || req_comp == 2) [[unlikely]] return c.fail(kErrorInvalidParameter);
  if (start >= uint32_t(bm->height)) return 0;
  uint32_t n = lines;
  if (n > uint32_t(bm->height) - start) n = uint32_t(bm->height) - start;
  if (n == 0) return 0;
  const bool top_down = req_h < 0;
  const uint64_t stride = dib_stride(uint32_t(bm->width), req_bpp);
  const uint64_t total = stride * n;
  if (total > kMaxDibBytes || (max_bits != 0 && total > max_bits)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Decoded out(*alloc());
  if (!out.buf.put_zeros(total)) [[unlikely]] return c.fail(kErrorNotEnoughMemory);
  out.s.bytes = out.buf.writable_view();
  out.s.width = bm->width; out.s.height = int32_t(n); out.s.bpp = req_bpp; out.s.stride = uint32_t(stride); out.s.bottom_up = !top_down;
  if (req_bpp <= 8) {
    if (usage == 0 && req_bpp == bm->bpp && bm->bpp <= 8) { for (uint32_t col : src.colors) out.colors.push_back(col); }
    else if (usage == 0) {
      // the caller's table when it set one, else the default palette of that depth
      List<uint32_t> d(*alloc());
      fill_default_colors(req_bpp, &d);
      for (uint32_t i = 0; i < d.count(); ++i) {
        uint32_t q = 0;
        if (c.read_u32(info_at + hsize + uint64_t{i} * 4, &q) && q != 0) out.colors.push_back(make_rgb((q >> 16) & 0xFF, (q >> 8) & 0xFF, q & 0xFF));
        else out.colors.push_back(d[i]);
      }
    } else {
      Palette* pal = find_palette(dc->s.palette);
      for (uint32_t i = 0; i < (1u << req_bpp); ++i) out.colors.push_back(pal && i < pal->entries.count() ? pal->entries[i] & 0xFFFFFF : 0);
    }
    out.s.colors = ArrayView<const uint32_t>(out.colors.view());
  } else if (req_comp == 3 && c.arg(5) != 0) {
    for (uint32_t i = 0; i < 3; ++i) { uint32_t m = 0; c.read_u32(info_at + hsize + uint64_t{i} * 4, &m); out.s.masks[i] = m; }
  }
  for (uint32_t row = 0; row < n; ++row) {
    // scan lines count from the bottom of the bitmap (top-down requests count from the top)
    const int32_t src_y = top_down ? int32_t(start + row) : bm->height - 1 - int32_t(start + row);
    for (int32_t x = 0; x < bm->width; ++x) out.s.put(x, top_down ? int32_t(row) : int32_t(n - 1 - row), src.get(x, src_y));
  }
  if (!c.write(bits, out.buf.view())) return 0;
  if (req_bpp <= 8 && usage == 0) write_color_table(c, info_at, hsize, out.s.colors, 1u << req_bpp);
  return n;
}

// SetDIBitsToDevice of a 32 bpp BI_RGB DIB onto a 32 bpp surface of the default layout (a swap chain's frame onto a window, the commonest case by far): the pixels
// row by row inside each clip rectangle - what plot_raw would put, pixel by pixel, the same bytes (blue, green, red; the surface keeps its fourth byte).
static bool copy_rows32(Painter& p, Point dest, const DibInfo& info, const Surface& src, int32_t xs, int32_t ys, int32_t cx, int32_t cy, uint32_t start) {
  Surface& dst = p.surface();
  if (src.bpp != 32 || src.masks[0] || src.masks[1] || src.masks[2] || !src.colors.empty() || dst.bpp != 32 || dst.masks[0] || dst.masks[1] || dst.masks[2]) return false;
  // (the destination in the surface's coordinates)
  const int64_t left = int64_t{dest.x} + p.ox(), top = int64_t{dest.y} + p.oy();
  for (const Rect& clip : p.clip().view()) {
    const Rect r = rect_and(rect_and(clip, p.clip_bound()), dst.bounds());
    // (the columns: inside the clip, the destination and the DIB's width)
    int64_t x0 = left > r.left ? left : r.left, x1 = left + cx < r.right ? left + cx : r.right;
    if (int64_t{xs} + (x0 - left) < 0) x0 = left - xs;
    if (int64_t{xs} + (x1 - left) > src.width) x1 = left - xs + src.width;
    if (x0 >= x1) continue;
    const int64_t y0 = top > r.top ? top : r.top, y1 = top + cy < r.bottom ? top + cy : r.bottom;
    for (int64_t y = y0; y < y1; ++y) {
      const int64_t dy = y - top;
      const int64_t scan = info.bottom_up ? int64_t{ys} + cy - 1 - dy : int64_t{ys} + dy;
      if (scan < int64_t{start} || scan >= int64_t{start} + info.height) continue;
      const int64_t sy = info.bottom_up ? info.height - 1 - (scan - start) : scan - start;
      const uint64_t src_row = (src.bottom_up ? uint64_t(src.height - 1 - sy) : uint64_t(sy)) * src.stride;
      const uint64_t dst_row = (dst.bottom_up ? uint64_t(dst.height - 1 - y) : uint64_t(y)) * dst.stride;
      const uint64_t n = uint64_t(x1 - x0);
      ConstByteView from;
      ByteView to;
      if (!ConstByteView(src.bytes).try_subview(src_row + uint64_t(xs + (x0 - left)) * 4, n * 4, &from) || !dst.bytes.try_subview(dst_row + uint64_t(x0) * 4, n * 4, &to)) [[unlikely]] return false;
      for (uint64_t i = 0; i < n * 4; i += 4) {
        to[i] = from[i];
        to[i + 1] = from[i + 1];
        to[i + 2] = from[i + 2];
      }
    }
  }
  p.mark(Rect{dest.x, dest.y, sat_add(dest.x, cx), sat_add(dest.y, cy)});
  return true;
}

uint64_t NtGdiSetDIBitsToDeviceInternal(Call& c) {
  Dc* dc = dc_arg(c, c.arg32(0));
  if (!dc) return 0;
  const int32_t xd = c.argi(1), yd = c.argi(2), cx = int32_t(c.arg32(3)), cy = int32_t(c.arg32(4)), xs = c.argi(5), ys = c.argi(6);
  const uint32_t start = c.arg32(7), lines = c.arg32(8), usage = c.arg32(11), max_bits = c.arg32(12), max_info = c.arg32(13);
  if (cx <= 0 || cy <= 0 || lines == 0) return 0;
  DibInfo info(*alloc());
  if (!read_bitmap_info(c, c.arg(10), usage, max_info, &info, dc)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  const int32_t full_h = info.height;
  info.height = int32_t(lines > uint32_t(info.height) ? uint32_t(info.height) : lines);
  if (info.compression == 1 || info.compression == 2) info.height = full_h;
  ByteBuffer bits(*alloc());
  if (c.arg(9) == 0 || !read_bits(c, c.arg(9), info, max_bits, uint32_t(info.height), &bits)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Decoded d(*alloc());
  if (!decode(*alloc(), info, bits.view(), &d)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Painter p(*dc);
  if (!p.ok()) return lines;
  const Point dest = lp_to_dp(*dc, Point{xd, yd});
  if (copy_rows32(p, dest, info, d.s, xs, ys, cx, cy, start)) return lines;
  for (int32_t dy = 0; dy < cy; ++dy) {
    // destination row dy shows scan line ys + cy - 1 - dy (bottom-up DIB) or ys + dy (top-down)
    const int64_t scan = info.bottom_up ? int64_t{ys} + cy - 1 - dy : int64_t{ys} + dy;
    if (scan < int64_t{start} || scan >= int64_t{start} + info.height) continue;
    const int64_t row_in_buf = info.bottom_up ? scan - start : scan - start;
    const int32_t sy = info.bottom_up ? info.height - 1 - int32_t(row_in_buf) : int32_t(row_in_buf);
    for (int32_t dx = 0; dx < cx; ++dx) {
      const int64_t sx = int64_t{xs} + dx;
      if (sx < 0 || sx >= info.width) continue;
      p.plot_raw(sat_add(dest.x, dx), sat_add(dest.y, dy), d.s.get(int32_t(sx), sy));
    }
  }
  return lines;
}

uint64_t NtGdiStretchDIBitsInternal(Call& c) {
  Dc* dc = dc_arg(c, c.arg32(0));
  if (!dc) return 0;
  const int32_t xd = c.argi(1), yd = c.argi(2), wd = c.argi(3), hd = c.argi(4), xs = c.argi(5), ys = c.argi(6), ws = c.argi(7), hs = c.argi(8);
  const uint32_t usage = c.arg32(11), rop = c.arg32(12), max_info = c.arg32(13), max_bits = c.arg32(14);
  if (ws == 0 || hs == 0 || wd == 0 || hd == 0) return 0;
  DibInfo info(*alloc());
  ByteBuffer bits(*alloc());
  if (!read_bitmap_info(c, c.arg(10), usage, max_info, &info, dc) || c.arg(9) == 0 || !read_bits(c, c.arg(9), info, max_bits, uint32_t(info.height), &bits)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Decoded d(*alloc());
  if (!decode(*alloc(), info, bits.view(), &d)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  if (ws < 0 || hs < 0) [[unlikely]] return c.fail(kErrorInvalidParameter);
  const int32_t top = d.s.bottom_up ? info.height - ys - hs : ys;      // the source rectangle in top-down rows
  const Rect src{xs, top, sat_add(xs, ws), sat_add(top, hs)};
  const Point a = lp_to_dp(*dc, Point{xd, yd}), b = lp_to_dp(*dc, Point{sat_add(xd, wd), sat_add(yd, hd)});
  if (!stretch_surface(*dc, Rect{a.x, a.y, b.x, b.y}, d.s, src, rop, dc->s.text_color, dc->s.bk_color)) return 0;
  return uint32_t(hs);
}

uint64_t NtGdiCreateDIBBrush(Call& c) {
  const uint32_t usage = c.arg32(1), size = c.arg32(2);
  const bool is_8x8 = c.arg_bool(3);
  if (usage > 2 || size < 12) [[unlikely]] return c.fail(kErrorInvalidParameter);
  DibInfo info(*alloc());
  if (!read_bitmap_info(c, c.arg(0), usage, size, &info, nullptr)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  ByteBuffer bits(*alloc());
  if (info.bits_offset >= size) [[unlikely]] return c.fail(kErrorInvalidParameter);
  const uint64_t avail = size - info.bits_offset;
  if (!bits.put_zeros(avail) || !c.read(c.arg(0) + info.bits_offset, bits.writable_view())) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Decoded d(*alloc());
  if (!decode(*alloc(), info, bits.view(), &d)) [[unlikely]] return c.fail(kErrorInvalidParameter);
  Brush* b = make_object<Brush>(kObjBrush, c.pid());
  if (!b) [[unlikely]] return c.fail(kErrorNotEnoughMemory);
  b->style = is_8x8 ? 8 : 5;
  b->usage = usage;
  b->pw = info.width;
  b->ph = info.height;
  b->mono = false;
  for (int32_t y = 0; y < info.height; ++y) for (int32_t x = 0; x < info.width; ++x) if (!b->pattern.push_back(d.s.get(x, y))) [[unlikely]] { destroy_object(b->handle); return c.fail(kErrorNotEnoughMemory); }
  return b->handle;
}

// D3DKMTCreateDCFromMemory: a memory DC whose bitmap is a DIB on the program's own memory (what Direct3D and DirectDraw give out from GetDC: GDI draws
// straight into the surface). D3DKMT_CREATEDCFROMMEMORY, the x64 layout (gdi32 converts a 32-bit program's): pMemory @0, Format @8, Width @12,
// Height @16, Pitch @20, hDeviceDc @24, pColorTable @32 (PALETTEENTRY[256] of a P8 DIB), hDc @40 (out), hBitmap @48 (out). The rows are top-down,
// `Pitch` bytes apart. NTSTATUS.
constexpr uint64_t kStatusOk = 0, kStatusBadParameter = 0xC000000Du, kStatusNoMemory = 0xC0000017u;
uint64_t le64_at(const uint8_t* p) { return uint64_t(le32(p)) | uint64_t(le32(p + 4)) << 32; }

uint64_t NtGdiDdDDICreateDCFromMemory(Call& c) {
  uint8_t p[56] = {};
  if (c.arg(0) == 0 || !c.read(c.arg(0), ByteView(p, sizeof p))) return kStatusBadParameter;
  const uint64_t memory = le64_at(p), colours = le64_at(p + 32);
  const uint32_t format = le32(p + 8), width = le32(p + 12), height = le32(p + 16), pitch = le32(p + 20);
  // (the D3DDDIFORMATs GDI can draw: R8G8B8 20, A8R8G8B8 21, X8R8G8B8 22, R5G6B5 23, X1R5G5B5 24, A1R5G5B5 25, A4R4G4B4 26, X4R4G4B4 30,
  // A2R10G10B10 35, P8 41)
  uint32_t bpp = 0, masks[3] = {0, 0, 0};
  switch (format) {
    case 20: bpp = 24; break;
    case 21: case 22: bpp = 32; break;
    case 23: bpp = 16; masks[0] = 0xF800; masks[1] = 0x07E0; masks[2] = 0x001F; break;
    case 24: case 25: bpp = 16; masks[0] = 0x7C00; masks[1] = 0x03E0; masks[2] = 0x001F; break;
    case 26: case 30: bpp = 16; masks[0] = 0x0F00; masks[1] = 0x00F0; masks[2] = 0x000F; break;
    case 35: bpp = 32; masks[0] = 0x3FF00000u; masks[1] = 0x000FFC00u; masks[2] = 0x000003FFu; break;      // (A2R10G10B10)
    case 41: bpp = 8; break;
    default: return kStatusBadParameter;
  }
  if (memory == 0 || width == 0 || height == 0 || width > 16384 || height > 16384) return kStatusBadParameter;
  if (uint64_t(pitch) < (uint64_t(width) * bpp + 7) / 8) return kStatusBadParameter;
  if (bpp == 8 && colours == 0) return kStatusBadParameter;
  const uint64_t bytes = uint64_t(pitch) * height;
  if (bytes > kMaxDibBytes) return kStatusBadParameter;
  uint32_t table[256] = {};
  if (bpp == 8) {
    uint8_t entries[256 * 4];
    if (!c.read(colours, ByteView(entries, sizeof entries))) return kStatusBadParameter;
    for (uint32_t i = 0; i < 256; ++i) table[i] = make_rgb(entries[4 * i], entries[4 * i + 1], entries[4 * i + 2]);      // (peRed, peGreen, peBlue -> a COLORREF, as every colour table here)
  }
  Bitmap* b = make_object<Bitmap>(kObjBitmap, c.pid());
  if (!b) return kStatusNoMemory;
  b->width = int32_t(width);
  b->height = int32_t(height);
  b->bpp = bpp;
  b->dib = true;
  b->bottom_up = false;
  b->from_memory = true;
  b->compression = masks[0] ? 3 : 0;
  b->stride = pitch;
  b->dib_usage = 0;
  for (int i = 0; i < 3; ++i) b->masks[i] = masks[i];
  if (bpp == 8) for (uint32_t col : table) if (!b->colors.push_back(col)) { destroy_object(b->handle); return kStatusNoMemory; }
  if (!b->data.put_zeros(bytes)) { destroy_object(b->handle); return kStatusNoMemory; }
  // (the bits are the program's memory: not mapped here, so never unmapped with the bitmap)
  b->proc = &c.process();
  b->user_address = memory;
  b->user_mapped = false;
  dib_sync_in(*b);
  Dc* dc = new_dc(c.pid());
  if (!dc) { destroy_object(b->handle); return kStatusNoMemory; }
  dc->memory = true;
  dc->bitmap = default_bitmap_handle();
  if (Object* o = find_object(dc->bitmap)) ++o->selected;
  uint32_t previous = 0;
  if (!dc_select_object(*dc, b, &previous)) { destroy_object(dc->handle); destroy_object(b->handle); return kStatusBadParameter; }
  if (!c.write_u64(c.arg(0) + 40, dc->handle) || !c.write_u64(c.arg(0) + 48, b->handle)) {
    destroy_object(dc->handle);
    destroy_object(b->handle);
    return kStatusBadParameter;
  }
  return kStatusOk;
}

// D3DKMTDestroyDCFromMemory: D3DKMT_DESTROYDCFROMMEMORY { hDc @0, hBitmap @8 }: the DC and its bitmap go (the program's memory stays).
uint64_t NtGdiDdDDIDestroyDCFromMemory(Call& c) {
  uint8_t p[16] = {};
  if (c.arg(0) == 0 || !c.read(c.arg(0), ByteView(p, sizeof p))) return kStatusBadParameter;
  const uint32_t dc = uint32_t(le64_at(p)), bitmap = uint32_t(le64_at(p + 8));
  Object* d = find_object(dc);
  Object* b = find_object(bitmap);
  if (!d || d->type != kObjDc || d->pid != c.pid() || !b || b->type != kObjBitmap || b->pid != c.pid()) return kStatusBadParameter;
  if (Bitmap* bm = find_bitmap(bitmap)) dib_sync_in(*bm);
  destroy_object(dc);
  destroy_object(bitmap);
  return kStatusOk;
}

}  // namespace

void register_dib_services() {
  ::process::win32k::register_handler(WindowsSyscallNumber::NtGdiDdDDICreateDCFromMemory, NtGdiDdDDICreateDCFromMemory);
  ::process::win32k::register_handler(WindowsSyscallNumber::NtGdiDdDDIDestroyDCFromMemory, NtGdiDdDDIDestroyDCFromMemory);
  GDI_REGISTER(CreateDIBSection, NtGdiCreateDIBSection);
  GDI_REGISTER(CreateDIBitmapInternal, NtGdiCreateDIBitmapInternal);
  GDI_REGISTER(GetDIBitsInternal, NtGdiGetDIBitsInternal);
  GDI_REGISTER(SetDIBitsToDeviceInternal, NtGdiSetDIBitsToDeviceInternal);
  GDI_REGISTER(StretchDIBitsInternal, NtGdiStretchDIBitsInternal);
  GDI_REGISTER(CreateDIBBrush, NtGdiCreateDIBBrush);
}

}  // namespace process::win32k::gdi
