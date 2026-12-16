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

#include "Document/Pdf/Reader/PdfFilters.hpp"

#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Media/Zlib.hpp"

namespace document::pdf {

bool decode_ascii_hex(ConstByteView in, ByteBuffer* out) {
  int32_t high = -1;
  for (const uint8_t c : in) {
    if (c == '>') break;
    const int32_t d = hex_digit(c);
    if (d < 0) continue;
    if (high >= 0 && !out->put8(static_cast<uint8_t>(high << 4 | d))) [[unlikely]] return false;
    high = high >= 0 ? -1 : d;
  }
  return high < 0 || out->put8(static_cast<uint8_t>(high << 4));
}

bool decode_ascii85(ConstByteView in, ByteBuffer* out) {
  uint32_t value = 0, digits = 0;
  const auto flush = [&](uint32_t bytes) {
    const uint8_t b[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    value = digits = 0;
    return out->append(ConstByteView(b).first(bytes));
  };
  for (const uint8_t c : in) {
    if (c == '~') break;
    if (c == 'z' && digits == 0) {
      if (!flush(4)) [[unlikely]] return false;
      continue;
    }
    if (c < '!' || c > 'u') continue;
    value = value * 85 + (c - '!');   // (a group past 2^32 wraps: it is damaged)
    if (++digits == 5 && !flush(4)) [[unlikely]] return false;
  }
  if (digits < 2) return true;
  const uint32_t bytes = digits - 1;
  for (; digits < 5; ++digits) value = value * 85 + 84;
  return flush(bytes);
}

bool decode_run_length(ConstByteView in, ByteBuffer* out) {
  uint64_t at = 0;
  while (at < in.size() && out->size() < kMaxDecodedBytes) {
    const uint8_t n = in[at++];
    if (n == 128) break;
    if (n < 128) {
      const ConstByteView run = in.dropped(at).at_most(uint64_t{n} + 1);
      if (!out->append(run)) [[unlikely]] return false;
      at += run.size();
    } else if (at < in.size()) {
      const uint8_t v = in[at++];
      if (!out->append_filled(257u - n, [v](ByteView room) { return room.fill(v), true; })) [[unlikely]] return false;
    }
  }
  return true;
}

bool decode_lzw(ConstByteView in, bool early_change, ByteBuffer* out) {
  constexpr uint32_t kClear = 256, kEnd = 257, kCodes = 4096;
  struct Table {
    uint32_t start[kCodes];    // where in the output the text of a code is: what was written when the code was made
    uint32_t length[kCodes];
  };
  ByteBuffer memory(out->allocator());
  ArrayView<Table> tables;
  if (!memory.put_zeros(sizeof(Table)) || !memory.writable_view().try_cast(&tables)) [[unlikely]] return false;
  Table& table = tables[0];
  uint32_t next = 258, width = 9, bits = 0, held = 0;
  uint32_t last_start = 0, last_length = 0;   // of the code before; length 0: none
  uint64_t at = 0;
  while (out->size() < kMaxDecodedBytes) {
    while (held < width && at < in.size()) {
      bits = bits << 8 | in[at++];
      held += 8;
    }
    if (held < width) break;
    const uint32_t code = bits >> (held - width) & ((1u << width) - 1);
    held -= width;
    if (code == kEnd) break;
    if (code == kClear) {
      next = 258;
      width = 9;
      last_length = 0;
      continue;
    }
    const uint32_t start = static_cast<uint32_t>(out->size());
    if (code < 256) {
      if (!out->put8(static_cast<uint8_t>(code))) [[unlikely]] return false;
    } else {
      // A code from the table, or the one that is being made: the text before and its first byte again, which are in the output already.
      const bool known = code < next;
      if (!known && (code != next || last_length == 0)) break;
      const uint32_t from = known ? table.start[code] : last_start, length = known ? table.length[code] : last_length + 1;
      if (!out->append_unwritten(length)) [[unlikely]] return false;
      const ByteView text = out->writable_view();
      for (uint32_t i = 0; i < length; ++i) text[start + i] = text[from + i];   // (byte by byte: they may overlap)
    }
    if (last_length != 0 && next < kCodes) {
      table.start[next] = last_start;
      table.length[next] = last_length + 1;   // (the byte behind the last text is the first of this one)
      ++next;
    }
    last_start = start;
    last_length = static_cast<uint32_t>(out->size()) - start;
    const uint32_t limit = next + early_change;
    width = limit >= 2048 ? 12 : limit >= 1024 ? 11 : limit >= 512 ? 10 : 9;
  }
  return true;
}

bool decode_flate(ConstByteView in, ByteBuffer* out) {
  // (some files have an end of line before the data, left over from the keyword)
  while (!in.empty() && (in[0] == '\r' || in[0] == '\n')) in = in.dropped(1);
  if (media::inflate(in, out, kMaxDecodedBytes)) return true;
  if (out->size() != 0 || in.size() < 2) return true;   // what came before the damage, or a wrong checksum
  (void)media::inflate(in.dropped(2), out, kMaxDecodedBytes, /*raw=*/true);   // a header that is wrong,
  if (out->size() == 0) (void)media::inflate(in, out, kMaxDecodedBytes, /*raw=*/true);   // or none
  return true;
}

namespace {

uint8_t paeth(int32_t a, int32_t b, int32_t c) {
  const int32_t p = a + b - c;
  const int32_t pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
  return static_cast<uint8_t>(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

void undo_png(uint64_t row_bytes, uint64_t step, ByteBuffer* data) {
  const ByteView all = data->writable_view();
  ByteView before;   // the row above, undone
  uint64_t written = 0, at = 0;
  while (at < all.size()) {
    const uint8_t type = all[at++];
    const uint64_t n = row_bytes < all.size() - at ? row_bytes : all.size() - at;   // (the last row may be cut off)
    const ByteView row = all.subview(written, n);
    (void)row.copy_from(all.subview(at, n));
    at += n;
    const auto up = [&](uint64_t i) -> uint8_t { return i < before.size() ? before[i] : 0; };
    switch (type) {
      case 1:
        for (uint64_t i = step; i < n; ++i) row[i] = static_cast<uint8_t>(row[i] + row[i - step]);
        break;
      case 2:
        for (uint64_t i = 0; i < n; ++i) row[i] = static_cast<uint8_t>(row[i] + up(i));
        break;
      case 3:
        for (uint64_t i = 0; i < n; ++i) row[i] = static_cast<uint8_t>(row[i] + ((i >= step ? row[i - step] : 0) + up(i)) / 2);
        break;
      case 4:
        for (uint64_t i = 0; i < n; ++i) row[i] = static_cast<uint8_t>(row[i] + paeth(i >= step ? row[i - step] : 0, up(i), i >= step ? up(i - step) : 0));
        break;
      default: break;
    }
    before = row;
    written += n;
  }
  data->truncate(written);
}

void undo_tiff(uint64_t row_bytes, const PredictorParameters& p, ByteBuffer* data) {
  const uint64_t colors = static_cast<uint64_t>(p.colors), bits = static_cast<uint64_t>(p.bits);
  const ByteView all = data->writable_view();
  for (uint64_t at = 0; at < all.size(); at += row_bytes) {
    const ByteView row = all.dropped(at).at_most(row_bytes);
    if (bits == 8) {
      for (uint64_t i = colors; i < row.size(); ++i) row[i] = static_cast<uint8_t>(row[i] + row[i - colors]);
    } else if (bits == 16) {
      for (uint64_t i = 2 * colors; i + 1 < row.size(); i += 2) {
        const uint32_t sum = (uint32_t{row[i]} << 8 | row[i + 1]) + (uint32_t{row[i - 2 * colors]} << 8 | row[i - 2 * colors + 1]);
        row[i] = static_cast<uint8_t>(sum >> 8);
        row[i + 1] = static_cast<uint8_t>(sum);
      }
    } else {   // samples of 1, 2 or 4 bits
      const uint32_t mask = (1u << bits) - 1;
      const uint64_t samples = row.size() * 8 / bits;
      const auto shift_of = [&](uint64_t i) { return static_cast<uint32_t>(8 - bits - i * bits % 8); };
      for (uint64_t i = colors; i < samples; ++i) {
        const uint32_t left = row[(i - colors) * bits / 8] >> shift_of(i - colors) & mask;
        uint8_t& byte = row[i * bits / 8];
        const uint32_t shift = shift_of(i), sum = ((byte >> shift & mask) + left) & mask;
        byte = static_cast<uint8_t>((byte & ~(mask << shift)) | sum << shift);
      }
    }
  }
}

}  // namespace

void undo_predictor(const PredictorParameters& p, ByteBuffer* data) {
  if (p.predictor < 2 || p.colors < 1 || p.colors > 64 || p.columns < 1 || p.columns > (1 << 24)) return;
  if (p.bits != 1 && p.bits != 2 && p.bits != 4 && p.bits != 8 && p.bits != 16) return;
  const uint64_t pixel_bits = static_cast<uint64_t>(p.colors * p.bits);
  const uint64_t row_bytes = (pixel_bits * static_cast<uint64_t>(p.columns) + 7) / 8;
  if (p.predictor == 2) undo_tiff(row_bytes, p, data);
  else if (p.predictor >= 10) undo_png(row_bytes, (pixel_bits + 7) / 8, data);
}

}  // namespace document::pdf
