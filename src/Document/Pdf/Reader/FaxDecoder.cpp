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

#include "Document/Pdf/Reader/ImageDecoders.hpp"

namespace document::pdf {

namespace {

// ITU-T T.4, tables 2 and 3: the codes of run lengths, written out as they are there.
struct RunCode {
  const char* bits;
  uint16_t run;
};
constexpr RunCode kWhite[] = {
    {"00110101", 0}, {"000111", 1}, {"0111", 2}, {"1000", 3}, {"1011", 4}, {"1100", 5}, {"1110", 6}, {"1111", 7}, {"10011", 8}, {"10100", 9}, {"00111", 10}, {"01000", 11},
    {"001000", 12}, {"000011", 13}, {"110100", 14}, {"110101", 15}, {"101010", 16}, {"101011", 17}, {"0100111", 18}, {"0001100", 19}, {"0001000", 20}, {"0010111", 21}, {"0000011", 22},
    {"0000100", 23}, {"0101000", 24}, {"0101011", 25}, {"0010011", 26}, {"0100100", 27}, {"0011000", 28}, {"00000010", 29}, {"00000011", 30}, {"00011010", 31}, {"00011011", 32},
    {"00010010", 33}, {"00010011", 34}, {"00010100", 35}, {"00010101", 36}, {"00010110", 37}, {"00010111", 38}, {"00101000", 39}, {"00101001", 40}, {"00101010", 41}, {"00101011", 42},
    {"00101100", 43}, {"00101101", 44}, {"00000100", 45}, {"00000101", 46}, {"00001010", 47}, {"00001011", 48}, {"01010010", 49}, {"01010011", 50}, {"01010100", 51}, {"01010101", 52},
    {"00100100", 53}, {"00100101", 54}, {"01011000", 55}, {"01011001", 56}, {"01011010", 57}, {"01011011", 58}, {"01001010", 59}, {"01001011", 60}, {"00110010", 61}, {"00110011", 62},
    {"00110100", 63}, {"11011", 64}, {"10010", 128}, {"010111", 192}, {"0110111", 256}, {"00110110", 320}, {"00110111", 384}, {"01100100", 448}, {"01100101", 512}, {"01101000", 576},
    {"01100111", 640}, {"011001100", 704}, {"011001101", 768}, {"011010010", 832}, {"011010011", 896}, {"011010100", 960}, {"011010101", 1024}, {"011010110", 1088}, {"011010111", 1152},
    {"011011000", 1216}, {"011011001", 1280}, {"011011010", 1344}, {"011011011", 1408}, {"010011000", 1472}, {"010011001", 1536}, {"010011010", 1600}, {"011000", 1664}, {"010011011", 1728}};
constexpr RunCode kBlack[] = {
    {"0000110111", 0}, {"010", 1}, {"11", 2}, {"10", 3}, {"011", 4}, {"0011", 5}, {"0010", 6}, {"00011", 7}, {"000101", 8}, {"000100", 9}, {"0000100", 10}, {"0000101", 11}, {"0000111", 12},
    {"00000100", 13}, {"00000111", 14}, {"000011000", 15}, {"0000010111", 16}, {"0000011000", 17}, {"0000001000", 18}, {"00001100111", 19}, {"00001101000", 20}, {"00001101100", 21},
    {"00000110111", 22}, {"00000101000", 23}, {"00000010111", 24}, {"00000011000", 25}, {"000011001010", 26}, {"000011001011", 27}, {"000011001100", 28}, {"000011001101", 29},
    {"000001101000", 30}, {"000001101001", 31}, {"000001101010", 32}, {"000001101011", 33}, {"000011010010", 34}, {"000011010011", 35}, {"000011010100", 36}, {"000011010101", 37},
    {"000011010110", 38}, {"000011010111", 39}, {"000001101100", 40}, {"000001101101", 41}, {"000011011010", 42}, {"000011011011", 43}, {"000001010100", 44}, {"000001010101", 45},
    {"000001010110", 46}, {"000001010111", 47}, {"000001100100", 48}, {"000001100101", 49}, {"000001010010", 50}, {"000001010011", 51}, {"000000100100", 52}, {"000000110111", 53},
    {"000000111000", 54}, {"000000100111", 55}, {"000000101000", 56}, {"000001011000", 57}, {"000001011001", 58}, {"000000101011", 59}, {"000000101100", 60}, {"000001011010", 61},
    {"000001100110", 62}, {"000001100111", 63}, {"0000001111", 64}, {"000011001000", 128}, {"000011001001", 192}, {"000001011011", 256}, {"000000110011", 320}, {"000000110100", 384},
    {"000000110101", 448}, {"0000001101100", 512}, {"0000001101101", 576}, {"0000001001010", 640}, {"0000001001011", 704}, {"0000001001100", 768}, {"0000001001101", 832},
    {"0000001110010", 896}, {"0000001110011", 960}, {"0000001110100", 1024}, {"0000001110101", 1088}, {"0000001110110", 1152}, {"0000001110111", 1216}, {"0000001010010", 1280},
    {"0000001010011", 1344}, {"0000001010100", 1408}, {"0000001010101", 1472}, {"0000001011010", 1536}, {"0000001011011", 1600}, {"0000001100100", 1664}, {"0000001100101", 1728}};
constexpr RunCode kLong[] = {{"00000001000", 1792}, {"00000001100", 1856}, {"00000001101", 1920}, {"000000010010", 1984}, {"000000010011", 2048}, {"000000010100", 2112}, {"000000010101", 2176},
                             {"000000010110", 2240}, {"000000010111", 2304}, {"000000011100", 2368}, {"000000011101", 2432}, {"000000011110", 2496}, {"000000011111", 2560}};

// Every 13 bits that can come next to the code they begin with: its length in the top 4 bits and the run below them; 0 where no code begins.
constexpr uint32_t kBits = 13;
struct RunTable {
  uint16_t entry[1u << kBits] = {};
  constexpr void add(const RunCode& code) {
    uint32_t value = 0, length = 0;
    for (; code.bits[length]; ++length) value = value << 1 | (code.bits[length] == '1');
    const uint32_t rest = kBits - length;
    for (uint32_t i = 0; i < 1u << rest; ++i) entry[value << rest | i] = static_cast<uint16_t>(length << 12 | code.run);
  }
  template <uint64_t N>
  constexpr explicit RunTable(const RunCode (&codes)[N]) {
    for (const RunCode& c : codes) add(c);
    for (const RunCode& c : kLong) add(c);
  }
};
constexpr RunTable kWhiteTable(kWhite), kBlackTable(kBlack);

struct Bits {
  ConstByteView data;
  uint64_t at = 0;   // in bits
  bool at_end() const { return at >= data.size() * 8; }
  uint32_t peek(uint32_t count) const {   // zeros after the end
    uint32_t v = 0;
    const uint64_t byte = at / 8;
    for (uint32_t i = 0; i < 4; ++i) v = v << 8 | (byte + i < data.size() ? data[byte + i] : 0);
    return v << (at % 8) >> (32 - count);
  }
};

// The length of a run; -1 where the data makes no sense.
int32_t read_run(Bits& bits, bool black) {
  const RunTable& table = black ? kBlackTable : kWhiteTable;
  int32_t total = 0;
  for (;;) {
    const uint16_t e = table.entry[bits.peek(kBits)];
    if (e == 0) return -1;
    bits.at += e >> 12;
    const int32_t run = e & 0xFFF;
    total += run;
    if (run < 64) return total;
    if (total > 1 << 24) return -1;
  }
}

constexpr uint32_t kEndOfLine = 1;   // eleven zeros and a one

}  // namespace

bool decode_fax(ConstByteView data, const FaxParameters& p, ByteBuffer* out, uint64_t* consumed) {
  Bits bits{data};
  const uint32_t columns = p.columns;
  const uint64_t stride = (uint64_t{columns} + 7) / 8;
  // Where the colour changes in the row before and in this one: each ends with entries at `columns`, so that looking ahead needs no checks.
  List<uint32_t> before(out->allocator()), changes(out->allocator());
  if (!before.resize(uint64_t{columns} + 4) || !changes.resize(uint64_t{columns} + 4)) [[unlikely]] return false;
  before.view().fill(columns);
  const uint64_t most_rows = p.rows != 0 ? p.rows : kMaxImagePixels / (columns ? columns : 1);
  uint64_t rows = 0;
  bool ended = false;
  while (rows < most_rows && !ended && !bits.at_end()) {
    // Ends of lines, and the tag that says how the row is coded.
    bool two_dimensional = p.k < 0;
    uint32_t lines_ended = 0;
    if (p.k >= 0) {
      while (!bits.at_end()) {
        // (filled up with zeros before it, as far as it takes)
        uint64_t zeros = 0;
        Bits look = bits;
        while (!look.at_end() && look.peek(1) == 0) ++look.at, ++zeros;
        if (zeros < 11 || look.at_end()) break;
        bits.at = look.at + 1;
        ++lines_ended;
        if (p.k > 0) {
          two_dimensional = bits.peek(1) == 0;
          ++bits.at;
        }
        if (lines_ended >= 2 && p.end_of_block) break;
      }
      if (lines_ended >= 2 && p.end_of_block && rows != 0) {   // two in a row: the end (the data's six are not counted)
        ended = true;
        break;
      }
      if (lines_ended == 0) {
        if (p.byte_align) bits.at = (bits.at + 7) & ~uint64_t{7};
        if (p.k > 0) {
          two_dimensional = bits.peek(1) == 0;
          ++bits.at;
        }
      }
    } else {
      if (p.byte_align) bits.at = (bits.at + 7) & ~uint64_t{7};
      if (bits.peek(12) == kEndOfLine) {   // the end of the block
        bits.at += 12;
        if (bits.peek(12) == kEndOfLine) bits.at += 12;
        break;
      }
    }
    if (bits.at_end()) break;

    uint64_t n = 0;       // changes of this row
    uint32_t a0 = 0;
    bool black = false, good = true;
    const ArrayView<uint32_t> now = changes.view(), last = before.view();
    // A change is kept; two at the same place cancel out when the row is drawn.
    const auto change = [&](uint32_t at) {
      if (n < columns + 2u) now[n++] = at;
      black = !black;
    };
    if (!two_dimensional) {
      while (a0 < columns) {
        const int32_t run = read_run(bits, black);
        if (run < 0) {
          good = false;
          break;
        }
        a0 = static_cast<uint32_t>(run) > columns - a0 ? columns : a0 + static_cast<uint32_t>(run);
        change(a0);
      }
    } else {
      uint64_t b = 0;   // the index in the row before of b1
      bool start = true;
      while (a0 < columns) {
        // b1: the first change right of a0 to the colour opposite to this one: those at even places go to black.
        while (b > 0 && last[b - 1] > a0) --b;
        while (last[b] < columns && (last[b] < a0 || (last[b] == a0 && !start) || (b % 2 == 1) != black)) ++b;
        const uint32_t b1 = last[b], b2 = b1 < columns ? last[b + 1] : columns;
        const uint32_t v = bits.peek(7);
        int32_t shift = 0;
        uint32_t length = 0;
        if (v >> 6 == 1) length = 1;
        else if (v >> 4 == 3) length = 3, shift = 1;
        else if (v >> 4 == 2) length = 3, shift = -1;
        else if (v >> 4 == 1) {   // horizontal: two runs
          bits.at += 3;
          const int32_t first = read_run(bits, black), second = first < 0 ? -1 : read_run(bits, !black);
          if (second < 0) {
            good = false;
            break;
          }
          a0 = static_cast<uint32_t>(first) > columns - a0 ? columns : a0 + static_cast<uint32_t>(first);
          change(a0);
          a0 = static_cast<uint32_t>(second) > columns - a0 ? columns : a0 + static_cast<uint32_t>(second);
          change(a0);
          start = false;
          continue;
        } else if (v >> 3 == 1) {   // pass
          bits.at += 4;
          a0 = b2;
          start = false;
          continue;
        } else if (v >> 1 == 3) length = 6, shift = 2;
        else if (v >> 1 == 2) length = 6, shift = -2;
        else if (v == 3) length = 7, shift = 3;
        else if (v == 2) length = 7, shift = -3;
        else {
          good = false;
          break;
        }
        bits.at += length;
        const int64_t a1 = static_cast<int64_t>(b1) + shift;
        a0 = a1 < a0 ? a0 : a1 > columns ? columns : static_cast<uint32_t>(a1);
        change(a0);
        start = false;
      }
    }
    for (uint64_t i = n; i < now.size(); ++i) now[i] = columns;
    const uint64_t at = out->size();
    if (!out->put_zeros(stride)) [[unlikely]] return false;
    const ByteView row = out->writable_view().dropped(at);
    for (uint64_t i = 0; i < n; i += 2) {
      uint32_t x = now[i];
      const uint32_t end = now[i + 1];
      for (; x < end && x % 8 != 0; ++x) row[x / 8] |= static_cast<uint8_t>(0x80 >> x % 8);
      for (; x + 8 <= end; x += 8) row[x / 8] = 0xFF;
      for (; x < end; ++x) row[x / 8] |= static_cast<uint8_t>(0x80 >> x % 8);
    }
    ++rows;
    (void)before.view().copy_from(ArrayView<const uint32_t>(now));
    if (!good) {
      if (p.k < 0) break;   // nothing to find the way by
      // Goes on at the next end of a line.
      while (!bits.at_end() && bits.peek(12) != kEndOfLine) ++bits.at;
    }
  }
  if (p.k < 0 && rows == p.rows && bits.peek(24) == 0x001001) bits.at += 24;   // the end of the block, after the last row
  if (p.rows != 0 && rows < p.rows && !out->put_zeros((p.rows - rows) * stride)) [[unlikely]] return false;
  if (!p.black_is_one)
    for (uint8_t& b : out->writable_view()) b = static_cast<uint8_t>(~b);
  if (consumed) *consumed = (bits.at + 7) / 8 < data.size() ? (bits.at + 7) / 8 : data.size();
  return true;
}

}  // namespace document::pdf
