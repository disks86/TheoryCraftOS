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

#include "Document/Xps/XpsImage.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "Utility/ByteStream.hpp"

namespace document::xps {

namespace {

int hex(char c) {
  if (uint32_t(c - '0') < 10) return c - '0';
  const char l = static_cast<char>(c | 0x20);
  return uint32_t(l - 'a') < 6 ? l - 'a' + 10 : -1;
}

bool png_resolution(ConstByteView d, double* x, double* y) {
  ByteReader r(d);
  r.skip(8);
  while (r.ok() && r.remaining() >= 12) {
    const uint32_t length = r.be32(), type = r.be32();
    if (length > r.remaining()) return false;
    if (type == 0x70485973u && length >= 9) {   // pHYs
      const uint32_t px = r.be32(), py = r.be32();
      const uint8_t unit = r.u8();
      if (!r.ok() || unit != 1 || px == 0 || py == 0) return false;
      *x = px * 0.0254;
      *y = py * 0.0254;
      return true;
    }
    if (type == 0x49444154u || type == 0x49454E44u) return false;   // IDAT / IEND: pHYs comes before them
    r.skip(uint64_t{length} + 4);
  }
  return false;
}

bool jpeg_resolution(ConstByteView d, double* x, double* y) {
  ByteReader r(d);
  r.skip(2);
  while (r.ok() && r.remaining() >= 4) {
    if (r.u8() != 0xFF) return false;
    const uint8_t marker = r.u8();
    if (marker == 0xD8 || (marker >= 0xD0 && marker <= 0xD7) || marker == 0x01 || marker == 0xFF) continue;
    if (marker == 0xDA || marker == 0xD9) return false;
    const uint16_t length = r.be16();
    if (length < 2 || length - 2u > r.remaining()) return false;
    const ConstByteView segment = r.take(length - 2u);
    if (marker == 0xE0 && segment.size() >= 12 && segment[0] == 'J' && segment[1] == 'F' && segment[2] == 'I' && segment[3] == 'F' && segment[4] == 0) {
      const uint8_t units = segment[7];
      const uint32_t dx = (uint32_t(segment[8]) << 8) | segment[9], dy = (uint32_t(segment[10]) << 8) | segment[11];
      if ((units != 1 && units != 2) || dx == 0 || dy == 0) return false;
      *x = units == 1 ? dx : dx * 2.54;
      *y = units == 1 ? dy : dy * 2.54;
      return true;
    }
  }
  return false;
}

bool tiff_resolution(ConstByteView d, double* x, double* y) {
  if (d.size() < 8) return false;
  const bool le = d[0] == 'I';
  auto u16 = [&](uint64_t at) -> uint32_t {
    ConstByteView v;
    if (!d.try_subview(at, 2, &v)) return 0;
    return le ? (v[0] | uint32_t(v[1]) << 8) : (uint32_t(v[0]) << 8 | v[1]);
  };
  auto u32 = [&](uint64_t at) -> uint32_t {
    ConstByteView v;
    if (!d.try_subview(at, 4, &v)) return 0;
    return le ? (v[0] | uint32_t(v[1]) << 8 | uint32_t(v[2]) << 16 | uint32_t(v[3]) << 24) : (uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | v[3]);
  };
  const uint64_t ifd = u32(4);
  const uint32_t n = u16(ifd);
  double rx = 0, ry = 0;
  uint32_t unit = 2;   // inches unless the file says
  for (uint32_t i = 0; i < n && i < 1000; ++i) {
    const uint64_t e = ifd + 2 + 12ull * i;
    const uint32_t tag = u16(e), type = u16(e + 2);
    if ((tag == 282 || tag == 283) && type == 5) {   // XResolution / YResolution, RATIONAL
      const uint64_t at = u32(e + 8);
      const uint32_t num = u32(at), den = u32(at + 4);
      (tag == 282 ? rx : ry) = den ? static_cast<double>(num) / den : 0;
    } else if (tag == 296) {
      unit = u16(e + 8);
    }
  }
  if (!(rx > 0) || !(ry > 0) || unit == 1) return false;
  *x = unit == 3 ? rx * 2.54 : rx;
  *y = unit == 3 ? ry * 2.54 : ry;
  return true;
}

}  // namespace

bool image_resolution(ConstByteView data, double* dpi_x, double* dpi_y) {
  double x = 0, y = 0;
  bool ok = false;
  switch (media::detect_image_format(data)) {
    case media::ImageFormat::Png: ok = png_resolution(data, &x, &y); break;
    case media::ImageFormat::Jpeg: ok = jpeg_resolution(data, &x, &y); break;
    case media::ImageFormat::Tiff: ok = tiff_resolution(data, &x, &y); break;
    default: break;
  }
  if (!ok || !(x >= 1) || !(y >= 1) || x > 100000 || y > 100000) return false;
  *dpi_x = x;
  *dpi_y = y;
  return true;
}

Status decode_xps_image(ConstByteView data, StringView content_type, media::Image* out, double* dpi_x, double* dpi_y) {
  const bool jxr_magic = data.size() >= 4 && data[0] == 0x49 && data[1] == 0x49 && data[2] == 0xBC;
  if (content_type.trimmed().equals("image/vnd.ms-photo") || jxr_magic) [[unlikely]] return Status::UnsupportedImage;
  media::ImageFormat format = media::ImageFormat::Unknown;
  if (!media::decode_image(data, out, &format) || out->empty()) [[unlikely]] return Status::Damaged;
  *dpi_x = *dpi_y = 96;
  (void)image_resolution(data, dpi_x, dpi_y);
  return Status::Ok;
}

bool deobfuscate_font(StringView part_name, ByteView font) {
  StringView name = part_name;
  const uint64_t slash = name.rfind('/');
  if (slash != StringView::npos) name = name.substr(slash + 1);
  const uint64_t dot = name.find('.');
  if (dot != StringView::npos) name = name.first(dot);
  if (name.starts_with('{') && name.ends_with('}')) name = name.substr(1, name.size() - 2);
  if (name.size() != 36 || font.size() < 32) [[unlikely]] return false;
  for (uint64_t i = 0; i < 36; ++i) {
    const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? name[i] != '-' : hex(name[i]) < 0) [[unlikely]] return false;
  }
  // The GUID's 16 bytes in the order of its binary form (the first three groups little-endian).
  static const uint8_t kMap[16] = {6, 4, 2, 0, 11, 9, 16, 14, 19, 21, 24, 26, 28, 30, 32, 34};
  uint8_t key[16];
  for (uint32_t i = 0; i < 16; ++i) key[i] = static_cast<uint8_t>(hex(name[kMap[i]]) * 16 + hex(name[kMap[i] + 1]));
  for (uint32_t i = 0; i < 16; ++i) {
    font[i] = static_cast<uint8_t>(font[i] ^ key[15 - i]);
    font[i + 16] = static_cast<uint8_t>(font[i + 16] ^ key[15 - i]);
  }
  return true;
}

}  // namespace document::xps
