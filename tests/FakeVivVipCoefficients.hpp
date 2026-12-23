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

// Decoder models of the two NN coefficient formats (docs/Hardware/Vivante/VipNpu.md 11.5 and 11.6): what the NN core's coefficient
// fetch does with the buffer at `kernel_address`, read from the document only (it uses nothing of the driver's encoder). The engine
// model of the board harness decodes through these; the coefficient tests run them on every truncation and bit flip.
//
// Assumptions of this model (each a reading of the document, not of hardware):
//   A1. The decoder knows the job's shape from the descriptor (output channels, kernel extents, depth, superblocks, NN core count),
//       as the hardware does; it derives the kernel order of 11.5 and the channel selection of 11.6 from it.
//   A2. v7: a 32-bit field (bias, output offset) may only follow a byte boundary of the run-length code, that is with no zero points
//       of a record still pending (the encoder's flush rule); anything else is rejected. Bits after the last field up to the end of the
//       core's 64-byte-rounded region must be zero.
//   A3. v7: channels oc >= OC (the last core's slots past the channel count) are decoded like any other; the caller decides.
//   A4. v8: only the non-ZRL form (byte 1 and the run-length table zero, the symbol map a permutation of 0..7, avg_bias 0) is
//       accepted: the ZRL form has no documented semantics (11.6). The two filler pairs must carry part 0 = 4 (odd count) or 0, the odd
//       count's extra value must be 0x00, stream_size must equal the bits the decoder consumed, and the 512-bit padding must be zero.
//   A5. Every check failure is a rejection with a reason; the model never reads outside the buffer it was given.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

namespace vivvipmodel {

struct Shape {
  uint32_t nn_cores = 1;
  uint32_t output_channels = 1;
  uint32_t input_channels = 1;
  uint32_t kernel_xy = 1, kernel_y = 1;
  uint32_t superblocks = 1;
  uint8_t weight_zero_point = 0;
  bool depthwise = false;
  // v7 only
  uint32_t max_zrl_bits = 8;
  bool pointwise = false;       // 1x1 convolution in the core-6 order when OC > 8
  bool addition = false;
  uint32_t input_x_size = 0;
};

struct Decoded {
  // v7: (u x k) channels including the padding slots; v8: OC channels.
  std::vector<std::vector<uint8_t>> weights;   // [oc][kernel values in the order of 11.4]
  std::vector<uint32_t> bias;                  // as stored
  std::vector<uint32_t> offset;                // v7: output offset (or addition offset) as stored
  std::vector<uint32_t> zrl_bits;              // v7 per core
  uint32_t symbol_map = 0;                     // v8
  std::string error;
};

class BitReader {
 public:
  BitReader(const uint8_t* data, uint64_t bits) : data_(data), bits_(bits) {}
  bool read(uint32_t count, uint32_t* out) {
    if (count > 32 || bits_ - position_ < count) return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t bit = position_ + i;
      value |= static_cast<uint32_t>((data_[bit / 8] >> (bit % 8)) & 1u) << i;
    }
    position_ += count;
    *out = value;
    return true;
  }
  uint64_t position() const { return position_; }
  bool rest_zero() const {
    for (uint64_t bit = position_; bit < bits_; ++bit)
      if ((data_[bit / 8] >> (bit % 8)) & 1u) return false;
    return true;
  }

 private:
  const uint8_t* data_;
  uint64_t bits_;
  uint64_t position_ = 0;
};

inline uint32_t le32(const std::vector<uint8_t>& b, uint64_t at) {
  return b[at] | (b[at + 1] << 8) | (b[at + 2] << 16) | (static_cast<uint32_t>(b[at + 3]) << 24);
}
inline uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// ---------------------------------------------------------------------------------------------------------------------------------
// NN v7 (11.5)

class V7Stream {
 public:
  V7Stream(BitReader& reader, uint32_t zrl_bits, uint8_t zero_point) : r_(reader), z_(zrl_bits), zp_(zero_point) {}
  bool byte(uint8_t* out) {
    if (run_ > 0) {
      --run_;
      *out = zp_;
      return true;
    }
    if (has_value_) {
      has_value_ = false;
      *out = value_;
      return true;
    }
    uint32_t run = 0, value = 0;
    if (z_ && !r_.read(z_, &run)) return false;
    if (!r_.read(8, &value)) return false;
    if (run == 0) {
      *out = static_cast<uint8_t>(value);
      return true;
    }
    run_ = run - 1;
    value_ = static_cast<uint8_t>(value);
    has_value_ = true;
    *out = zp_;
    return true;
  }
  bool clean() const { return run_ == 0 && !has_value_; }
  bool field(uint32_t* out) { return clean() && r_.read(32, out); }

 private:
  BitReader& r_;
  uint32_t z_;
  uint8_t zp_;
  uint32_t run_ = 0;
  uint8_t value_ = 0;
  bool has_value_ = false;
};

inline bool decode_v7(const std::vector<uint8_t>& buffer, const Shape& s, Decoded* d) {
  d->error.clear();
  const uint32_t oc_count = s.addition ? 1 : s.output_channels;
  const uint32_t z_count = s.addition ? 1 : s.input_channels;
  const uint32_t u = oc_count < s.nn_cores ? oc_count : s.nn_cores;
  const uint32_t k = div_up(oc_count, u);
  const uint32_t k1 = s.kernel_xy, k2 = s.kernel_y;
  const uint32_t values = z_count * k1 * k2;
  const uint64_t header = (4ull * s.nn_cores + 63) / 64 * 64;
  if (buffer.size() < header) return d->error = "header truncated", false;
  d->weights.assign(u * k, std::vector<uint8_t>(values, 0));
  d->bias.assign(u * k, 0);
  d->offset.assign(u * k, 0);
  d->zrl_bits.assign(u, 0);
  std::vector<bool> seen(u * k, false);
  for (uint64_t at = 4ull * s.nn_cores; at < header; ++at)
    if (buffer[at]) return d->error = "header padding not zero", false;
  uint64_t start = header;
  for (uint32_t c = 0; c < s.nn_cores; ++c) {
    const uint32_t size = le32(buffer, 4ull * c);
    if (c >= u) {
      if (size) return d->error = "size for an unused core", false;
      continue;
    }
    if (size == 0 || size % 64) return d->error = "core size not a non-zero multiple of 64", false;
    if (size > buffer.size() - start) return d->error = "core stream past the buffer", false;
    BitReader r(buffer.data() + start, 8ull * size);
    uint32_t z = 0, kernels = 0;
    if (!r.read(8, &z) || !r.read(16, &kernels)) return d->error = "stream header truncated", false;
    if (z > s.max_zrl_bits) return d->error = "zrl_bits above NN_ZRL_BITS", false;
    if (kernels != k) return d->error = "kernels per core", false;
    d->zrl_bits[c] = z;
    V7Stream w(r, z, s.weight_zero_point);
    const uint32_t q = div_up(k, s.superblocks);
    const bool core6 = s.pointwise && k1 == 1 && k2 == 1 && oc_count > 8;
    auto at_index = [&](uint32_t zz, uint32_t a, uint32_t b) { return (zz * k1 + a) * k2 + b; };
    // The a-pair walk of one input channel; `split` decides whether b breaks at 3.
    auto plane = [&](uint32_t oc, uint32_t zz, bool split) -> bool {
      const uint32_t low = split && k2 > 3 ? 3 : k2;
      for (uint32_t a0 = 0; a0 < k1; a0 += 2) {
        for (uint32_t a = a0; a < a0 + 2 && a < k1; ++a)
          for (uint32_t b = 0; b < low; ++b) {
            if (!w.byte(&d->weights[oc][at_index(zz, a, b)])) return false;
            if (zz == 0 && a == 0 && b == 0 && !w.field(&d->bias[oc])) return false;
          }
        for (uint32_t a = a0; a < a0 + 2 && a < k1; ++a)
          for (uint32_t b = low; b < k2; ++b)
            if (!w.byte(&d->weights[oc][at_index(zz, a, b)])) return false;
      }
      return true;
    };
    for (uint32_t sb = 0; sb < s.superblocks; ++sb) {
      const uint32_t kis = sb + 1 == s.superblocks ? k - q * (s.superblocks - 1) : q;
      auto channel = [&](uint32_t i) { return c * kis + i + sb * q * u; };
      for (uint32_t i = 0; i < kis; ++i) {
        if (channel(i) >= u * k || seen[channel(i)]) return d->error = "channel order", false;
        seen[channel(i)] = true;
      }
      if (core6) {
        const uint32_t stride = z_count < 6 ? z_count : 6;
        const uint32_t blocks = div_up(z_count, stride);
        for (uint32_t blk = 0; blk < blocks; ++blk)
          for (uint32_t i = 0; i < kis; ++i) {
            const uint32_t oc = channel(i);
            for (uint32_t j = 0; j < stride && blk * stride + j < z_count; ++j) {
              if (!w.byte(&d->weights[oc][blk * stride + j])) return d->error = "core-6 weights", false;
              if (blk == 0 && j == 0 && !w.field(&d->bias[oc])) return d->error = "core-6 bias", false;
            }
            if (blk + 1 == blocks && !w.field(&d->offset[oc])) return d->error = "core-6 offset", false;
          }
      } else if (z_count > 1) {
        for (uint32_t zz = 0; zz < z_count; ++zz)
          for (uint32_t i = 0; i < kis; ++i) {
            const uint32_t oc = channel(i);
            if (!plane(oc, zz, true)) return d->error = "interleaved weights", false;
            if (zz + 1 == z_count && !w.field(&d->offset[oc])) return d->error = "interleaved offset", false;
          }
      } else {
        const bool split = s.depthwise || s.input_x_size > 64;
        for (uint32_t i = 0; i < kis; ++i) {
          const uint32_t oc = channel(i);
          if (!plane(oc, 0, split)) return d->error = "sequential weights", false;
          if (!w.field(&d->offset[oc])) return d->error = "sequential offset", false;
        }
      }
    }
    if (!w.clean()) return d->error = "zero run past the last kernel", false;
    if (!r.rest_zero()) return d->error = "stream padding not zero", false;
    start += size;
  }
  if (start != buffer.size()) return d->error = "buffer size differs from the streams", false;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// NN v8 (11.6)

struct V8Value {
  uint32_t part0 = 0, part1 = 0, symbol = 0;
  uint8_t value = 0;
};

inline uint32_t v8_symbol(uint32_t part0, uint32_t part1) {
  switch (part0) {
    case 0: case 4: return 0;
    case 1: case 5: return 1;
    case 7: return 2;
    case 3: return 3;
    case 6: return 4;
    default: return (part1 & 1) ? 5 : part1 == 2 ? 6 : 7;
  }
}

// One core's values from its stream: `count` values (before the odd-count padding), then the fillers; `bits` = stream_size.
inline bool decode_v8_stream(const uint8_t* data, uint64_t region_bits, uint32_t stream_bits, uint32_t symbol_map, uint32_t count,
                             std::vector<uint8_t>* out, std::string* error) {
  if (stream_bits > region_bits) return *error = "stream_size past its region", false;
  BitReader r(data, region_bits);
  uint8_t length[8];
  for (uint32_t i = 0; i < 8; ++i) length[i] = (symbol_map >> (4 * i)) & 0xF;
  const bool odd = count & 1;
  const uint32_t total = count + odd;
  const uint32_t pairs = total / 2;
  std::vector<V8Value> v(total);
  const uint32_t filler = odd ? 4 : 0;
  for (uint32_t step = 0; step < pairs + 2; ++step) {
    for (uint32_t j = 0; j < 2; ++j) {
      uint32_t part0 = 0;
      if (!r.read(3, &part0)) return *error = "part 0 truncated", false;
      if (step >= pairs) {
        if (part0 != filler) return *error = "filler code", false;
      } else {
        v[2 * step + j].part0 = part0;
      }
    }
    if (step >= 1 && step - 1 < pairs) {
      for (uint32_t j = 0; j < 2; ++j) {
        V8Value& x = v[2 * (step - 1) + j];
        if (x.part0 == 2 && !r.read(2, &x.part1)) return *error = "part 1 truncated", false;
        x.symbol = v8_symbol(x.part0, x.part1);
      }
    }
    if (step >= 2) {
      for (uint32_t j = 0; j < 2; ++j) {
        V8Value& x = v[2 * (step - 2) + j];
        const uint32_t s = x.symbol;
        const uint32_t l = length[s];
        const uint32_t payload_bits = l ? l : 1;
        const bool lsb_outside = s == 0 || s == 1 || s == 5;
        uint32_t part2 = 0;
        if (!r.read(lsb_outside ? payload_bits - 1 : payload_bits, &part2)) return *error = "part 2 truncated", false;
        const uint32_t lsb = s < 2 ? (x.part0 >> 2) & 1 : s == 5 ? (x.part1 >> 1) & 1 : 0;
        const uint32_t payload = lsb_outside ? (part2 << 1) | lsb : part2;
        const uint32_t sign = payload & 1;
        const uint32_t magnitude = l ? ((1u << (l - 1)) | (payload >> 1)) : 0;
        x.value = static_cast<uint8_t>(sign ? ~magnitude : magnitude);
      }
    }
  }
  if (r.position() != stream_bits) return *error = "stream_size differs from the code", false;
  if (!r.rest_zero()) return *error = "stream padding not zero", false;
  if (odd && v[count].value != 0) return *error = "odd-count padding value", false;
  out->resize(count);
  for (uint32_t i = 0; i < count; ++i) (*out)[i] = v[i].value;
  return true;
}

inline bool decode_v8(const std::vector<uint8_t>& buffer, const Shape& s, Decoded* d) {
  d->error.clear();
  if (buffer.size() < 64) return d->error = "header truncated", false;
  if (s.nn_cores > 9) return d->error = "more cores than the header holds", false;
  if (buffer[0] != 0x10) return d->error = "header byte 0", false;
  for (uint32_t i = 1; i < 0x14; ++i)
    if (buffer[i]) return d->error = "run-length mode", false;
  const uint32_t map = le32(buffer, 0x14);
  uint32_t lengths_seen = 0;
  for (uint32_t i = 0; i < 8; ++i) lengths_seen |= 1u << ((map >> (4 * i)) & 0xF);
  if (lengths_seen != 0xFF) return d->error = "symbol map not a permutation", false;
  if (le32(buffer, 0x18)) return d->error = "avg_bias or reserved", false;
  d->symbol_map = map;
  const uint32_t oc_count = s.output_channels;
  const uint32_t u = oc_count < s.nn_cores ? oc_count : s.nn_cores;
  const uint32_t n = s.depthwise ? s.kernel_xy * s.kernel_y : s.input_channels * s.kernel_xy * s.kernel_y;
  const uint32_t block = s.depthwise && n > 9 ? n : 9;
  const uint32_t blocks = div_up(n, block);
  const uint32_t tail = s.depthwise && block % 9 ? 9 - block % 9 : 0;
  const uint32_t full = div_up(oc_count, s.nn_cores * s.superblocks);
  const int64_t remaining = static_cast<int64_t>(oc_count) - static_cast<int64_t>(u) * (s.superblocks - 1) * full;
  if (remaining < 0) return d->error = "superblocks", false;
  auto share = [](uint32_t channels, uint32_t cores, uint32_t c) { return channels / cores + (c < channels % cores ? 1u : 0u); };
  auto kernels_in = [&](uint32_t sb, uint32_t c) { return sb + 1 == s.superblocks ? share(static_cast<uint32_t>(remaining), u, c) : full; };
  d->weights.assign(oc_count, std::vector<uint8_t>(n, 0));
  d->bias.assign(oc_count, 0);
  std::vector<bool> seen(oc_count, false);
  uint64_t start = 64;
  for (uint32_t c = 0; c < 9; ++c) {
    const uint32_t bits = 0x1C + 4 * c + 4 <= 64 ? le32(buffer, 0x1C + 4 * c) : 0;
    if (c >= u) {
      if (bits) return d->error = "stream_size of an unused core", false;
      continue;
    }
    const uint64_t region = (static_cast<uint64_t>(bits) + 511) / 512 * 64;
    if (bits == 0 || region > buffer.size() - start) return d->error = "stream past the buffer", false;
    uint32_t count = 2;
    for (uint32_t sb = 0; sb < s.superblocks; ++sb) count += blocks * kernels_in(sb, c) * (block + tail);
    std::vector<uint8_t> values;
    if (!decode_v8_stream(buffer.data() + start, region * 8, bits, map, count, &values, &d->error)) return false;
    if (static_cast<uint32_t>(values[0] | values[1] << 8) != share(oc_count, u, c)) return d->error = "kernel count", false;
    uint32_t at = 2;
    for (uint32_t sb = 0; sb < s.superblocks; ++sb) {
      uint32_t first = sb * full * u;
      for (uint32_t cc = 0; cc < c; ++cc) first += kernels_in(sb, cc);
      const uint32_t kernels = kernels_in(sb, c);
      std::vector<uint32_t> channels(kernels);
      for (uint32_t i = 0; i < kernels; ++i) {
        uint32_t oc = first + i;
        if (s.depthwise) {
          oc = (u - c - 1) + u * full * sb + i * s.nn_cores;
          const uint32_t rest = oc_count % s.nn_cores;
          if (oc_count > 1 && oc >= oc_count - rest) oc -= s.nn_cores - rest;
        }
        if (oc >= oc_count || seen[oc]) return d->error = "channel selection", false;
        seen[oc] = true;
        channels[i] = oc;
      }
      for (uint32_t blk = 0; blk < blocks; ++blk)
        for (uint32_t i = 0; i < kernels; ++i) {
          for (uint32_t j = 0; j < block; ++j) {
            const uint32_t position = blk * block + j;
            const uint8_t coded = values[at++];
            if (position < n) d->weights[channels[i]][position] = static_cast<uint8_t>(coded + s.weight_zero_point);
            else if (coded) return d->error = "padding past the kernel not zero", false;
          }
          for (uint32_t j = 0; j < tail; ++j)
            if (values[at++]) return d->error = "depthwise tail not zero", false;
        }
    }
    start += region;
  }
  for (uint32_t oc = 0; oc < oc_count; ++oc)
    if (!seen[oc]) return d->error = "channel never coded", false;
  if (buffer.size() - start != 4ull * oc_count) return d->error = "bias area size", false;
  for (uint32_t oc = 0; oc < oc_count; ++oc) d->bias[oc] = le32(buffer, start + 4ull * oc);
  return true;
}

}  // namespace vivvipmodel
