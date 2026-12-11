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

#include "Network/RemoteDesktop/Rdp/RdpNsc.hpp"
#include "Utility/ByteStream.hpp"

namespace network::remote::rdp {

bool nsc_rle_decode(ConstByteView in, ArrayView<uint8_t> out) {
  const uint64_t size = out.size();
  if (size < 4) [[unlikely]] return false;
  ByteReader r(in);
  uint64_t at = 0;
  while (size - at > 4) {
    const uint8_t value = r.u8();
    if (!r.ok()) [[unlikely]] return false;
    if (size - at == 5) {   // (one byte before the last four: it cannot start a run)
      out[at++] = value;
      continue;
    }
    uint8_t next = 0;
    if (!r.rest().try_get(0, &next) || next != value) {
      out[at++] = value;
      continue;
    }
    r.u8();
    uint64_t length = r.u8();
    if (length < 0xFF) length += 2;
    else length = r.le32();
    if (!r.ok() || length > size - at) [[unlikely]] return false;
    out.subview(at, length).fill(value);
    at += length;
  }
  const ConstByteView last = r.take(4);
  if (!r.ok() || at + 4 != size) [[unlikely]] return false;
  return out.subview(at, 4).copy_from(last);
}

NscStatus nsc_decode(ConstByteView stream, uint32_t width, uint32_t height, List<uint8_t>& scratch, ArrayView<uint32_t> out) {
  if (width == 0 || height == 0 || width > 8192 || height > 8192 || out.size() < uint64_t{width} * height) [[unlikely]] return NscStatus::Corrupt;
  ByteReader r(stream);
  uint32_t counts[4];
  for (uint32_t& c : counts) c = r.le32();
  const uint8_t loss = r.u8(), subsampling = r.u8();
  r.le16();
  if (!r.ok() || loss < 1 || loss > 7 || subsampling > 1) [[unlikely]] return NscStatus::Corrupt;
  // The planes' sizes before the run-length coding.
  const uint64_t rounded_width = (uint64_t{width} + 7) & ~uint64_t{7}, rounded_height = (uint64_t{height} + 1) & ~uint64_t{1};
  const uint64_t luma_width = subsampling ? rounded_width : width;
  const uint64_t chroma_width = subsampling ? rounded_width / 2 : width, chroma_height = subsampling ? rounded_height / 2 : height;
  const uint64_t sizes[4] = {luma_width * height, chroma_width * chroma_height, chroma_width * chroma_height, uint64_t{width} * height};
  const uint64_t total = sizes[0] + sizes[1] + sizes[2] + sizes[3];
  if (scratch.count() < total && !scratch.resize(total)) [[unlikely]] return NscStatus::OutOfMemory;
  ArrayView<uint8_t> planes[4];
  uint64_t offset = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    planes[i] = scratch.view().subview(offset, sizes[i]);
    offset += sizes[i];
    const ConstByteView data = r.take(counts[i]);
    if (!r.ok()) [[unlikely]] return NscStatus::Corrupt;
    if (counts[i] == 0) planes[i].fill(0xFF);
    else if (counts[i] < sizes[i]) {
      if (!nsc_rle_decode(data, planes[i])) [[unlikely]] return NscStatus::Corrupt;
    } else if (!planes[i].copy_from(data.first(sizes[i]))) [[unlikely]] {
      return NscStatus::Corrupt;
    }
  }
  // YCoCg to RGB; Co and Cg are signed bytes, shifted back by ColorLossLevel - 1 (the planes hold them halved, which the formulas expect).
  const uint32_t shift = loss - 1u;
  for (uint32_t y = 0; y < height; ++y) {
    const ArrayView<const uint8_t> luma = planes[0].subview(uint64_t{y} * luma_width, width);
    const uint64_t chroma_row = subsampling ? uint64_t{y / 2} * chroma_width : uint64_t{y} * chroma_width;
    const ArrayView<const uint8_t> co_row = planes[1].subview(chroma_row, chroma_width), cg_row = planes[2].subview(chroma_row, chroma_width);
    const ArrayView<uint32_t> o = out.subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t cx = subsampling ? x / 2 : x;
      const int32_t yy = luma[x];
      const int32_t co = static_cast<int8_t>(static_cast<uint8_t>(co_row[cx] << shift));
      const int32_t cg = static_cast<int8_t>(static_cast<uint8_t>(cg_row[cx] << shift));
      int32_t red = yy + co - cg, green = yy + cg, blue = yy - co - cg;
      red = red < 0 ? 0 : (red > 255 ? 255 : red);
      green = green < 0 ? 0 : (green > 255 ? 255 : green);
      blue = blue < 0 ? 0 : (blue > 255 ? 255 : blue);
      o[x] = 0xFF000000u | static_cast<uint32_t>(red) << 16 | static_cast<uint32_t>(green) << 8 | static_cast<uint32_t>(blue);
    }
  }
  return NscStatus::Ok;
}

}  // namespace network::remote::rdp
