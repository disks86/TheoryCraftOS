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

#include "Media/Lzjh.hpp"

namespace media {

namespace {

// V.44 Table 8.
constexpr uint32_t kEtm = 0, kFlush = 1, kStepup = 2, kReinit = 3;

// Bits least significant first (V.44 6.6), appended to a ByteBuffer.
struct BitWriter {
  ByteBuffer* out;
  uint64_t pending = 0;   // the bits not yet written, in the low `count` bits
  uint32_t count = 0;
  bool ok = true;
  void bits(uint32_t value, uint32_t n) {   // (n <= 16)
    pending |= uint64_t{value & ((1u << n) - 1)} << count;
    count += n;
    while (count >= 8) {
      ok = ok && out->put8(static_cast<uint8_t>(pending));
      pending >>= 8;
      count -= 8;
    }
  }
  void align() {
    if (count) bits(0, 8 - count);
  }
};

// Reads bits least significant first; a read past the end fails and stays failed.
struct BitReader {
  ConstByteView in;
  uint64_t next = 0;      // the next byte to load
  uint64_t pending = 0;   // loaded bits not yet read, in the low `count` bits
  uint32_t count = 0;
  bool ok = true;
  uint32_t bits(uint32_t n) {   // (n <= 16)
    while (count < n && next < in.size()) {
      pending |= uint64_t{in[next++]} << count;
      count += 8;
    }
    if (count < n) [[unlikely]] {
      ok = false;
      return 0;
    }
    const uint32_t v = static_cast<uint32_t>(pending & ((1u << n) - 1));
    pending >>= n;
    count -= n;
    return v;
  }
  // The input from the next octet boundary on (the loaded bits that are left are whole octets after dropping the partial one).
  ConstByteView rest_aligned() const { return in.subview(next - count / 8); }
};

// The code emitter of the encoder: prefixes (Table 5), STEPUPs (7.11) and string-extension lengths (Tables 3 and 4).
struct Emitter {
  BitWriter w;
  uint32_t codeword_bits = 6, threshold = 64, ordinal_bits = 7;   // C2, C3, C5 (7.5.1)
  bool after_codeword = false;
  void control(uint32_t code) {
    w.bits(1, 1);
    w.bits(code, codeword_bits);
    after_codeword = false;
  }
  void codeword(uint32_t value) {
    while (value >= threshold) {   // (7.11.2: each STEPUP goes in the width before it)
      control(kStepup);
      ++codeword_bits;
      threshold <<= 1;
    }
    w.bits(1, 1);
    w.bits(value, codeword_bits);
    after_codeword = true;
  }
  void ordinal(uint8_t value) {
    if (value > 127 && ordinal_bits == 7) [[unlikely]] {
      control(kStepup);
      ordinal_bits = 8;
    }
    w.bits(0, after_codeword ? 2 : 1);   // "0 0" after a codeword, else "0"
    w.bits(value, ordinal_bits);
    after_codeword = false;
  }
  void extension(uint32_t length) {   // (1 to 253; only after a codeword)
    w.bits(0b10, 2);                  // "0 1": transmitted 0, then 1
    if (length == 1) {
      w.bits(1, 1);
    } else if (length <= 4) {
      w.bits(0, 1);
      w.bits(length - 1, 2);
    } else if (length <= 12) {
      w.bits(0, 4);   // "0" "00" "0"
      w.bits(length - 5, 3);
    } else {
      w.bits(0b1000, 4);   // "0" "00" "1"
      w.bits(length - 13, 8);
    }
    after_codeword = false;
  }
};

}  // namespace

bool LzjhCompressor::compress(ConstByteView in, ByteBuffer* out) {
  out->clear();
  if (in.size() > kMaxInput) [[unlikely]] return false;
  for (uint16_t& r : root_) r = 0;
  uint32_t next = kLzjhFirstCodeword;   // C1
  Emitter e{BitWriter{out}};
  const uint32_t n = static_cast<uint32_t>(in.size());
  // A new segment of `length` characters at `position` that follows `parent`'s (0: follows the root of character `root`). No more once the
  // tree is full: matching goes on with the codewords there are (B.1.1).
  auto add = [&](uint32_t parent, uint8_t root, uint32_t position, uint32_t length) {
    if (next == kLzjhCodewords) return;
    Node& node = node_[next];
    node.position = static_cast<uint16_t>(position);
    node.length = static_cast<uint8_t>(length);
    node.first = in[position];
    node.down = 0;
    uint16_t& head = parent ? node_[parent].down : root_[root];
    node.side = head;
    head = static_cast<uint16_t>(next);
    ++next;
  };
  for (uint32_t i = 0; i < n;) {
    const uint8_t c = in[i];
    // String matching (6.3.1): down from the root through segments that match completely; of several at one level, the longest.
    uint32_t last = 0, length = 1, at = i + 1;
    for (uint32_t child = root_[c]; child && at < n;) {
      uint32_t best = 0, best_length = 0;
      const uint8_t want = in[at];
      for (uint32_t s = child; s; s = node_[s].side) {
        const Node& node = node_[s];
        if (node.first != want || node.length <= best_length || node.length > n - at) continue;
        uint32_t k = 1;
        while (k < node.length && in[node.position + k] == in[at + k]) ++k;
        if (k == node.length) {
          best = s;
          best_length = k;
        }
      }
      if (!best) break;
      last = best;
      length += best_length;
      at += best_length;
      child = node_[best].down;
    }
    if (!last) {
      // No string: the ordinal, and the next character appended to this one's root (6.3.3).
      e.ordinal(c);
      if (i + 1 < n) add(0, c, i + 1, 1);
      ++i;
      continue;
    }
    e.codeword(last);
    // String extension (6.3.2): the characters that followed the last segment where it was made, while they match and the string is
    // not yet 255 long.
    const uint32_t from = uint32_t{node_[last].position} + node_[last].length;
    const uint32_t room = kLzjhMaxString - length, left = n - at;
    const uint32_t limit = room < left ? room : left;
    uint32_t k = 0;
    while (k < limit && in[from + k] == in[at + k]) ++k;
    if (k) {
      e.extension(k);
      add(last, 0, at, k);
      at += k;
    } else if (length < kLzjhMaxString && at < n) {
      add(last, 0, at, 1);   // (the unmatched character appended to the string)
    }
    i = at;
  }
  e.control(kFlush);
  e.w.align();
  return e.w.ok;
}

bool LzjhDecompressor::decompress(ConstByteView in, ByteBuffer* out, uint64_t max_output) {
  const uint64_t start = out->size();
  const uint64_t limit = max_output < UINT32_MAX ? max_output : UINT32_MAX;   // (string positions are 32-bit)
  BitReader r{in};
  uint32_t next = kLzjhFirstCodeword, codeword_bits = 6, ordinal_bits = 7;   // C1, C2, C5 (7.5.2)
  // The previous code, for making strings (Table 2): none (at the start, after REINIT), an ordinal or codeword (prev_length long: the
  // next ordinal or codeword makes it one longer; a codeword's string ends at prev_end in the history, where an extension of it
  // continues), or an extension (makes nothing).
  enum class Previous : uint8_t { None, String, Extension } previous = Previous::None;
  uint32_t prev_end = 0, prev_length = 0;
  bool after_codeword = false, stepup = false, first = true;
  // The string the code at the current output position makes, before that code's characters are written (6.4.2).
  auto make_string = [&](uint32_t produced) {
    if (previous == Previous::String && prev_length < kLzjhMaxString && next < kLzjhCodewords) {
      end_[next] = produced;
      length_[next] = static_cast<uint8_t>(prev_length + 1);
      ++next;
    }
  };
  // Copies `count` characters from offset `from` of this call's output to its end. A copy that reaches what it writes repeats it: the
  // part before the end comes from the history in one go, the rest from what this copy wrote `distance` back.
  auto copy = [&](uint64_t from, uint32_t count) {
    return out->append_filled(count, [&](ByteView to) {
      const ConstByteView history = out->writable_view().subview(start);
      if (from >= history.size()) [[unlikely]] return false;
      const uint64_t distance = history.size() - from;
      const uint64_t direct = distance < count ? distance : count;
      to.first(direct).copy_from(history.subview(from, direct));
      for (uint64_t k = direct; k < count; ++k) to[k] = to[k - distance];
      return true;
    });
  };
  for (;;) {
    const uint32_t prefix = r.bits(1);
    if (!r.ok) [[unlikely]] break;
    const uint64_t produced = out->size() - start;
    if (stepup) {
      // A STEPUP widens what the code after it is: codewords when that is a codeword or control code, ordinals when an ordinal (7.11).
      stepup = false;
      if (prefix ? ++codeword_bits > kLzjhMaxCodewordBits : ordinal_bits++ == 8) [[unlikely]] break;
    }
    if (prefix) {
      const uint32_t value = r.bits(codeword_bits);
      if (!r.ok) [[unlikely]] break;
      const bool was_first = first;
      first = false;
      if (value < kLzjhFirstCodeword) {
        after_codeword = false;
        if (value == kFlush) return true;
        if (value == kStepup) {
          stepup = true;
          continue;
        }
        if (value == kReinit) {
          next = kLzjhFirstCodeword;
          codeword_bits = 6;
          ordinal_bits = 7;
          previous = Previous::None;
          continue;
        }
        // ETM: only as the first code, the indicator that the data follows uncompressed from the next octet (Annex B).
        const ConstByteView rest = r.rest_aligned();
        if (!was_first || rest.size() > limit || !out->append(rest)) [[unlikely]] break;
        return true;
      }
      // A codeword (6.4.1): first the string this code makes, so that the next codeword (C1) names it when the encoder used it at once.
      make_string(static_cast<uint32_t>(produced));
      if (value >= next) [[unlikely]] break;
      const uint32_t length = length_[value];
      if (length > limit - produced || !copy(uint64_t{end_[value]} + 1 - length, length)) [[unlikely]] break;
      previous = Previous::String;
      prev_end = end_[value];   // (an extension continues from where the string was made, not from this copy)
      prev_length = length;
      after_codeword = true;
      continue;
    }
    first = false;
    if (after_codeword && r.bits(1)) {   // ("0 1"; "0 0" is an ordinal)
      // A string extension (6.6.2): the characters after the previous codeword's string where it was made.
      uint32_t length = 1;
      if (!r.bits(1)) {
        length = r.bits(2) + 1;
        if (length == 1) length = r.bits(1) ? r.bits(8) + 13 : r.bits(3) + 5;
      }
      if (!r.ok || length > kLzjhMaxString - prev_length || length > limit - produced || !copy(uint64_t{prev_end} + 1, length))
          [[unlikely]] break;
      if (next < kLzjhCodewords) {
        end_[next] = static_cast<uint32_t>(produced + length - 1);
        length_[next] = static_cast<uint8_t>(prev_length + length);
        ++next;
      }
      previous = Previous::Extension;
      after_codeword = false;
      continue;
    }
    // An ordinal.
    const uint32_t value = r.bits(ordinal_bits);
    if (!r.ok || produced >= limit) [[unlikely]] break;
    make_string(static_cast<uint32_t>(produced));
    if (!out->put8(static_cast<uint8_t>(value))) [[unlikely]] break;
    previous = Previous::String;
    prev_length = 1;
    after_codeword = false;
  }
  out->truncate(start);
  return false;
}

}  // namespace media
