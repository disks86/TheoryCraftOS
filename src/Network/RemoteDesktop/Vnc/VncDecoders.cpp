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

#include "Network/RemoteDesktop/Vnc/VncDecoders.hpp"
#include "Media/Zlib.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::vnc {

namespace {

uint32_t bits_of(uint32_t max) { return max ? 32u - static_cast<uint32_t>(__builtin_clz(max)) : 0; }

// A channel of `max` scaled to 0..255 (rounded).
uint32_t scale(uint32_t value, uint32_t max) { return max == 255 ? value : (value * 255u + max / 2) / max; }

}  // namespace

// --- PixelFormat ---------------------------------------------------------------------------------------------------------------------------

bool PixelFormat::valid() const {
  if (bits_per_pixel != 8 && bits_per_pixel != 16 && bits_per_pixel != 32) return false;
  if (!true_colour || depth == 0 || depth > bits_per_pixel) return false;
  if (red_max == 0 || green_max == 0 || blue_max == 0) return false;
  // Every channel's maximum is all ones (a power of two less one) and lies inside the pixel.
  const uint32_t maxes[3] = {red_max, green_max, blue_max}, shifts[3] = {red_shift, green_shift, blue_shift};
  for (int i = 0; i < 3; ++i) {
    if ((maxes[i] & (maxes[i] + 1)) != 0) return false;
    if (shifts[i] + bits_of(maxes[i]) > bits_per_pixel) return false;
  }
  return true;
}

void PixelFormat::write(uint8_t out[16]) const {
  out[0] = bits_per_pixel;
  out[1] = depth;
  out[2] = big_endian ? 1 : 0;
  out[3] = true_colour ? 1 : 0;
  out[4] = static_cast<uint8_t>(red_max >> 8);
  out[5] = static_cast<uint8_t>(red_max);
  out[6] = static_cast<uint8_t>(green_max >> 8);
  out[7] = static_cast<uint8_t>(green_max);
  out[8] = static_cast<uint8_t>(blue_max >> 8);
  out[9] = static_cast<uint8_t>(blue_max);
  out[10] = red_shift;
  out[11] = green_shift;
  out[12] = blue_shift;
  out[13] = out[14] = out[15] = 0;
}

bool PixelFormat::read(ConstByteView in, PixelFormat* out) {
  ByteReader r(in);
  out->bits_per_pixel = r.u8();
  out->depth = r.u8();
  out->big_endian = r.u8() != 0;
  out->true_colour = r.u8() != 0;
  out->red_max = r.be16();
  out->green_max = r.be16();
  out->blue_max = r.be16();
  out->red_shift = r.u8();
  out->green_shift = r.u8();
  out->blue_shift = r.u8();
  return r.ok() && r.skip(3);
}

uint32_t PixelFormat::load(ConstByteView p) const {
  switch (bits_per_pixel) {
    case 8: return p.size() >= 1 ? p[0] : 0;
    case 16:
      if (p.size() < 2) [[unlikely]] return 0;
      return big_endian ? (uint32_t{p[0]} << 8) | p[1] : p[0] | (uint32_t{p[1]} << 8);
    default:
      if (p.size() < 4) [[unlikely]] return 0;
      return big_endian ? (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]
                        : p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
  }
}

uint32_t PixelFormat::value_to_argb(uint32_t v) const {
  if (red_max == 255 && green_max == 255 && blue_max == 255 && red_shift == 16 && green_shift == 8 && blue_shift == 0) return v | 0xFF000000u;
  const uint32_t r = scale((v >> red_shift) & red_max, red_max);
  const uint32_t g = scale((v >> green_shift) & green_max, green_max);
  const uint32_t b = scale((v >> blue_shift) & blue_max, blue_max);
  return 0xFF000000u | (r << 16) | (g << 8) | b;
}

uint32_t PixelFormat::cpixel_bytes() const {
  if (bits_per_pixel != 32 || depth > 24 || !true_colour) return bytes();
  const uint32_t mask = (uint32_t{red_max} << red_shift) | (uint32_t{green_max} << green_shift) | (uint32_t{blue_max} << blue_shift);
  return (mask <= 0xFFFFFFu || (mask & 0xFFu) == 0) ? 3 : 4;
}

uint32_t PixelFormat::cpixel_to_argb(ConstByteView p) const {
  if (cpixel_bytes() != 3) return to_argb(p);
  if (p.size() < 3) [[unlikely]] return 0xFF000000u;
  const uint32_t mask = (uint32_t{red_max} << red_shift) | (uint32_t{green_max} << green_shift) | (uint32_t{blue_max} << blue_shift);
  uint32_t v;
  if (mask <= 0xFFFFFFu)   // the least significant three bytes, in the pixel's byte order
    v = big_endian ? (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2] : p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16);
  else   // the most significant three
    v = big_endian ? (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) : (uint32_t{p[0]} << 8) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 24);
  return value_to_argb(v);
}

bool PixelFormat::tight_rgb() const { return bits_per_pixel == 32 && depth == 24 && true_colour && red_max == 255 && green_max == 255 && blue_max == 255; }

uint32_t PixelFormat::tpixel_to_argb(ConstByteView p) const {
  if (!tight_rgb()) return to_argb(p);
  if (p.size() < 3) [[unlikely]] return 0xFF000000u;
  return 0xFF000000u | (uint32_t{p[0]} << 16) | (uint32_t{p[1]} << 8) | p[2];
}

PixelFormat PixelFormat::rgb888() { return PixelFormat(); }

PixelFormat PixelFormat::rgb565() {
  PixelFormat f;
  f.bits_per_pixel = 16;
  f.depth = 16;
  f.red_max = 31;
  f.green_max = 63;
  f.blue_max = 31;
  f.red_shift = 11;
  f.green_shift = 5;
  f.blue_shift = 0;
  return f;
}

PixelFormat PixelFormat::bgr233() {
  PixelFormat f;
  f.bits_per_pixel = 8;
  f.depth = 8;
  f.red_max = 7;
  f.green_max = 7;
  f.blue_max = 3;
  f.red_shift = 0;
  f.green_shift = 3;
  f.blue_shift = 6;
  return f;
}

// --- ZlibStream ----------------------------------------------------------------------------------------------------------------------------

bool ZlibStream::inflate(ConstByteView piece, uint64_t max_output) {
  if (!started_) {   // the zlib header (RFC 1950): deflate with a window of at most 32 KiB, no preset dictionary
    if (piece.size() < 2) [[unlikely]] return false;
    const uint32_t cmf = piece[0], flg = piece[1];
    if ((cmf & 0x0F) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) [[unlikely]] return false;
    piece = piece.subview(2);
    started_ = true;
  }
  // Keep only the window matches can reach back into.
  if (buffer_.size() > kWindow) {
    ByteView all = buffer_.writable_view();
    (void)all.copy_from(ConstByteView(all).subview(all.size() - kWindow));
    buffer_.truncate(kWindow);
  }
  history_ = buffer_.size();
  if (!media::inflate_message(piece, &buffer_, max_output, history_)) [[unlikely]] {
    buffer_.truncate(history_);
    return false;
  }
  return true;
}

// --- ZRLE ----------------------------------------------------------------------------------------------------------------------------------

namespace {

// A run length: 1 + the bytes that follow, each 255 meaning that another follows.
bool run_length(ByteReader& r, uint64_t* out) {
  uint64_t length = 1;
  for (;;) {
    const uint8_t b = r.u8();
    if (!r.ok()) [[unlikely]] return false;
    length += b;
    if (b != 255) break;
    if (length > (uint64_t{1} << 32)) [[unlikely]] return false;
  }
  *out = length;
  return true;
}

}  // namespace

bool decode_zrle(ConstByteView data, uint32_t width, uint32_t height, const PixelFormat& format, ArrayView<uint32_t> out, uint64_t* consumed) {
  if (out.size() < uint64_t{width} * height) [[unlikely]] return false;
  ByteReader r(data);
  const uint32_t cp = format.cpixel_bytes();
  uint32_t palette[128];
  for (uint32_t ty = 0; ty < height; ty += 64) {
    const uint32_t th = height - ty < 64 ? height - ty : 64;
    for (uint32_t tx = 0; tx < width; tx += 64) {
      const uint32_t tw = width - tx < 64 ? width - tx : 64;
      const uint64_t count = uint64_t{tw} * th;
      auto at = [&](uint64_t i) -> uint32_t& { return out[uint64_t{ty + static_cast<uint32_t>(i / tw)} * width + tx + i % tw]; };
      const uint8_t sub = r.u8();
      if (!r.ok()) [[unlikely]] return false;
      if (sub == 0) {   // raw CPIXELs
        for (uint64_t i = 0; i < count; ++i) {
          const ConstByteView p = r.take(cp);
          if (!r.ok()) [[unlikely]] return false;
          at(i) = format.cpixel_to_argb(p);
        }
      } else if (sub == 1) {   // one colour
        const ConstByteView p = r.take(cp);
        if (!r.ok()) [[unlikely]] return false;
        const uint32_t c = format.cpixel_to_argb(p);
        for (uint64_t i = 0; i < count; ++i) at(i) = c;
      } else if (sub <= 16) {   // packed palette
        for (uint32_t i = 0; i < sub; ++i) {
          const ConstByteView p = r.take(cp);
          if (!r.ok()) [[unlikely]] return false;
          palette[i] = format.cpixel_to_argb(p);
        }
        const uint32_t bits = sub == 2 ? 1 : sub <= 4 ? 2 : 4;
        const uint32_t row_bytes = (tw * bits + 7) / 8;
        for (uint32_t y = 0; y < th; ++y) {
          const ConstByteView row = r.take(row_bytes);
          if (!r.ok()) [[unlikely]] return false;
          for (uint32_t x = 0; x < tw; ++x) {
            const uint32_t bit = x * bits;
            const uint32_t index = (row[bit / 8] >> (8 - bits - bit % 8)) & ((1u << bits) - 1);
            if (index >= sub) [[unlikely]] return false;
            at(uint64_t{y} * tw + x) = palette[index];
          }
        }
      } else if (sub == 128) {   // plain RLE
        uint64_t i = 0;
        while (i < count) {
          const ConstByteView p = r.take(cp);
          uint64_t length = 0;
          if (!r.ok() || !run_length(r, &length) || length > count - i) [[unlikely]] return false;
          const uint32_t c = format.cpixel_to_argb(p);
          for (const uint64_t end = i + length; i < end; ++i) at(i) = c;
        }
      } else if (sub >= 130) {   // palette RLE
        const uint32_t size = sub - 128u;
        for (uint32_t i = 0; i < size; ++i) {
          const ConstByteView p = r.take(cp);
          if (!r.ok()) [[unlikely]] return false;
          palette[i] = format.cpixel_to_argb(p);
        }
        uint64_t i = 0;
        while (i < count) {
          const uint8_t b = r.u8();
          if (!r.ok()) [[unlikely]] return false;
          const uint32_t index = b & 0x7Fu;
          if (index >= size) [[unlikely]] return false;
          uint64_t length = 1;
          if ((b & 0x80) && !run_length(r, &length)) [[unlikely]] return false;
          if (length > count - i) [[unlikely]] return false;
          for (const uint64_t end = i + length; i < end; ++i) at(i) = palette[index];
        }
      } else {   // 17 to 127 and 129 are not defined
        return false;
      }
    }
  }
  if (consumed) *consumed = r.position();
  return true;
}

// --- Tight ---------------------------------------------------------------------------------------------------------------------------------

uint64_t tight_data_size(uint32_t width, uint32_t height, const PixelFormat& format, uint32_t filter, uint32_t palette_size) {
  if (filter == kTightPalette) return palette_size == 2 ? uint64_t{(width + 7) / 8} * height : uint64_t{width} * height;
  return uint64_t{width} * height * format.tpixel_bytes();
}

bool tight_unfilter(ConstByteView data, uint32_t width, uint32_t height, const PixelFormat& format, uint32_t filter, ArrayView<const uint32_t> palette,
                    ArrayView<uint32_t> out, allocators::IAllocator& scratch) {
  const uint64_t pixels = uint64_t{width} * height;
  if (out.size() < pixels) [[unlikely]] return false;
  if (data.size() < tight_data_size(width, height, format, filter, static_cast<uint32_t>(palette.size()))) [[unlikely]] return false;
  const uint32_t tp = format.tpixel_bytes();
  if (filter == kTightCopy) {
    for (uint64_t i = 0; i < pixels; ++i) out[i] = format.tpixel_to_argb(data.subview(i * tp, tp));
    return true;
  }
  if (filter == kTightPalette) {
    if (palette.size() < 2 || palette.size() > 256) [[unlikely]] return false;
    if (palette.size() == 2) {
      const uint32_t row_bytes = (width + 7) / 8;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) out[uint64_t{y} * width + x] = palette[(data[uint64_t{y} * row_bytes + x / 8] >> (7 - x % 8)) & 1];
      return true;
    }
    for (uint64_t i = 0; i < pixels; ++i) {
      const uint32_t index = data[i];
      if (index >= palette.size()) [[unlikely]] return false;
      out[i] = palette[index];
    }
    return true;
  }
  if (filter != kTightGradient) [[unlikely]] return false;
  // Gradient: each channel predicted from the left, upper and upper-left neighbours (left + up - up-left, clamped), the data adding to it.
  const bool rgb = format.tight_rgb();
  const uint32_t max[3] = {rgb ? 255u : format.red_max, rgb ? 255u : format.green_max, rgb ? 255u : format.blue_max};
  const uint32_t shift[3] = {format.red_shift, format.green_shift, format.blue_shift};
  List<int32_t> previous(scratch), current(scratch);   // the channels of the row above and of this one (x * 3 + c)
  if (!previous.resize(uint64_t{width} * 3) || !current.resize(uint64_t{width} * 3)) [[unlikely]] return false;
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const ConstByteView p = data.subview((uint64_t{y} * width + x) * tp, tp);
      uint32_t delta[3];
      if (rgb) {
        delta[0] = p[0];
        delta[1] = p[1];
        delta[2] = p[2];
      } else {
        const uint32_t v = format.load(p);
        for (int c = 0; c < 3; ++c) delta[c] = (v >> shift[c]) & max[c];
      }
      uint32_t value[3];
      for (int c = 0; c < 3; ++c) {
        const int32_t left = x ? current[(x - 1) * 3u + c] : 0;
        const int32_t up = previous[x * 3u + c];
        const int32_t up_left = x ? previous[(x - 1) * 3u + c] : 0;
        int32_t predicted = left + up - up_left;
        predicted = predicted < 0 ? 0 : predicted > static_cast<int32_t>(max[c]) ? static_cast<int32_t>(max[c]) : predicted;
        value[c] = (static_cast<uint32_t>(predicted) + delta[c]) & max[c];
        current[x * 3u + c] = static_cast<int32_t>(value[c]);
      }
      out[uint64_t{y} * width + x] = 0xFF000000u | (scale(value[0], max[0]) << 16) | (scale(value[1], max[1]) << 8) | scale(value[2], max[2]);
    }
    (void)previous.view().copy_from(ArrayView<const int32_t>(current.view()));
  }
  return true;
}

// --- text ----------------------------------------------------------------------------------------------------------------------------------

bool latin1_to_utf8(ConstByteView text, ByteBuffer* out) {
  for (const uint8_t c : text) {
    if (c < 0x80) {
      if (!out->put8(c)) [[unlikely]] return false;
    } else if (!out->put8(static_cast<uint8_t>(0xC0 | (c >> 6))) || !out->put8(static_cast<uint8_t>(0x80 | (c & 0x3F)))) [[unlikely]] {
      return false;
    }
  }
  return true;
}

namespace {

// The code point at text[*i] (advancing *i), or ~0u for a byte that does not start a valid sequence (one byte is then skipped).
uint32_t next_codepoint(ConstByteView text, uint64_t* i) {
  const uint8_t c = text[*i];
  ++*i;
  if (c < 0x80) return c;
  uint32_t extra, cp, min;
  if ((c & 0xE0) == 0xC0) extra = 1, cp = c & 0x1Fu, min = 0x80;
  else if ((c & 0xF0) == 0xE0) extra = 2, cp = c & 0x0Fu, min = 0x800;
  else if ((c & 0xF8) == 0xF0) extra = 3, cp = c & 0x07u, min = 0x10000;
  else return ~0u;
  if (text.size() - *i < extra) return ~0u;
  for (uint32_t k = 0; k < extra; ++k) {
    const uint8_t t = text[*i + k];
    if ((t & 0xC0) != 0x80) return ~0u;
    cp = (cp << 6) | (t & 0x3Fu);
  }
  if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) return ~0u;
  *i += extra;
  return cp;
}

}  // namespace

bool utf8_to_latin1(ConstByteView text, ByteBuffer* out) {
  uint64_t i = 0;
  while (i < text.size()) {
    const uint32_t cp = next_codepoint(text, &i);
    if (!out->put8(cp <= 0xFF ? static_cast<uint8_t>(cp) : static_cast<uint8_t>('?'))) [[unlikely]] return false;
  }
  return true;
}

bool is_valid_utf8(ConstByteView text) {
  uint64_t i = 0;
  while (i < text.size())
    if (next_codepoint(text, &i) == ~0u) return false;
  return true;
}

// --- the extended clipboard ----------------------------------------------------------------------------------------------------------------

bool parse_clipboard_caps(ConstByteView data, uint32_t flags, ClipboardCaps* out) {
  *out = ClipboardCaps();
  out->flags = flags;
  ByteReader r(data);
  for (uint32_t bit = 0; bit < 16; ++bit)
    if (flags & (1u << bit)) out->sizes[bit] = r.be32();
  return r.ok();
}

bool decode_clipboard_provide(ConstByteView data, uint32_t flags, uint64_t max_size, allocators::IAllocator& allocator, ByteBuffer* text, bool* has_text) {
  text->clear();
  *has_text = false;
  // One stream per message: TigerVNC's ends with a sync flush, libvncserver's is a whole zlib stream (whose Adler-32 is not looked at).
  ZlibStream stream(allocator);
  if (!stream.inflate(data, max_size)) [[unlikely]] return false;
  ByteReader r(stream.output());
  for (uint32_t bit = 0; bit < 16; ++bit) {
    if (!(flags & (1u << bit))) continue;
    const uint32_t size = r.be32();
    const ConstByteView part = r.take(size);
    if (!r.ok()) [[unlikely]] return false;
    if (bit != 0) continue;   // (rtf, html, dib: not asked for, not kept)
    *has_text = true;
    // Up to the terminating NUL (the size includes it); CR LF becomes LF.
    uint64_t end = 0;
    while (end < part.size() && part[end] != 0) ++end;
    const ConstByteView body = part.first(end);
    ByteBuffer utf8(allocator);
    const bool converted = is_valid_utf8(body) ? utf8.append(body) : latin1_to_utf8(body, &utf8);
    if (!converted || !text->reserve_more(utf8.size())) [[unlikely]] return false;
    const ConstByteView u = utf8.view();
    for (uint64_t i = 0; i < u.size(); ++i) {
      const bool crlf = u[i] == '\r' && i + 1 < u.size() && u[i + 1] == '\n';
      if (!crlf && !text->put8(u[i])) [[unlikely]] return false;
    }
  }
  return true;
}

bool encode_clipboard_message(uint32_t flags, ConstByteView payload, ByteBuffer* out) {
  out->clear();
  if (payload.size() > 0x7FFFFFFFu - 4) [[unlikely]] return false;
  const uint32_t length = static_cast<uint32_t>(4 + payload.size());
  const uint32_t negative = 0u - length;   // (the extended form: minus the length)
  const uint8_t head[12] = {6, 0, 0, 0, static_cast<uint8_t>(negative >> 24), static_cast<uint8_t>(negative >> 16), static_cast<uint8_t>(negative >> 8),
                            static_cast<uint8_t>(negative), static_cast<uint8_t>(flags >> 24), static_cast<uint8_t>(flags >> 16), static_cast<uint8_t>(flags >> 8),
                            static_cast<uint8_t>(flags)};
  return out->append(ConstByteView(head, 12)) && out->append(payload);
}

bool encode_clipboard_provide(ConstByteView text, bool has_text, allocators::IAllocator& allocator, ByteBuffer* out) {
  ByteBuffer plain(allocator);
  if (has_text) {
    // The size, then the text with CR LF line ends and a NUL.
    uint64_t lines = 0;   // (line feeds that get a CR: those without one before them)
    uint8_t before = 0;
    for (const uint8_t c : text) {
      lines += (c == '\n') & (before != '\r');
      before = c;
    }
    const uint64_t size = text.size() + lines + 1;
    if (size > 0x7FFFFFFFu) [[unlikely]] return false;
    if (!plain.reserve_more(4 + size)) [[unlikely]] return false;
    bool ok = plain.put8(static_cast<uint8_t>(size >> 24)) && plain.put8(static_cast<uint8_t>(size >> 16)) && plain.put8(static_cast<uint8_t>(size >> 8)) &&
              plain.put8(static_cast<uint8_t>(size));
    uint8_t previous = 0;
    for (const uint8_t c : text) {
      if (c == '\n' && previous != '\r') ok = ok && plain.put8('\r');
      ok = ok && plain.put8(c);
      previous = c;
    }
    if (!ok || !plain.put8(0)) [[unlikely]] return false;
  }
  ByteBuffer compressed(allocator);
  if (!media::deflate(plain.view(), &compressed, 6, allocator)) [[unlikely]] return false;
  return encode_clipboard_message(clip::kProvide | (has_text ? clip::kText : 0), compressed.view(), out);
}

}  // namespace network::remote::vnc
