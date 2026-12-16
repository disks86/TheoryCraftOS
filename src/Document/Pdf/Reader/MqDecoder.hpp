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

// The adaptive binary arithmetic decoder that JBIG2 (ITU-T T.88, annex E) and JPEG 2000 (ITU-T T.800, annex C) share.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"

namespace document::pdf {

class MqDecoder {
 public:
  // The state of one context: the index into the table of probabilities, and the symbol that is more probable in the lowest bit.
  using Context = uint8_t;

  MqDecoder() = default;
  explicit MqDecoder(ConstByteView data) : data_(data) {
    c_ = uint32_t{byte(0)} << 16;
    next_byte();
    c_ <<= 7;
    count_ -= 7;
    a_ = 0x8000;
  }

  uint32_t decode(Context& context) {
    const State& s = kStates[context >> 1];
    uint32_t bit = context & 1;
    a_ -= s.qe;
    if (c_ >> 16 < s.qe) {
      const bool exchanged = a_ < s.qe;
      a_ = s.qe;
      if (exchanged) {
        context = static_cast<Context>(s.more << 1 | bit);
      } else {
        context = static_cast<Context>(s.less << 1 | (bit ^ s.swap));
        bit ^= 1;
      }
      renormalize();
      return bit;
    }
    c_ -= uint32_t{s.qe} << 16;
    if (a_ & 0x8000) return bit;
    if (a_ < s.qe) {
      context = static_cast<Context>(s.less << 1 | (bit ^ s.swap));
      bit ^= 1;
    } else {
      context = static_cast<Context>(s.more << 1 | bit);
    }
    renormalize();
    return bit;
  }
  // How many bytes it went past the end: a few are normal, many mean that the data is cut off.
  uint32_t overrun() const { return overrun_; }

 private:
  struct State {
    uint16_t qe;
    uint8_t more, less, swap;
  };
  static constexpr State kStates[47] = {
      {0x5601, 1, 1, 1},    {0x3401, 2, 6, 0},    {0x1801, 3, 9, 0},    {0x0AC1, 4, 12, 0},   {0x0521, 5, 29, 0},   {0x0221, 38, 33, 0},  {0x5601, 7, 6, 1},    {0x5401, 8, 14, 0},
      {0x4801, 9, 14, 0},   {0x3801, 10, 14, 0},  {0x3001, 11, 17, 0},  {0x2401, 12, 18, 0},  {0x1C01, 13, 20, 0},  {0x1601, 29, 21, 0},  {0x5601, 15, 14, 1},  {0x5401, 16, 14, 0},
      {0x5101, 17, 15, 0},  {0x4801, 18, 16, 0},  {0x3801, 19, 17, 0},  {0x3401, 20, 18, 0},  {0x3001, 21, 19, 0},  {0x2801, 22, 19, 0},  {0x2401, 23, 20, 0},  {0x2201, 24, 21, 0},
      {0x1C01, 25, 22, 0},  {0x1801, 26, 23, 0},  {0x1601, 27, 24, 0},  {0x1401, 28, 25, 0},  {0x1201, 29, 26, 0},  {0x1101, 30, 27, 0},  {0x0AC1, 31, 28, 0},  {0x09C1, 32, 29, 0},
      {0x08A1, 33, 30, 0},  {0x0521, 34, 31, 0},  {0x0441, 35, 32, 0},  {0x02A1, 36, 33, 0},  {0x0221, 37, 34, 0},  {0x0141, 38, 35, 0},  {0x0111, 39, 36, 0},  {0x0085, 40, 37, 0},
      {0x0049, 41, 38, 0},  {0x0025, 42, 39, 0},  {0x0015, 43, 40, 0},  {0x0009, 44, 41, 0},  {0x0005, 45, 42, 0},  {0x0001, 45, 43, 0},  {0x5601, 46, 46, 0}};

  uint8_t byte(uint64_t at) const { return at < data_.size() ? data_[at] : 0xFF; }
  void next_byte() {
    if (byte(position_) == 0xFF) {
      const uint32_t after = byte(position_ + 1);
      if (after > 0x8F) {   // a marker, or the end: ones from here on
        c_ += 0xFF00;
        count_ = 8;
        ++overrun_;
      } else {
        ++position_;
        c_ += after << 9;
        count_ = 7;
      }
    } else {
      ++position_;
      c_ += uint32_t{byte(position_)} << 8;
      count_ = 8;
    }
  }
  void renormalize() {
    do {
      if (count_ == 0) next_byte();
      a_ <<= 1;
      c_ <<= 1;
      --count_;
    } while (!(a_ & 0x8000));
  }

  ConstByteView data_;
  uint64_t position_ = 0;
  uint32_t c_ = 0, a_ = 0;
  int32_t count_ = 0;
  uint32_t overrun_ = 0;
};

}  // namespace document::pdf
