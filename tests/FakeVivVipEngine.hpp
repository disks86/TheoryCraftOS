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

// A model of one NN core job (docs/Hardware/Vivante/VipNpu.md 11.2, 11.3, 11.5, 11.6, 11.9): it reads an NN descriptor's words, fetches and
// decodes the coefficient buffer with the decoder models of FakeVivVipCoefficients.hpp, reads the planar input image and writes the planar
// output, all through a device memory it is given (addresses checked against it). The convolution and requantisation follow the model the
// document infers in 11.3 (no source documents the datapath).
//
// Assumptions of this model:
//   E1. Descriptor fields as VipNpu.Descriptors.md places them; the model reads them with the unit's unpacker (tested against the vendor's
//       stored descriptor in VivVipDescriptorTest), the one piece it shares with the driver.
//   E2. Images are planar: element (z, y, x) at address + (z x y_stride + y) x x_stride + x for the input; the descriptor's Y stride is
//       the number of rows of a plane (11.2: out_image_y_stride = H').
//   E3. A window position outside the input image reads `in_image_border_const`. The window of output (y, x) starts at input
//       (y + in_y_offset, x + in_x_offset); weight (z, a, b) meets input (z, y0 + a, x0 + b): a runs over kernel_xy_size (rows), b over
//       kernel_y_size (columns).
//   E4. acc = bias + Σ (w - coef_zero_point) x in' with in' = in (v7) or in - 128 (v8); out = clamp(round(acc x M x 2^-S) + out_zp, 0, 255)
//       with round half away from zero; v7 M = 2^15 + post_multiplier (15 bits), v8 M = 2^23 + post_multiplier with a further 2^-23
//       (NN_FLOAT_POST_MULT is not modelled: the job is refused). `relu` clamps below at out_zp.
//   E5. Output channel oc: v7 at out_address + the output offset of its kernel in the stream; v8 at out_address + oc x plane, plane =
//       out_x_stride x out_y_stride. First-pixel pooling (pooling = 3) computes the out_x x out_y stride-1 results and writes those at even
//       (y, x) to (y / 2, x / 2), with row pitch and plane both halved (the descriptor carries the doubled sizes, 11.2).
//   E6. The number of superblocks is ceil(k / kernels_per_core) with k = ceil(OC / min(OC, NN cores)); the decoder rejects a stream that
//       does not follow from it. A v8 depthwise descriptor (depthwise = 1) has one K1 x K2 kernel per channel over input plane oc.
//   E7. v7 kernel slots past OC are computed and written like the others (the driver must provide their planes).
//
// TpCore models one TP descriptor (11.7, 11.8). Assumptions (no source states the loop nesting; this is the reading under which every
// configuration of 11.7 does what its operation means, for any shape):
//   T1. Input element (x, y, z) is the byte at in_address + z x in_slice + y x in_stride + x (8-bit types only).
//   T2. The core walks the planes -start_overfetch .. in_z_size - 1 + end_overfetch; in each, the window [x_start, x_end] x
//       [y_start, y_end] in tiles of in_tile_x_size x in_tile_y_size (the increments must equal the sizes), tiles in X order then Y,
//       each tile clipped to the window and walked row by row, X fastest. A position outside the image or plane range is padding.
//   T3. The output address of an element is out_address + Σ index_i x out_loop_i_inc (loops 0..5) + plane x out_loop_6_inc, plane
//       counted from 0 over the planes walked. Loops 0..5 are one mixed-radix counter, loop 0 fastest, advanced once per element and
//       kept across tiles and planes (it wraps after loop 5). A loop with count 0 and its reset bit (loops 1 and 2) counts the current
//       tile's width (loop 1) or height (loop 2); a count of 0 otherwise is refused. At the start of a tile, the loops up to the
//       highest reset bit set restart from 0.
//   T4. Values: q = in - in_zp; a padding sample is q = in_image_border_const (taken after the zero point, the reading of 11.7 under
//       which Mesa's pad gives the output zero point). Without alu_pwl the core copies: out = clamp(q + out_zp). With alu_pwl the
//       table (1024 words at alu_load_pwl_lut_address; 1040 with TP_BFLOAT16, its 256-word blocks pairwise swapped) is indexed by the
//       fp21 code of |q|: entry (code >> 11), plus 512 for q < 0, interpolated linearly in value by (code & 0x7FF) / 0x800 towards the
//       next entry of the same half; out = clamp(round(r x (2^15 + post_multiplier) x 2^-(15 + postshift)) + out_zp), halves away
//       from zero, the 7-bit postshift read as two's complement (Mesa's encoding of scales of 2 and more, VivVipLut.hpp).
//
// StreamExecutor runs an NPU command stream (10.1, 10.3, 10.4) on the two models: LOAD_STATE commands only (the kernel ring adds the rest),
// PS_NN_INST_ADDR starting an NN job and PS_TP_INST_ADDR a TP job from the descriptor at the address's bits 31:6. It checks the rules of
// 10.4 a stream must keep: NN addresses with low bits 0; a TP descriptor with bit 0 set followed by another TP descriptor of the same
// operation; GL_UNK03950 = 8 only before a descriptor with bit 0; PS_UNK10A4 = 0 closing every TP operation, never inside one; no job
// started inside an open TP operation; only the states 10.4 and 10.3 name; the stream ending with the closed operations and two
// GL_FLUSH_CACHE = 0xC23.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>
#include "FakeVivVipCoefficients.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipDescriptor.hpp"
#include "Hardware/NeuralProcessingUnit/Vivante/VipNpu/VivVipLut.hpp"

namespace vivvipmodel {

// The memory the models read and write: `bytes` at `base`, or (the board harness, tests/FakeVivVipBoard.hpp) whatever `map` reaches:
// the CPU pointer of [address, address + size) when that range is mapped contiguously, else null with `miss` set to the first address
// that is not.
struct DeviceMemory {
  uint32_t base = 0x10000000;
  std::vector<uint8_t> bytes;
  std::function<uint8_t*(uint64_t address, uint64_t size, uint64_t* miss)> map;
  uint64_t miss = 0;      // the first unmapped address of the last range that failed
  bool failed = false;    // a range failed since the flag was cleared
  bool range(uint64_t address, uint64_t size) {
    const bool ok = map ? map(address, size ? size : 1, &miss) != nullptr
                        : address >= base && size <= bytes.size() && address - base <= bytes.size() - size;
    if (!ok && !map) miss = address;
    failed |= !ok;
    return ok;
  }
  uint8_t* at(uint64_t address) {
    if (map) {
      uint64_t unused = 0;
      return map(address, 1, &unused);
    }
    return bytes.data() + (address - base);
  }
};

struct NnCore {
  uint32_t nn_version = 7;
  uint32_t nn_cores = 1;
  uint32_t max_zrl_bits = 8;
  uint32_t offset_bits = 4;
  uint32_t coefficient_bytes = 0;   // the size of the coefficient buffer (the hardware stops at what the header says; the model needs it)
  // v7 flags of the kernel order that the descriptor does not carry (11.5): the model is told what the driver meant.
  bool pointwise = false;
  bool depthwise_v7 = false;
  std::string error;

  bool run(const uint32_t* words, uint32_t word_count, DeviceMemory& memory) {
    using namespace hardware::viv_vip;
    VivVipNnDescriptor d;
    if (!unpack_nn_descriptor(ArrayView<const uint32_t>(words, word_count), offset_bits, &d)) return fail("descriptor");
    const bool v8 = nn_version == 8;
    const uint32_t oc_count = d.out_z_size, k1 = d.kernel_xy_size, k2 = d.kernel_y_size, z_count = d.kernel_z_size;
    if (!oc_count || !k1 || !k2 || !z_count || !d.kernels_per_core) return fail("zero size");
    const uint32_t u = oc_count < nn_cores ? oc_count : nn_cores;
    const uint32_t k = (oc_count + u - 1) / u;
    Shape shape;
    shape.nn_cores = nn_cores;
    shape.output_channels = oc_count;
    shape.input_channels = z_count;
    shape.kernel_xy = k1;
    shape.kernel_y = k2;
    shape.superblocks = (k + d.kernels_per_core - 1) / d.kernels_per_core;
    shape.weight_zero_point = d.coef_zero_point;
    shape.depthwise = v8 ? d.depthwise : depthwise_v7;
    shape.max_zrl_bits = max_zrl_bits;
    shape.pointwise = pointwise;
    shape.input_x_size = d.in_x_size;
    if (!memory.range(d.kernel_address, coefficient_bytes)) return fail("coefficients outside memory");
    std::vector<uint8_t> coefficients(memory.at(d.kernel_address), memory.at(d.kernel_address) + coefficient_bytes);
    Decoded decoded;
    if (!(v8 ? decode_v8(coefficients, shape, &decoded) : decode_v7(coefficients, shape, &decoded))) return fail("coefficients: " + decoded.error);
    const uint32_t channels = static_cast<uint32_t>(decoded.weights.size());
    const bool pooled = d.pooling == Pooling::FirstPixel;
    if (d.pooling != Pooling::None && !pooled) return fail("pooling mode not modelled");
    const uint64_t in_plane = static_cast<uint64_t>(d.in_x_stride) * d.in_y_stride;
    const uint32_t pitch = pooled ? d.out_x_stride / 2 : d.out_x_stride;
    const uint64_t out_plane = static_cast<uint64_t>(pitch) * (pooled ? d.out_y_stride / 2 : d.out_y_stride);
    const uint32_t in_planes = v8 && d.depthwise ? oc_count : z_count;
    if (!memory.range(d.in_address, in_plane * in_planes)) return fail("input outside memory");
    const uint32_t mult_bits = v8 ? 23 : 15;
    const uint64_t multiplier = (1ull << mult_bits) | d.post_multiplier;
    const uint32_t shift = d.post_shift + (v8 ? 23 : 0);
    for (uint32_t oc = 0; oc < channels; ++oc) {
      const uint64_t plane_at = v8 ? static_cast<uint64_t>(d.out_address) + oc * out_plane : static_cast<uint64_t>(d.out_address) + decoded.offset[oc];
      const uint32_t rows = pooled ? d.out_y_size / 2 : d.out_y_size, cols = pooled ? d.out_x_size / 2 : d.out_x_size;
      if (!memory.range(plane_at, static_cast<uint64_t>(rows ? rows - 1 : 0) * pitch + cols)) return fail("output outside memory");
      for (uint32_t y = 0; y < d.out_y_size; ++y) {
        for (uint32_t x = 0; x < d.out_x_size; ++x) {
          if (pooled && ((y | x) & 1)) continue;
          int64_t acc = static_cast<int32_t>(decoded.bias[oc]);
          const uint32_t zs = v8 && d.depthwise ? 1 : z_count;
          for (uint32_t zz = 0; zz < zs; ++zz) {
            const uint32_t plane = v8 && d.depthwise ? oc : zz;
            for (uint32_t a = 0; a < k1; ++a)
              for (uint32_t b = 0; b < k2; ++b) {
                const int64_t iy = static_cast<int64_t>(y) + d.in_y_offset + a, ix = static_cast<int64_t>(x) + d.in_x_offset + b;
                int32_t value = static_cast<int32_t>(d.border_const & 0xFF);
                if (iy >= 0 && ix >= 0 && iy < d.in_y_size && ix < d.in_x_size)
                  value = *memory.at(d.in_address + plane * in_plane + static_cast<uint64_t>(iy) * d.in_x_stride + ix);
                if (v8) value -= 128;
                const uint32_t index = v8 && d.depthwise ? a * k2 + b : (zz * k1 + a) * k2 + b;
                acc += (static_cast<int32_t>(decoded.weights[oc][index]) - d.coef_zero_point) * static_cast<int64_t>(value);
              }
          }
          const __int128 product = static_cast<__int128>(acc) * multiplier;
          const __int128 half = shift ? static_cast<__int128>(1) << (shift - 1) : 0;
          const __int128 magnitude = product < 0 ? -product : product;
          __int128 scaled = shift ? (magnitude + half) >> shift : magnitude;
          if (product < 0) scaled = -scaled;
          int64_t out = static_cast<int64_t>(scaled) + d.out_zero_point;
          if (d.relu && out < d.out_zero_point) out = d.out_zero_point;
          out = out < 0 ? 0 : out > 255 ? 255 : out;
          const uint32_t oy = pooled ? y / 2 : y, ox = pooled ? x / 2 : x;
          *memory.at(plane_at + static_cast<uint64_t>(oy) * pitch + ox) = static_cast<uint8_t>(out);
        }
      }
    }
    return true;
  }

 private:
  bool fail(const std::string& why) {
    error = why;
    return false;
  }
};

struct TpCore {
  bool bf16_layout = false;   // the table is in the TP_BFLOAT16 layout
  std::string error;
  uint64_t elements = 0;      // written by the last run

  bool run(const uint32_t* words, uint32_t word_count, DeviceMemory& memory) {
    using namespace hardware::viv_vip;
    VivVipTpDescriptor d;
    elements = 0;
    if (!unpack_tp_descriptor(ArrayView<const uint32_t>(words, word_count), &d)) return fail("descriptor");
    if (d.in_type != DataType::Uint8 || d.out_type != DataType::Uint8) return fail("data type not modelled");
    if (d.border_mode != 0 || d.in_tile_sequence != 0 || d.in_tile_global_mem || !d.in_image_global_mem || !d.out_image_global_mem)
      return fail("input mode not modelled");
    if (d.in_circular_size || d.out_circular_size || d.out_brick_mode || d.out_tile_skip_at_border) return fail("buffer mode not modelled");
    if (d.alu_square || d.alu_nms || d.alu_mult || d.alu_relu || d.alu_z_filter || d.alu_horz_processing || d.alu_vert_processing)
      return fail("ALU mode not modelled");
    if (!d.in_tile_x_size || !d.in_tile_y_size || d.in_tile_x_inc != d.in_tile_x_size || d.in_tile_y_inc != d.in_tile_y_size)
      return fail("tiles not modelled");
    if (d.in_window_x_end < d.in_window_x_start || d.in_window_y_end < d.in_window_y_start) return fail("empty window");
    std::vector<uint32_t> table;
    if (d.alu_pwl) {
      if (!d.alu_load_pwl_lut || !d.alu_load_pwl_lut_global_mem || !d.alu_pwl_sign_support) return fail("table mode not modelled");
      const uint32_t count = bf16_layout ? kLutBf16Words : kLutEntries;
      if (!memory.range(d.alu_load_pwl_lut_address, count * 4ull)) return fail("table outside memory");
      table.resize(kLutEntries);
      for (uint32_t i = 0; i < kLutEntries; ++i) {
        const uint32_t at = bf16_layout ? (i ^ 0x100) : i;
        const uint8_t* p = memory.at(d.alu_load_pwl_lut_address + at * 4ull);
        table[i] = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
      }
    }
    for (uint32_t i = 0; i < 6; ++i)
      if (d.out_loop_count[i] == 0 && !((i == 1 && d.out_loop_1_reset) || (i == 2 && d.out_loop_2_reset))) return fail("loop count 0");
    const int highest_reset = d.out_loop_3_reset ? 3 : d.out_loop_2_reset ? 2 : d.out_loop_1_reset ? 1 : -1;
    uint32_t index[6] = {0, 0, 0, 0, 0, 0};
    const int64_t planes_first = -static_cast<int64_t>(d.in_window_z_start_overfetch);
    const int64_t planes_end = static_cast<int64_t>(d.in_z_size) + d.in_window_z_end_overfetch;
    uint64_t plane_number = 0;
    for (int64_t z = planes_first; z < planes_end; ++z, ++plane_number) {
      for (int64_t ty = d.in_window_y_start; ty <= d.in_window_y_end; ty += d.in_tile_y_size) {
        for (int64_t tx = d.in_window_x_start; tx <= d.in_window_x_end; tx += d.in_tile_x_size) {
          const int64_t tile_w = std::min<int64_t>(d.in_tile_x_size, d.in_window_x_end - tx + 1);
          const int64_t tile_h = std::min<int64_t>(d.in_tile_y_size, d.in_window_y_end - ty + 1);
          uint32_t counts[6];
          for (uint32_t i = 0; i < 6; ++i) counts[i] = d.out_loop_count[i];
          if (!counts[1]) counts[1] = static_cast<uint32_t>(tile_w);
          if (!counts[2]) counts[2] = static_cast<uint32_t>(tile_h);
          for (int i = 0; i <= highest_reset; ++i) index[i] = 0;
          for (int64_t y = ty; y < ty + tile_h; ++y)
            for (int64_t x = tx; x < tx + tile_w; ++x) {
              int32_t q = static_cast<int16_t>(d.border_const & 0xFFFF);
              if (z >= 0 && z < d.in_z_size && y >= 0 && y < d.in_y_size && x >= 0 && x < d.in_x_size) {
                const uint64_t at = static_cast<uint64_t>(d.in_address) + static_cast<uint64_t>(z) * d.in_slice +
                                    static_cast<uint64_t>(y) * d.in_stride + static_cast<uint64_t>(x);
                if (!memory.range(at, 1)) return fail("input outside memory");
                q = static_cast<int32_t>(*memory.at(at)) - d.in_zp;
              }
              int64_t value = d.alu_pwl ? pwl(table, q, d) : q;
              value += d.out_zp;
              value = value < 0 ? 0 : value > 255 ? 255 : value;
              uint64_t out = static_cast<uint64_t>(d.out_address) + plane_number * d.out_loop_inc[6];
              for (uint32_t i = 0; i < 6; ++i) out += static_cast<uint64_t>(index[i]) * d.out_loop_inc[i];
              if (!memory.range(out, 1)) return fail("output outside memory");
              *memory.at(out) = static_cast<uint8_t>(value);
              ++elements;
              for (uint32_t i = 0; i < 6; ++i) {
                if (++index[i] < counts[i]) break;
                index[i] = 0;
              }
            }
        }
      }
    }
    return true;
  }

  // The value of an fp21 code (sign 20, exponent 19:15 with bias 15, mantissa 14:0; exponent 0: mantissa x 2^-24).
  static double fp21_value(uint32_t code) {
    const uint32_t exponent = (code >> 15) & 0x1F, mantissa = code & 0x7FFF;
    const double magnitude = exponent ? std::ldexp(1.0 + mantissa / 32768.0, static_cast<int>(exponent) - 15) : std::ldexp(mantissa, -24);
    return (code & 0x100000) ? -magnitude : magnitude;
  }

 private:
  static int64_t pwl(const std::vector<uint32_t>& table, int32_t q, const hardware::viv_vip::VivVipTpDescriptor& d) {
    const uint32_t magnitude = static_cast<uint32_t>(q < 0 ? -q : q);
    uint32_t code = 0;
    if (magnitude) {
      const int e = 31 - __builtin_clz(magnitude);
      const uint32_t mantissa = static_cast<uint32_t>((static_cast<uint64_t>(magnitude) << 15 >> e) & 0x7FFF);
      code = (static_cast<uint32_t>(e + 15) << 15) | mantissa;
    }
    const uint32_t half = q < 0 ? 512 : 0, entry = code >> 11;
    const double fraction = (code & 0x7FF) / 2048.0;
    const double low = fp21_value(table[half + entry]);
    const double high = entry + 1 < 512 ? fp21_value(table[half + entry + 1]) : low;
    const double r = low + fraction * (high - low);
    const int shift = hardware::viv_vip::sign_extend(d.alu_output_postshift, 7);
    const double scaled = r * (32768.0 + d.alu_output_post_multiplier) * std::ldexp(1.0, -(15 + shift));
    return static_cast<int64_t>(scaled < 0 ? -std::floor(-scaled + 0.5) : std::floor(scaled + 0.5));
  }
  bool fail(const std::string& why) {
    error = why;
    return false;
  }
};

struct StreamExecutor {
  DeviceMemory* memory = nullptr;
  NnCore nn;
  TpCore tp;
  uint32_t nn_descriptor_words = 32;
  std::string error;
  uint32_t nn_jobs = 0, tp_jobs = 0, tp_operations = 0;

  bool run(const uint32_t* words, uint32_t count) {
    using namespace hardware::viv_vip;
    bool tp_open = false, more_expected = false;
    uint32_t unk03950 = 0, trailing_flushes = 0;
    uint32_t at = 0;
    while (at < count) {
      const uint32_t header = words[at];
      if ((header >> 27) != 1) return fail("not a LOAD_STATE");
      if (header & (1u << 26)) return fail("FIXP");
      uint32_t states = (header >> 16) & 0x3FF;
      if (states == 0) states = 1024;
      const uint32_t first = (header & 0xFFFF) << 2;
      const uint32_t length = 1 + states + ((1 + states) & 1);
      if (length > count - at) return fail("truncated command");
      for (uint32_t i = 0; i < states; ++i) {
        const uint32_t state = first + 4 * i, value = words[at + 1 + i];
        trailing_flushes = state == reg::kGlFlushCache && value == 0xC23 ? trailing_flushes + 1 : 0;
        switch (state) {
          case reg::kPsNnInstAddr: {
            if (tp_open) return fail("NN job inside a TP operation");
            if (value & 0x3F) return fail("NN address low bits");
            if (!load(value, nn_descriptor_words)) return false;
            if (!nn.run(fetched.data(), nn_descriptor_words, *memory)) return fail("NN: " + nn.error);
            ++nn_jobs;
            break;
          }
          case reg::kPsTpInstAddr: {
            const bool more = value & 1;
            if (value & 0x3E) return fail("TP address low bits");
            if (unk03950 == 8 && !more) return fail("GL_UNK03950 = 8 before the last descriptor");
            if (!tp_open) ++tp_operations;
            tp_open = true;
            if (!load(value & ~0x3Fu, kTpDescriptorWords)) return false;
            if (!tp.run(fetched.data(), kTpDescriptorWords, *memory)) return fail("TP: " + tp.error);
            ++tp_jobs;
            more_expected = more;
            unk03950 = 0;
            break;
          }
          case reg::kPsUnk10a4:
            if (value != 0) return fail("PS_UNK10A4 not 0");
            if (more_expected) return fail("TP operation closed before its last descriptor");
            tp_open = false;
            break;
          case reg::kGlUnk03950:
            if (value != 0 && value != 8) return fail("GL_UNK03950 value");
            unk03950 = value;
            break;
          case reg::kGlOcbRemapStart:
          case reg::kGlOcbRemapEnd:
          case reg::kGlNnConfig:
          case reg::kGlTpConfig:
          case reg::kGlSramRemapAddress:
          case reg::kGlShaderIndex:
          case reg::kGlFlushCache:
            break;
          default:
            return fail("state not in 10.4");
        }
      }
      at += length;
    }
    if (tp_open || more_expected) return fail("stream ends inside a TP operation");
    if (trailing_flushes != 2) return fail("epilogue");
    return true;
  }

 private:
  std::vector<uint32_t> fetched;
  bool load(uint32_t address, uint32_t words) {
    if (!memory->range(address, words * 4ull)) return fail("descriptor outside memory");
    fetched.resize(words);
    const uint8_t* p = memory->at(address);
    for (uint32_t i = 0; i < words; ++i)
      fetched[i] = p[4 * i] | (p[4 * i + 1] << 8) | (p[4 * i + 2] << 16) | (static_cast<uint32_t>(p[4 * i + 3]) << 24);
    return true;
  }
  bool fail(const std::string& why) {
    error = why;
    return false;
  }
};

}  // namespace vivvipmodel
