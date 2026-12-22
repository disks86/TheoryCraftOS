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

// The self-test of tests/FakeRknnCore.hpp: register-command lists built here by hand from docs/Hardware/Rockchip/RknnNpu.md (not with the driver's
// compiler), run on the model and compared with a double-precision reference; every class of violation the model reports; the ways a task can end.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeRknnCore.hpp"

using drivertest::FakeRknnCore;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

uint32_t align_up(uint32_t v, uint32_t to) { return (v + to - 1) / to * to; }
uint32_t float_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
uint32_t next_random(uint32_t& state) {
  state = state * 1664525u + 1013904223u;
  return state >> 8;
}

struct Tensor {
  uint32_t height = 0, width = 0, channels = 0;
  float scale = 1.0f;
  uint32_t zero_point = 0;
  std::vector<uint8_t> data;   // [row][column][channel]
  uint8_t at(uint32_t r, uint32_t c, uint32_t ch) const { return data[(size_t{r} * width + c) * channels + ch]; }
  void fill_random(uint32_t seed) {
    data.resize(size_t{height} * width * channels);
    for (uint8_t& v : data) v = static_cast<uint8_t>(next_random(seed));
  }
};

// 9.4: the blocked layout, width innermost; padding channels hold the zero point. Mesa's buffer size.
size_t blocked_bytes(const Tensor& t) { return size_t{t.width} * t.height * ((t.channels + 15) / 16) * 2 * 16; }
void to_blocked(const Tensor& t, uint8_t* out) {
  memset(out, static_cast<uint8_t>(t.zero_point - 0x80), blocked_bytes(t));
  for (uint32_t ch = 0; ch < align_up(t.channels, 16); ++ch)
    for (uint32_t r = 0; r < t.height; ++r)
      for (uint32_t c = 0; c < t.width; ++c)
        out[((size_t{ch} / 16) * t.height * t.width + size_t{r} * t.width + c) * 16 + ch % 16] =
            static_cast<uint8_t>((ch < t.channels ? t.at(r, c, ch) : t.zero_point) - 0x80);
}
uint8_t from_blocked(const Tensor& t, const uint8_t* in, uint32_t r, uint32_t c, uint32_t ch) {
  return static_cast<uint8_t>(in[((size_t{ch} / 16) * t.height * t.width + size_t{r} * t.width + c) * 16 + ch % 16] + 0x80);
}

struct Conv {
  Tensor in, out;                 // out.data is the reference
  const Tensor* in2 = nullptr;    // a fused addition's second operand (the shape of out)
  uint32_t kh = 1, kw = 1, stride = 1, pad_top = 0, pad_bottom = 0, pad_left = 0, pad_right = 0;
  bool depthwise = false;
  bool feeds_add = false;         // `add` of 11.2 without an operand of its own
  uint32_t weight_zero = 128, truncate = 0;
  float weight_scale = 0.01f;
  std::vector<uint8_t> weights;   // [oc][ky][kx][ic] (depthwise: [0][ky][kx][channel])
  std::vector<int32_t> bias;
  bool add() const { return in2 != nullptr || feeds_add; }
  bool raw1() const { return in.channels == 1; }
  uint32_t kernels_real() const { return depthwise ? 1 : out.channels; }
  uint8_t w(uint32_t oc, uint32_t ky, uint32_t kx, uint32_t ic) const { return weights[((size_t{oc} * kh + ky) * kw + kx) * in.channels + ic]; }
  void make(uint32_t seed) {
    out.height = (in.height + pad_top + pad_bottom - kh) / stride + 1;
    out.width = (in.width + pad_left + pad_right - kw) / stride + 1;
    if (depthwise) out.channels = in.channels;
    in.fill_random(seed);
    weights.resize(size_t{kernels_real()} * kh * kw * in.channels);
    uint32_t s = seed * 7 + 1;
    for (uint8_t& v : weights) v = static_cast<uint8_t>(next_random(s));
    bias.resize(out.channels);
    for (int32_t& b : bias) b = static_cast<int32_t>(next_random(s) % 4001) - 2000;
  }
  // The exact result, rounded once.
  void reference() {
    out.data.resize(size_t{out.height} * out.width * out.channels);
    const double ratio = static_cast<double>(in.scale) * weight_scale / out.scale;
    for (uint32_t r = 0; r < out.height; ++r)
      for (uint32_t c = 0; c < out.width; ++c)
        for (uint32_t oc = 0; oc < out.channels; ++oc) {
          double acc = bias[oc];
          for (uint32_t ky = 0; ky < kh; ++ky)
            for (uint32_t kx = 0; kx < kw; ++kx) {
              const int64_t y = int64_t{r} * stride + ky - pad_top, x = int64_t{c} * stride + kx - pad_left;
              if (y < 0 || y >= int64_t{in.height} || x < 0 || x >= int64_t{in.width}) continue;
              if (depthwise) {
                acc += (double(in.at(y, x, oc)) - in.zero_point) * (double(w(0, ky, kx, oc)) - weight_zero);
              } else {
                for (uint32_t ic = 0; ic < in.channels; ++ic) acc += (double(in.at(y, x, ic)) - in.zero_point) * (double(w(oc, ky, kx, ic)) - weight_zero);
              }
            }
          if (in2) acc += (double(in2->at(r, c, oc)) - in2->zero_point) * in2->scale / (double(in.scale) * weight_scale);
          const double v = floor(acc * ratio + 0.5) + out.zero_point;
          out.data[(size_t{r} * out.width + c) * out.channels + oc] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
        }
  }
};

// 11.6.
std::vector<uint8_t> pack_weights(const Conv& op) {
  const uint32_t ic_real = op.in.channels, oc_real = op.kernels_real();
  const uint32_t icp = align_up(std::max(ic_real, 16u), 16), ocp = op.depthwise ? 1 : align_up(oc_real, 2), group = op.depthwise ? 64 : 32;
  std::vector<uint8_t> out;
  for (uint32_t oc1 = 0; oc1 < (ocp + 31) / 32; ++oc1)
    for (uint32_t ic1 = 0; ic1 < (icp + group - 1) / group; ++ic1)
      for (uint32_t ky = 0; ky < op.kh; ++ky)
        for (uint32_t kx = 0; kx < op.kw; ++kx)
          for (uint32_t oc2 = 0; oc2 < std::min(ocp, 32u); ++oc2)
            for (uint32_t ic2 = 0; ic2 < std::min(icp, group); ++ic2) {
              const uint32_t oc = oc1 * 32 + oc2, ic = ic1 * group + ic2;
              if (oc_real > 2 && oc >= align_up(oc_real, 2)) continue;
              if (oc >= oc_real) {
                out.push_back(0);
              } else if (ic >= ic_real) {
                if (ic2 < 16 || ic_real % 32 > 16) out.push_back(static_cast<uint8_t>(op.weight_zero - 0x80));
              } else {
                out.push_back(static_cast<uint8_t>(op.w(oc, ky, kx, ic) - 0x80));
              }
            }
  out.resize(std::max<size_t>(out.size(), size_t{op.kw} * op.kh * ocp * align_up(icp, 32) * 2));
  return out;
}
// 11.4: the bias table.
std::vector<int32_t> hardware_bias(const Conv& op) {
  std::vector<int32_t> out(op.out.channels);
  for (uint32_t oc = 0; oc < op.out.channels; ++oc) {
    int64_t corr = 0;
    for (uint32_t ky = 0; ky < op.kh; ++ky)
      for (uint32_t kx = 0; kx < op.kw; ++kx) {
        if (op.depthwise) {
          corr += (int64_t{op.w(0, ky, kx, oc)} - op.weight_zero) * (int64_t{op.in.zero_point} - 0x80);
        } else {
          for (uint32_t ic = 0; ic < op.in.channels; ++ic) corr += (int64_t{op.w(oc, ky, kx, ic)} - op.weight_zero) * (int64_t{op.in.zero_point} - 0x80);
        }
      }
    out[oc] = static_cast<int32_t>((op.bias[oc] - corr) / (int64_t{1} << op.truncate));
  }
  return out;
}

using List = std::vector<uint64_t>;
uint64_t cmd(uint16_t target, uint16_t offset, uint32_t value) { return uint64_t{target} << 48 | uint64_t{value} << 16 | offset; }
uint16_t target_of(uint16_t offset) {
  return offset < 0x1000 ? 0x0101 : offset < 0x3000 ? 0x0201 : offset < 0x4000 ? 0x0801 : offset < 0x5000 ? 0x1001 : 0x2001;
}
struct Emit {
  List list;
  void operator()(uint16_t offset, uint32_t value) { list.push_back(cmd(target_of(offset), offset, value)); }
  void tail(uint32_t mask) {
    list.push_back(0);
    list.push_back(cmd(0x0101, 0x0014, 0));
    list.push_back(0x0041000000000000ull);
    list.push_back(cmd(0x0081, 0x0008, mask));
  }
};
// Replaces the value of every command for `offset`. Returns how many.
int patch(List& list, uint16_t offset, uint32_t value) {
  int n = 0;
  for (size_t i = 0; i + 4 < list.size(); ++i)
    if (static_cast<uint16_t>(list[i]) == offset && (list[i] >> 48) == target_of(offset)) list[i] = cmd(target_of(offset), offset, value), ++n;
  return n;
}
uint32_t value_of(const List& list, uint16_t offset) {
  for (size_t i = 0; i + 4 < list.size(); ++i)
    if (static_cast<uint16_t>(list[i]) == offset && (list[i] >> 48) == target_of(offset)) return static_cast<uint32_t>(list[i] >> 16);
  return 0;
}
void drop_first(List& list, uint16_t offset) {
  for (size_t i = 0; i + 4 < list.size(); ++i)
    if (static_cast<uint16_t>(list[i]) == offset) {
      list.erase(list.begin() + i);
      return;
    }
}

// One task of a convolution: which input rows it reads and where its output rows go (11.5).
struct Task {
  uint32_t top = 0, input_height = 0, pad_top = 0, pad_bottom = 0, output_height = 0, output_row = 0, data_bank = 0, weight_bank = 0;
  bool reuse = false;
};
struct Addresses {
  uint32_t in = 0, weights = 0, bias = 0, out = 0, in2 = 0;
};
Task whole_task(const Conv& op) {
  Task t;
  t.input_height = op.in.height;
  t.pad_top = op.pad_top;
  t.pad_bottom = op.pad_bottom;
  t.output_height = op.out.height;
  const uint32_t atoms = (op.in.channels + 15) / 16, last = atoms % 8;
  const uint32_t entries = (atoms / 8) * op.in.width + (last == 3 ? op.in.width : (last * op.in.width + 7) / 8);
  t.data_bank = (entries * op.in.height + 255) / 256;
  t.weight_bank = 12 - t.data_bank;
  return t;
}

// 11.2, in the document's order.
List emit_convolution(const Conv& op, const Task& t, const Addresses& a) {
  Emit e;
  const Tensor& in = op.in;
  const Tensor& out = op.out;
  const bool dw = op.depthwise, raw1 = op.raw1(), add = op.add(), wide_raw = raw1 && (out.channels > 1 || add);
  uint32_t input_width = in.width;
  if (in.width == 8 && add) input_width *= 2;
  if (wide_raw) input_width = std::max(input_width, 16u);
  const uint32_t input_channels = align_up(std::max(in.channels, 16u), 16);
  uint32_t output_channels = align_up(std::max(out.channels, 32u), 32);
  if (dw) output_channels = align_up(out.channels <= 32 ? output_channels * 2 : output_channels, 64);
  const uint32_t kernels = dw ? 1 : align_up(out.channels, 2);
  const uint32_t line_stride = wide_raw ? std::max(in.width, 16u) : in.width * 16 / 4;
  const int32_t surface_stride = wide_raw ? static_cast<int32_t>(line_stride * (in.height - 1)) : static_cast<int32_t>(float(line_stride) * (float(in.height) / 4.0f - 1.0f));
  const uint32_t entries = raw1 ? input_width * in.height : (input_width == 40 && in.channels == 40) ? 40 : (input_width * 2 * ((in.channels + 15) / 16) + 7) / 8;
  const uint32_t output_surface = out.width * out.height;
  const uint32_t input_offset = in.width * 16 * t.top, output_offset = out.width * 16 * t.output_row;
  const uint32_t con1 = (raw1 ? 0x60008000u : 0) | (dw ? 3u : 0);
  const uint32_t cbuf0 = t.data_bank | t.weight_bank << 4 | (t.reuse ? 1u << 13 : 0);
  // 11.4.
  const float ratio = in.scale * op.weight_scale / out.scale;
  const uint32_t b = float_bits(ratio);
  uint32_t shift = 142 - (b >> 23);
  if (op.truncate > 0) shift -= 1;
  uint32_t scale = ((b >> 9) & 0x7FFF) + 1;
  if (scale < 0x4000) scale |= 0x4000;
  uint32_t ew_scale_value = 1;
  if (op.in2) {
    const uint32_t ab = float_bits(op.in2->scale / (in.scale * op.weight_scale));
    uint32_t add_scale = (ab >> 9) & 0x7FFF;
    if (add_scale < 0x4000) add_scale |= 0x4000;
    ew_scale_value = (142 - (ab >> 23) - 1) << 16 | add_scale;
  }
  uint32_t pad_value = (op.kw >= 3 && in.zero_point == 0) ? 0xFFFF8080u : in.zero_point - 0x80;
  if (add) pad_value = 0xFFFFFF80u;
  if (dw && in.zero_point == 0x8B) pad_value = 0x0B0B;
  uint32_t notch = std::max(out.width * out.height, 12u) + out.width * (out.height - t.output_height);
  if (in.width == 3) notch = 15;

  e(0x1040, cbuf0);
  e(0x1104, 0);
  e(0x1100, 0);
  e(0x100C, con1);
  e(0x4004, 0xE);
  e(0x5004, 0xE);
  e(0x100C, con1);
  e(0x1010, (50 + op.stride + 1) << 4);
  e(0x1014, op.stride | op.stride << 3);
  e(0x1020, input_width << 16 | t.input_height);
  e(0x1024, (in.channels - 1) << 16 | input_channels);
  e(0x1028, out.width);
  e(0x102C, out.width * t.output_height);
  e(0x1030, op.kw * op.kh * input_channels * kernels);
  e(0x1034, op.kw * op.kh * input_channels);
  e(0x1038, op.kw << 24 | op.kh << 16 | kernels);
  e(0x1040, cbuf0);
  e(0x1044, entries);
  if (raw1) {
    const uint32_t tr = add ? 15 : 14, s = add ? 32388 : 16384;
    e(0x104C, tr << 4 | tr << 10 | tr << 16 | tr << 22);
    for (uint16_t r = 0x1050; r <= 0x105C; r += 4) e(r, s << 16 | 65408);
  } else {
    e(0x104C, 0xB);
    for (uint16_t r = 0x1050; r <= 0x105C; r += 4) e(r, 0x00010000);
  }
  e(0x1060, 0);
  e(0x1064, 0);
  e(0x1068, op.pad_left << 4 | t.pad_top);
  e(0x1070, a.in + input_offset);
  e(0x1074, 0);
  e(0x1078, 0x000F000F);
  e(0x107C, line_stride);
  e(0x1080, static_cast<uint32_t>(surface_stride) & 0x0FFFFFFF);
  e(0x1084, in.width << 16 | t.input_height);
  e(0x1088, input_channels);
  e(0x1100, 0);
  e(0x1104, 0);
  e(0x1110, a.weights);
  for (uint16_t r = 0x1140; r <= 0x117C; r += 4) e(r, 0);
  e(0x1180, raw1 ? 0xFFFF : 0);
  e(0x1184, pad_value);
  e(0x3010, dw ? 3 : 1);
  e(0x3014, (t.output_height - 1) << 16 | (out.width - 1));
  e(0x3018, output_channels - 1);
  e(0x301C, op.truncate);
  e(0x3030, 0);
  e(0x400C, dw ? 0x1FC : 0x1E4);
  e(0x4010, 0);
  e(0x4014, 0);
  e(0x4020, a.out + output_offset);
  e(0x4024, output_surface << 4);
  e(0x4030, out.width - 1);
  e(0x4034, t.output_height - 1);
  e(0x4038, 0);
  e(0x403C, (out.channels - 1) << 16 | (output_channels - 1));
  e(0x4040, 0x00020150);
  e(0x4044, 0);
  e(0x4048, 0);
  e(0x404C, 0);
  e(0x4050, dw ? 0x36C : 0x124);
  e(0x4054, (0x80 - op.weight_zero) & 0xFFFF);
  e(0x4058, output_channels - 1);
  e(0x405C, (t.output_height - 1) << 16 | (out.width - 1));
  e(0x4060, 0x53);
  e(0x4064, 0);
  e(0x4068, 0);
  e(0x406C, 0);
  e(0x4070, op.in2 ? 0x904202C0u : 0x383u);
  e(0x4074, op.in2 ? 0x80 - op.in2->zero_point : 0);
  e(0x4078, ew_scale_value);
  e(0x407C, 0);
  e(0x4080, out.zero_point - 0x80);
  e(0x4084, scale);
  e(0x4088, shift - 1);
  for (uint16_t r = 0x4090; r <= 0x40AC; r += 4) e(r, 0);
  e(0x40C0, (out.width * out.height * 2 * (dw ? 2 : 1)) << 4);
  e(0x40C4, 0);
  for (uint16_t r = 0x4100; r <= 0x412C; r += 4) e(r, 0);
  e(0x500C, out.width - 1);
  e(0x5010, t.output_height - 1);
  e(0x5014, output_channels - 1);
  e(0x5018, op.in2 ? a.in2 + output_offset : 0);
  e(0x501C, 0x2);
  e(0x5020, a.bias);
  e(0x5028, 0);
  e(0x502C, 0);
  e(0x5034, op.in2 ? 0x40000004u : 0x1u);
  e(0x5038, op.in2 ? a.in2 + output_offset + out.width * out.height * 16 : 0);
  e(0x5040, op.in2 ? std::max(out.width * out.height, 12u) << 4 : 0);
  e(0x5044, (op.in2 ? 0x7D00u : 0x7810u) + (dw ? 6 : 0));
  e(0x5048, 0);
  e(0x504C, op.in2 ? notch << 4 : 0);
  e(0x5064, 0);
  e(0x5068, 0x01010101);
  e(0x506C, op.in2 ? notch << 4 : 0);
  e.tail(0x1D);
  return e.list;
}

struct Fixed {
  uint32_t scale;
  int32_t shift;
};
Fixed to_fixed(double r) {
  int e = 0;
  const double f = frexp(r, &e);
  Fixed out{static_cast<uint32_t>(lround(f * 32768.0)), 15 - e};
  if (out.scale == 32768) out.scale = 16384, out.shift -= 1;
  return out;
}
// 11.7.
List emit_addition(const Tensor& in, const Tensor& in2, const Tensor& out, uint32_t a_in, uint32_t a_in2, uint32_t a_out) {
  Emit e;
  const double m = std::max(in.scale, in2.scale);
  Fixed bs = to_fixed(in.scale / m), ew = to_fixed(in2.scale / m), oc = to_fixed(m / out.scale);
  bs.shift -= 14;
  ew.shift -= 14;
  oc.shift += 14;
  const uint32_t channels = align_up(out.channels, 16), stride = out.width * out.height;
  e(0x4004, 0xE);
  e(0x5004, 0xE);
  e(0x400C, 0x1E5);
  e(0x4010, static_cast<uint32_t>(bs.shift) << 4);
  e(0x4014, 0);
  e(0x4020, a_out);
  e(0x4024, stride << 4);
  e(0x4030, out.width - 1);
  e(0x4034, out.height - 1);
  e(0x4038, 0);
  e(0x403C, (channels - 1) << 16 | (channels - 1));
  e(0x4040, 0x20040);
  e(0x4044, 0x80 - in.zero_point);
  e(0x4048, bs.scale << 16 | static_cast<uint32_t>(bs.shift) << 8);
  e(0x404C, 0);
  e(0x4050, 0x2);
  e(0x4054, 0);
  e(0x4058, channels - 1);
  e(0x405C, (out.height - 1) << 16 | (out.width - 1));
  e(0x4060, 0x53);
  e(0x4064, 0);
  e(0x4068, 0);
  e(0x406C, 0);
  e(0x4070, 0x904202C0u);
  e(0x4074, 0x80 - in2.zero_point);
  e(0x4078, static_cast<uint32_t>(ew.shift) << 16 | ew.scale);
  e(0x407C, 0);
  e(0x4080, out.zero_point - 0x80);
  e(0x4084, oc.scale);
  e(0x4088, static_cast<uint32_t>(oc.shift));
  for (uint16_t r = 0x4090; r <= 0x40AC; r += 4) e(r, 0);
  e(0x40C0, stride << 4);
  e(0x40C4, 0);
  for (uint16_t r = 0x4100; r <= 0x412C; r += 4) e(r, 0);
  e(0x500C, out.width - 1);
  e(0x5010, out.height - 1);
  e(0x5014, channels - 1);
  e(0x5018, a_in);
  e(0x501C, 0);
  e(0x5020, 0);
  e(0x5028, 0);
  e(0x502C, 0);
  e(0x5034, 0x40000004u);
  e(0x5038, a_in2);
  e(0x5040, stride << 4);
  e(0x5044, 0x7801);
  e(0x5048, 0);
  e(0x504C, 0);
  e(0x5064, 0);
  e(0x5068, 0x01010101);
  e(0x506C, 0);
  e.tail(0x18);
  return e.list;
}

// The machine around one core: memory below 4 GiB reached with the identity mapping, and the driver's side of the registers.
struct Rig {
  drivertest::DmaArena arena;
  drivertest::EventLog log;
  drivertest::FakeInterruptLines lines;
  FakeRknnCore core;
  std::atomic<uint32_t> interrupts{0};
  static constexpr uint32_t kLine = 110;

  explicit Rig(uint32_t index = 0)
      : core("npu" + std::to_string(index), index,
             [this](uint32_t iova, uint32_t bytes, bool) -> uint8_t* { return arena.device_range_ok(iova, bytes) ? reinterpret_cast<uint8_t*>(uintptr_t{iova}) : nullptr; },
             &lines, kLine, &log),
        index_(index) {
    CHECK(lines.attach(kLine, true, true, &Rig::on_interrupt, this, "rknn"));
  }
  ~Rig() { lines.detach(kLine, &Rig::on_interrupt, this); }
  // The fast handler of section 14.
  static bool on_interrupt(void* context) {
    Rig* rig = static_cast<Rig*>(context);
    const uint32_t raw = rig->core.pc().read32(0x2C);
    if ((raw & 0x300) == 0) return false;
    rig->core.pc().write32(0x20, 0);
    ++rig->interrupts;
    return true;
  }
  uint32_t buffer(size_t bytes) {
    uint8_t* p = static_cast<uint8_t*>(arena.allocate_device((bytes + 4095) & ~size_t{4095}, 4096));
    if (!p) abort();
    memset(p, 0, (bytes + 4095) & ~size_t{4095});
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p));
  }
  static uint8_t* host(uint32_t address) { return reinterpret_cast<uint8_t*>(uintptr_t{address}); }
  uint32_t put(const List& list) {
    const uint32_t at = buffer(list.size() * 8 + 16);
    memcpy(host(at), list.data(), list.size() * 8);
    return at;
  }
  // 10.3.
  void start(uint32_t list, uint32_t words) {
    const uint32_t pointer = 0xEu | 0x10000000u * index_;
    core.pc().write32(0x10, 1);
    core.cna().write32(0x04, pointer);
    core.core().write32(0x04, pointer);
    core.pc().write32(0x10, list);
    core.pc().write32(0x14, (words + 1) / 2 - 1);
    core.pc().write32(0x20, 0x300);
    core.pc().write32(0x24, 0x300);
    core.pc().write32(0x30, 0x7001);
    core.pc().write32(0x34, 0);
    core.pc().write32(0x08, 1);
  }
  // 10.4.
  void stop() {
    core.pc().write32(0x08, 0);
    core.pc().write32(0x24, 0x1FFFF);
  }
  // Runs one list to its interrupt. True if the task completed.
  bool run(const List& list) {
    const uint32_t before = core.tasks_completed();
    start(put(list), static_cast<uint32_t>(list.size()));
    const bool done = core.tasks_completed() == before + 1;
    stop();
    return done;
  }
  uint32_t index_;
};

struct Loaded {
  Addresses a;
};
Addresses load(Rig& rig, const Conv& op) {
  Addresses a;
  if (op.raw1()) {
    const uint32_t pitch = (op.out.channels > 1 || op.add()) ? std::max(op.in.width, 16u) : op.in.width;
    a.in = rig.buffer(size_t{pitch} * std::max(op.in.height, 16u));
    memset(Rig::host(a.in), static_cast<int>(op.in.zero_point), size_t{pitch} * std::max(op.in.height, 16u));
    for (uint32_t r = 0; r < op.in.height; ++r)
      for (uint32_t c = 0; c < op.in.width; ++c) Rig::host(a.in)[size_t{r} * pitch + c] = op.in.at(r, c, 0);
  } else {
    a.in = rig.buffer(blocked_bytes(op.in));
    to_blocked(op.in, Rig::host(a.in));
  }
  const std::vector<uint8_t> weights = pack_weights(op);
  a.weights = rig.buffer(weights.size());
  memcpy(Rig::host(a.weights), weights.data(), weights.size());
  const std::vector<int32_t> bias = hardware_bias(op);
  a.bias = rig.buffer(bias.size() * 4);
  memcpy(Rig::host(a.bias), bias.data(), bias.size() * 4);
  a.out = rig.buffer(blocked_bytes(op.out));
  if (op.in2) {
    a.in2 = rig.buffer(blocked_bytes(*op.in2));
    to_blocked(*op.in2, Rig::host(a.in2));
  }
  return a;
}
// The largest difference between the output in memory and the reference; also counts exact matches.
int compare(const Tensor& expected, uint32_t address, uint32_t* exact = nullptr) {
  int worst = 0;
  uint32_t same = 0;
  for (uint32_t r = 0; r < expected.height; ++r)
    for (uint32_t c = 0; c < expected.width; ++c)
      for (uint32_t ch = 0; ch < expected.channels; ++ch) {
        const int d = abs(int{from_blocked(expected, Rig::host(address), r, c, ch)} - int{expected.at(r, c, ch)});
        worst = std::max(worst, d);
        same += d == 0;
      }
  if (exact) *exact = same;
  return worst;
}
bool clean(Rig& rig, int line) {
  if (rig.core.violations().empty()) return true;
  printf("line %d: unexpected violations:\n", line);
  rig.core.dump_violations();
  return false;
}
Conv simple_conv(uint32_t seed = 1) {
  Conv op;   // the checklist's first task: 1x1, 16 channels of 4x4 in, 32 channels out
  op.in.height = op.in.width = 4;
  op.in.channels = 16;
  op.in.scale = 0.02f;
  op.in.zero_point = 120;
  op.out.channels = 32;
  op.out.scale = 0.05f;
  op.out.zero_point = 131;
  op.weight_zero = 125;
  op.weight_scale = 0.007f;
  op.make(seed);
  op.reference();
  return op;
}

void test_first_task() {
  Rig rig;
  Conv op = simple_conv();
  const Addresses a = load(rig, op);
  const List list = emit_convolution(op, whole_task(op), a);
  CHECK(list.size() == 130);
  CHECK(rig.run(list));
  CHECK(clean(rig, __LINE__));
  uint32_t exact = 0;
  CHECK(compare(op.out, a.out, &exact) <= 1);
  CHECK(exact > 16 * 32 * 3 / 4);   // most values agree exactly; the rest differ by the 15-bit multiplier
  CHECK(rig.core.tasks_started() == 1 && rig.core.tasks_completed() == 1 && rig.core.last_enable_mask() == 0x1D && rig.interrupts == 1);
  CHECK(rig.core.last_commands().size() == 130 && rig.core.last_commands()[0].target == 0x0201 && rig.core.last_commands()[0].offset == 0x1040);
  CHECK(rig.core.peek(0x4020) == a.out && rig.core.peek(0x1110) == a.weights);
  CHECK(rig.log.contains("npu0 w pc+0x0010 0x00000001") && rig.log.contains("npu0 w cna+0x0004 0x0000000E") && rig.log.contains("npu0 r pc+0x002C 0x00000100"));
  // What the task touched: the list, the input, the weights, the bias, the output.
  bool read_list = false, wrote_out = false, wrote_elsewhere = false;
  for (const FakeRknnCore::Touch& t : rig.core.touched()) {
    read_list |= !t.write && t.bytes == 130 * 8;
    wrote_out |= t.write && t.iova >= a.out && t.iova < a.out + blocked_bytes(op.out);
    wrote_elsewhere |= t.write && !(t.iova >= a.out && t.iova + t.bytes <= a.out + blocked_bytes(op.out));
  }
  CHECK(read_list && wrote_out && !wrote_elsewhere);
  // Padding channels do not exist here (32 real of 32); rounding by truncation shifts results down by at most one more.
  rig.core.rounding = FakeRknnCore::Rounding::Truncate;
  CHECK(rig.run(list));
  CHECK(compare(op.out, a.out) <= 2 && compare(op.out, a.out) >= 1);
  CHECK(rig.core.raw_status() == 0);

  // The accumulator truncated by one bit (11.4): half the bias, one less shift.
  Rig rig2(2);
  Conv t1 = simple_conv(5);
  t1.truncate = 1;
  const Addresses a2 = load(rig2, t1);
  CHECK(rig2.run(emit_convolution(t1, whole_task(t1), a2)));
  CHECK(clean(rig2, __LINE__));
  CHECK(compare(t1.out, a2.out) <= 2);
  CHECK(rig2.log.contains("npu2 w core+0x0004 0x2000000E"));
}

void test_strided_padded() {
  Rig rig(1);
  Conv op;
  op.in.height = 9;
  op.in.width = 7;
  op.in.channels = 24;
  op.in.scale = 0.03f;
  op.in.zero_point = 97;
  op.out.channels = 40;
  op.out.scale = 0.11f;
  op.out.zero_point = 12;
  op.kh = op.kw = 3;
  op.stride = 2;
  op.pad_top = op.pad_bottom = op.pad_left = op.pad_right = 1;
  op.weight_zero = 140;
  op.weight_scale = 0.004f;
  op.make(11);
  op.reference();
  CHECK(op.out.height == 5 && op.out.width == 4);
  const Addresses a = load(rig, op);
  CHECK(rig.run(emit_convolution(op, whole_task(op), a)));
  CHECK(clean(rig, __LINE__));
  CHECK(compare(op.out, a.out) <= 1);
  // 40 real channels: channels 40..47 of the third surface and all of the fourth hold the zero point, and nothing lies beyond the tensor's buffer.
  const uint8_t* out = Rig::host(a.out);
  const size_t plane = size_t{5} * 4 * 16;
  CHECK(out[2 * plane + 8] == static_cast<uint8_t>(12 - 0x80) && out[3 * plane + 5] == static_cast<uint8_t>(12 - 0x80));
  // An odd number of kernels (a zero kernel is appended) and fewer than 16 input channels with more than one surface of output.
  Conv odd = op;
  odd.in.channels = 5;
  odd.out.channels = 35;
  odd.pad_top = odd.pad_left = 0;
  odd.make(12);
  odd.reference();
  const Addresses b = load(rig, odd);
  CHECK(rig.run(emit_convolution(odd, whole_task(odd), b)));
  CHECK(clean(rig, __LINE__));
  CHECK(compare(odd.out, b.out) <= 1);
  // 20 input channels: the "IC % 32 > 16" rule of the weight stream.
  Conv twenty = op;
  twenty.in.channels = 20;
  twenty.out.channels = 2;
  twenty.make(13);
  twenty.reference();
  const Addresses c = load(rig, twenty);
  CHECK(rig.run(emit_convolution(twenty, whole_task(twenty), c)));
  CHECK(clean(rig, __LINE__));
  CHECK(compare(twenty.out, c.out) <= 1);
}

void test_depthwise() {
  for (uint32_t channels : {16u, 24u, 40u}) {
    Rig rig;
    Conv op;
    op.depthwise = true;
    op.in.height = 6;
    op.in.width = 5;
    op.in.channels = channels;
    op.in.scale = 0.05f;
    op.in.zero_point = 0x8B;   // (the padding-value rule 3)
    op.out.scale = 0.09f;
    op.out.zero_point = 100;
    op.kh = op.kw = 3;
    op.pad_top = op.pad_bottom = op.pad_left = op.pad_right = 1;
    op.weight_zero = 111;
    op.weight_scale = 0.02f;
    op.make(20 + channels);
    op.reference();
    const Addresses a = load(rig, op);
    const List list = emit_convolution(op, whole_task(op), a);
    CHECK(value_of(list, 0x1184) == 0x0B0B && value_of(list, 0x3010) == 3);
    CHECK(rig.run(list));
    CHECK(clean(rig, __LINE__));
    CHECK(compare(op.out, a.out) <= 1);
    // Every padded channel written would leave the buffer for 16 channels (64 channels programmed, room for 32): the default stays inside it.
    auto written_end = [&] {
      uint64_t end = 0;
      for (const FakeRknnCore::Touch& t : rig.core.touched())
        if (t.write) end = std::max<uint64_t>(end, uint64_t{t.iova} + t.bytes);
      return end;
    };
    CHECK(written_end() <= uint64_t{a.out} + blocked_bytes(op.out));
    if (channels == 16) {
      rig.core.clear_logs();
      rig.core.padding_channels = FakeRknnCore::PaddingChannels::All;
      (void)rig.run(list);
      CHECK(written_end() == uint64_t{a.out} + 2 * blocked_bytes(op.out));   // 64 channels: four surfaces where the buffer has two
      rig.core.clear_logs();
      rig.core.padding_channels = FakeRknnCore::PaddingChannels::None;
      CHECK(rig.run(list) && written_end() == uint64_t{a.out} + blocked_bytes(op.out) / 2);
    }
  }
}

void test_raw_input() {
  for (uint32_t out_channels : {8u, 1u}) {
    Rig rig;
    Conv op;
    op.in.height = 12;
    op.in.width = 10;
    op.in.channels = 1;
    op.in.scale = 0.0078f;
    op.in.zero_point = 128;
    op.out.channels = out_channels;
    op.out.scale = 0.04f;
    op.out.zero_point = 3;
    op.kh = op.kw = 3;
    op.pad_top = op.pad_bottom = op.pad_left = op.pad_right = 1;
    op.weight_zero = 122;
    op.weight_scale = 0.03f;
    op.make(31 + out_channels);
    op.reference();
    const Addresses a = load(rig, op);
    const List list = emit_convolution(op, whole_task(op), a);
    CHECK(value_of(list, 0x100C) == 0x60008000u && (value_of(list, 0x1020) >> 16) == (out_channels > 1 ? 16u : 10u) && (value_of(list, 0x1084) >> 16) == 10);
    CHECK(rig.run(list));
    CHECK(clean(rig, __LINE__));
    CHECK(compare(op.out, a.out) <= 1);
  }
}

void test_fused_addition() {
  Rig rig;
  Conv op = simple_conv(41);
  Tensor second;
  second.height = second.width = 4;
  second.channels = 32;
  second.scale = 0.03f;
  second.zero_point = 77;
  second.fill_random(42);
  op.in2 = &second;
  op.reference();
  const Addresses a = load(rig, op);
  const List list = emit_convolution(op, whole_task(op), a);
  CHECK(value_of(list, 0x4070) == 0x904202C0u && value_of(list, 0x1184) == 0xFFFFFF80u);
  CHECK(rig.run(list));
  CHECK(clean(rig, __LINE__));
  CHECK(compare(op.out, a.out) <= 1);
  // The operand really is used: another operand, another result.
  Conv without = op;
  without.in2 = nullptr;
  without.reference();
  CHECK(compare(without.out, a.out) > 1);
  // EW_BASE_ADDR anywhere else is not what the document's formula gives.
  List moved = list;
  patch(moved, 0x5038, a.in2);
  CHECK(rig.run(moved) && rig.core.has_violation("EW_BASE_ADDR"));
}

void test_addition() {
  Rig rig;
  Tensor a, b, out;
  a.height = b.height = out.height = 5;
  a.width = b.width = out.width = 3;
  a.channels = b.channels = out.channels = 20;
  a.scale = 0.02f, a.zero_point = 110;
  b.scale = 0.01f, b.zero_point = 131;
  out.scale = 0.03f, out.zero_point = 125;
  a.fill_random(51);
  b.fill_random(52);
  out.data.resize(a.data.size());
  for (size_t i = 0; i < a.data.size(); ++i) {
    const double v = floor((a.scale * (double(a.data[i]) - a.zero_point) + b.scale * (double(b.data[i]) - b.zero_point)) / out.scale + 0.5) + out.zero_point;
    out.data[i] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
  }
  const uint32_t pa = rig.buffer(blocked_bytes(a)), pb = rig.buffer(blocked_bytes(b)), po = rig.buffer(blocked_bytes(out));
  to_blocked(a, Rig::host(pa));
  to_blocked(b, Rig::host(pb));
  const List list = emit_addition(a, b, out, pa, pb, po);
  CHECK(rig.run(list));
  CHECK(clean(rig, __LINE__));
  CHECK(compare(out, po) <= 1);
  CHECK(rig.core.last_enable_mask() == 0x18);
  // Padding channels 20..31: both operands hold their zero points there, so the sum is the output's zero point.
  CHECK(Rig::host(po)[size_t{5} * 3 * 16 + 4] == static_cast<uint8_t>(125 - 0x80) || Rig::host(po)[size_t{5} * 3 * 16 + 4] == static_cast<uint8_t>(124 - 0x80) ||
        Rig::host(po)[size_t{5} * 3 * 16 + 4] == static_cast<uint8_t>(126 - 0x80));
  List bad = list;
  patch(bad, 0x400C, 0x1E4);
  CHECK(rig.run(bad) && rig.core.has_violation("FLYING_MODE"));
  rig.core.clear_violations();
  bad = list;
  patch(bad, 0x5040, 16);
  CHECK(rig.run(bad) && rig.core.has_violation("EW_SURF_STRIDE"));
}

void test_split() {
  Conv op;
  op.in.height = 8;
  op.in.width = 6;
  op.in.channels = 24;
  op.in.scale = 0.02f;
  op.in.zero_point = 90;
  op.out.channels = 40;
  op.out.scale = 0.2f;
  op.out.zero_point = 128;
  op.kh = op.kw = 3;
  op.pad_top = op.pad_bottom = op.pad_left = op.pad_right = 1;
  op.weight_zero = 128;
  op.weight_scale = 0.01f;
  op.make(61);
  op.reference();
  Rig whole;
  const Addresses a = load(whole, op);
  CHECK(whole.run(emit_convolution(op, whole_task(op), a)));
  CHECK(clean(whole, __LINE__));
  CHECK(compare(op.out, a.out) <= 1);

  // The same in two tasks: input rows 0..4 give output rows 0..3, input rows 3..7 give output rows 4..7; the second reuses the weights.
  Rig split;
  const Addresses b = load(split, op);
  Task first, second;
  first.input_height = 5, first.pad_top = 1, first.output_height = 4, first.data_bank = 7, first.weight_bank = 5;
  second.top = 3, second.input_height = 5, second.pad_bottom = 1, second.output_height = 4, second.output_row = 4, second.data_bank = 7, second.weight_bank = 5, second.reuse = true;
  const List l1 = emit_convolution(op, first, b), l2 = emit_convolution(op, second, b);
  CHECK(value_of(l2, 0x1070) == b.in + 6 * 16 * 3 && value_of(l2, 0x4020) == b.out + 6 * 16 * 4 && (value_of(l2, 0x1040) & (1u << 13)));
  CHECK(split.run(l1));
  CHECK(split.core.raw_status() == 0);
  CHECK(split.run(l2));
  CHECK(clean(split, __LINE__));
  CHECK(split.core.tasks_completed() == 2 && split.interrupts == 2);
  CHECK(memcmp(Rig::host(a.out), Rig::host(b.out), blocked_bytes(op.out)) == 0);
}

void test_violations() {
  Conv op = simple_conv(71);
  Rig rig;
  const Addresses a = load(rig, op);
  const List good = emit_convolution(op, whole_task(op), a);
  auto expect = [&](List list, const char* part, bool completes = true) {
    rig.core.clear_violations();
    const bool done = rig.run(list);
    if (done != completes || !rig.core.has_violation(part)) {
      printf("FAILED: expected a violation with \"%s\" (task %s)\n", part, done ? "completed" : "did not complete");
      rig.core.dump_violations();
      ++g_failed;
    }
    if (!completes) rig.core.pulse_reset();
  };
  List l = good;
  patch(l, 0x3014, 7 << 16 | 3);
  expect(l, "CORE_DATAOUT_SIZE_0");
  l = good, patch(l, 0x102C, 15);
  expect(l, "DATAOUT_ATOMICS");
  l = good, patch(l, 0x1028, 5);
  expect(l, "DATAOUT_WIDTH");
  l = good, patch(l, 0x405C, 0);
  expect(l, "DPU_WDMA_SIZE_1");
  l = good, patch(l, 0x500C, 1);
  expect(l, "DPU_RDMA cube");
  l = good, patch(l, 0x1030, 17);
  expect(l, "CNA_WEIGHT_SIZE0");
  l = good, patch(l, 0x1034, 17);
  expect(l, "CNA_WEIGHT_SIZE1");
  l = good, patch(l, 0x1024, 15 << 16 | 32);
  expect(l, "DATAIN_CHANNEL");
  l = good, patch(l, 0x3018, 63);
  expect(l, "CORE_DATAOUT_SIZE_1");
  l = good, patch(l, 0x4004, 0);
  expect(l, "DPU_S_POINTER");
  l = good, patch(l, 0x5004, 2);
  expect(l, "DPU_RDMA_RDMA_S_POINTER");
  l = good, patch(l, 0x1040, 8 | 5 << 4);
  expect(l, "CBUF banks");
  l = good, patch(l, 0x1040, 0 | 5 << 4);
  expect(l, "CBUF banks");
  l = good, patch(l, 0x1014, 1 | 2 << 3);
  expect(l, "STRIDE differ");
  l = good, patch(l, 0x3010, 3);
  expect(l, "DW_EN");
  l = good, patch(l, 0x4024, 16);
  expect(l, "DPU_DST_SURF_STRIDE");   // (the surfaces then overlap, but the task still ends)
  l = good, drop_first(l, 0x1068);
  expect(l, "never written in this list: 0x1068");
  l = good, drop_first(l, 0x100C);
  expect(l, "CNA_CONV_CON1 is not written twice");
  l = good, drop_first(l, 0x1040);
  expect(l, "CNA_CBUF_CON0 is not written twice");
  l = good, patch(l, 0x1038, 1 << 24 | 1 << 16 | 31);
  expect(l, "WEIGHT_KERNELS");
  l = good, patch(l, 0x501C, 0);
  expect(l, "BRDMA_DATA_USE");
  l = good, patch(l, 0x5034, 0);
  expect(l, "ERDMA_DISABLE");
  l = good, patch(l, 0x104C, 0);
  expect(l, "CNA_CVT_CON0");
  l = good, patch(l, 0x107C, 99);
  expect(l, "LINE_STRIDE");
  l = good, l[l.size() - 1] = cmd(0x0081, 0x0008, 0x7F);
  expect(l, "enable mask", false);
  l = good, l[l.size() - 3] = 0;
  expect(l, "tail word n-3");
  l = good, l[l.size() - 2] = cmd(0x0201, 0x1040, 0x75);
  expect(l, "tail word n-2");
  l = good, l[l.size() - 4] = cmd(0x0201, 0x1040, 0x75);
  expect(l, "tail word n-4");

  // A 3x3 kernel on a task whose input is too short for its output, and too many rows for the banks it was given.
  Conv big;
  big.in.height = 40, big.in.width = 40, big.in.channels = 32;
  big.out.channels = 32;
  big.kh = big.kw = 3;
  big.pad_top = big.pad_bottom = big.pad_left = big.pad_right = 1;
  big.make(72);
  big.reference();
  const Addresses b = load(rig, big);
  Task t = whole_task(big);
  CHECK(t.data_bank == 2);
  rig.core.clear_violations();
  CHECK(rig.run(emit_convolution(big, t, b)) && clean(rig, __LINE__) && compare(big.out, b.out) <= 1);
  t.data_bank = 1, t.weight_bank = 11;
  expect(emit_convolution(big, t, b), "DATA_BANK is 1");
  t = whole_task(big);
  t.reuse = true, t.data_bank = 11, t.weight_bank = 1;   // 9216 bytes of weights need 1 bank: fits
  rig.core.clear_violations();
  CHECK(rig.run(emit_convolution(big, t, b)) && clean(rig, __LINE__));
  t = whole_task(big);
  t.input_height = 30;   // the output still says 40 rows
  expect(emit_convolution(big, t, b), "more padding than the kernel");
  Conv heavy = big;      // 3*3*32*512 bytes of weights are 5 banks: "reuse" with 2 is a lie
  heavy.out.channels = 512;
  heavy.make(73);
  const Addresses h = load(rig, heavy);
  t = whole_task(heavy);
  t.reuse = true, t.data_bank = 10, t.weight_bank = 2;
  expect(emit_convolution(heavy, t, h), "WEIGHT_REUSE");

  // The start sequence.
  const uint32_t at = rig.put(good);
  rig.core.clear_violations();
  rig.core.pc().write32(0x10, at);   // (no "PC_BASE_ADDRESS = 1", no pointers)
  rig.core.pc().write32(0x14, 64);
  rig.core.pc().write32(0x20, 0x300);
  rig.core.pc().write32(0x24, 0x300);
  rig.core.pc().write32(0x30, 0x7001);
  rig.core.pc().write32(0x34, 0);
  rig.core.pc().write32(0x08, 1);
  CHECK(rig.core.has_violation("start sequence step 1") && rig.core.has_violation("start sequence step 3"));
  rig.stop();
  Rig other(1);   // core 1 started with core 0's pointer value
  const Addresses oa = load(other, op);
  const uint32_t oat = other.put(emit_convolution(op, whole_task(op), oa));
  other.index_ = 0;
  other.start(oat, 130);
  CHECK(other.core.has_violation("CNA_S_POINTER") && other.core.has_violation("CORE_S_POINTER") && other.core.tasks_completed() == 1);
  other.stop();
  other.core.clear_violations();
  other.index_ = 1;
  other.core.pc().write32(0x10, 1);
  other.core.cna().write32(0x04, 0x1000000E);
  other.core.core().write32(0x04, 0x1000000E);
  other.core.pc().write32(0x10, oat);
  other.core.pc().write32(0x14, 70);          // too many fetch units
  other.core.pc().write32(0x20, 0x3FF);       // every interrupt
  other.core.pc().write32(0x24, 0x300);
  other.core.pc().write32(0x30, 0x1);
  other.core.pc().write32(0x34, 0);
  other.core.pc().write32(0x08, 1);
  CHECK(other.core.has_violation("PC_REGISTER_AMOUNTS is 70") && other.core.has_violation("step 6") && other.core.has_violation("step 8"));
  other.core.clear_violations();
  other.core.pc().write32(0x08, 1);
  CHECK(other.core.has_violation("PC_OPERATION_ENABLE set while it is set") && other.core.has_violation("start sequence"));
  other.stop();

  // Register accesses the hardware has no meaning for.
  rig.core.clear_violations();
  (void)rig.core.pc().read8(0x00);
  rig.core.pc().write16(0x20, 1);
  rig.core.pc().write32(0x2C, 1);
  rig.core.pc().write32(0x40, 1);
  (void)rig.core.pc().read32(0x18);
  CHECK(rig.core.violations().size() == 5 && rig.core.has_violation("bad read access") && rig.core.has_violation("bad write access") &&
        rig.core.has_violation("read-only") && rig.core.has_violation("undefined PC register"));
  CHECK(rig.core.pc().length() == 0x1000 && rig.core.cna().length() == 0x1000 && rig.core.core().length() == 0x1000);
}

void test_malformed_lists() {
  Conv op = simple_conv(81);
  Rig rig;
  const Addresses a = load(rig, op);
  const List good = emit_convolution(op, whole_task(op), a);
  auto hangs = [&](const List& list, const char* part) {
    rig.core.clear_violations();
    const uint32_t completed = rig.core.tasks_completed();
    rig.start(rig.put(list), static_cast<uint32_t>(list.size()));
    CHECK(rig.core.tasks_completed() == completed && rig.core.raw_status() == 0 && rig.core.task_pending());
    if (!rig.core.has_violation(part)) {
      printf("FAILED: expected \"%s\"\n", part);
      rig.core.dump_violations();
      ++g_failed;
    }
    CHECK(!rig.core.finish_pending());   // it never ends
    rig.core.pulse_reset();
    CHECK(!rig.core.task_pending());
  };
  List l(good.begin(), good.end() - 4);   // no tail at all
  l.push_back(0);
  l.push_back(0);
  hangs(l, "no tail");
  l = good, l[10] = cmd(0x0301, 0x1020, 0);
  hangs(l, "unknown target 0x0301");
  l = good, l[10] = cmd(0x0201, 0x4020, 0);
  hangs(l, "offset 0x4020 is not a register of CNA");
  l = good, l[10] = cmd(0x0201, 0x1048, 0);   // inside the CNA range, but no register is there
  hangs(l, "offset 0x1048 is not a register of CNA");
  l = good, l[10] = cmd(0x4001, 0x6004, 0xE), l[l.size() - 1] = cmd(0x0081, 0x0008, 0x60);   // a pooling task: decodes, but the model cannot run it
  hangs(l, "enable mask");
  l = good, patch(l, 0x1014, 0);
  hangs(l, "zero stride");
  // An address that is not 16-byte aligned (the start sequence itself is then wrong at step 4 only in value: any address is accepted there).
  rig.core.clear_violations();
  const uint32_t at = rig.put(good);
  rig.start(at + 8, 130);
  CHECK(rig.core.has_violation("not 16-byte aligned") && rig.core.task_pending() && rig.core.tasks_completed() == 0);
  rig.core.pulse_reset();
  CHECK(rig.core.resets() == 7);
}

void test_endings() {
  Conv op = simple_conv(91);
  Rig rig;
  const Addresses a = load(rig, op);
  const List list = emit_convolution(op, whole_task(op), a);
  const uint32_t at = rig.put(list);

  // Held, then finished later (here by the clock).
  drivertest::FakeDriverTime time;
  rig.core.hold_completions(true);
  rig.start(at, 130);
  CHECK(rig.core.task_pending() && rig.core.tasks_started() == 1 && rig.core.tasks_completed() == 0 && rig.interrupts == 0 && rig.core.raw_status() == 0);
  CHECK(Rig::host(a.out)[0] == 0);   // nothing written yet
  time.at(300, [&] { CHECK(rig.core.finish_pending()); });
  time.delay_us(200);
  CHECK(rig.interrupts == 0);
  time.delay_us(200);
  CHECK(rig.interrupts == 1 && rig.core.tasks_completed() == 1 && rig.core.raw_status() == 0x100 && rig.core.pc().read32(0x28) == 0 && rig.core.pc().read32(0x20) == 0);
  CHECK(compare(op.out, a.out) <= 1 && !rig.core.finish_pending());
  rig.stop();
  CHECK(rig.core.raw_status() == 0 && rig.core.stopped_while_running() == 0);
  // The next completion is group 1.
  rig.start(at, 130);
  CHECK(rig.core.finish_pending() && rig.core.raw_status() == 0x200 && rig.interrupts == 2);
  // Enabling the mask again with the status still pending pulls the line again; clearing it lets go.
  rig.core.pc().write32(0x20, 0x300);
  CHECK(rig.interrupts == 3 && rig.lines.raised(Rig::kLine) == 3);
  rig.core.pc().write32(0x24, 0x200);
  rig.core.pc().write32(0x20, 0x300);
  CHECK(rig.interrupts == 3 && rig.core.pc().read32(0x2C) == 0);
  rig.core.pc().write32(0x08, 0);

  // The stop of the previous task landing on a running one (section 6).
  memset(Rig::host(a.out), 0, blocked_bytes(op.out));
  rig.start(at, 130);
  rig.core.pc().write32(0x08, 0);
  CHECK(rig.core.stopped_while_running() == 1 && !rig.core.task_pending() && !rig.core.finish_pending() && Rig::host(a.out)[0] == 0 && rig.core.raw_status() == 0);
  rig.core.hold_completions(false);

  // Hangs: nothing comes; a reset pulse clears the core and the next task runs.
  rig.core.hang_next(2);
  rig.start(at, 130);
  CHECK(rig.core.task_pending() && rig.core.raw_status() == 0 && !rig.core.finish_pending());
  rig.core.pulse_reset();
  CHECK(rig.core.pc().read32(0x20) == 0 && rig.core.pc().read32(0x08) == 0 && rig.core.peek(0x4020) == 0);
  rig.start(at, 130);
  CHECK(rig.core.task_pending());
  rig.core.pulse_reset();
  const uint32_t interrupts = rig.interrupts;
  CHECK(rig.run(list) && rig.interrupts == interrupts + 1 && rig.core.raw_status() == 0);
  CHECK(rig.core.pc().read32(0x3C) == rig.core.tasks_completed());

  // Bus errors: the bit is set, no DPU bit, and the line stays quiet with the mask of 10.3.
  rig.core.fail_next_with(FakeRknnCore::DmaError::Read);
  rig.start(at, 130);
  CHECK(rig.core.raw_status() == 0x1000 && rig.interrupts == interrupts + 1);
  rig.stop();
  CHECK(rig.core.raw_status() == 0);
  rig.core.pulse_reset();
  rig.core.fail_next_with(FakeRknnCore::DmaError::Write);
  rig.start(at, 130);
  CHECK(rig.core.raw_status() == 0x2000);
  rig.core.pulse_reset();

  // An interrupt that is not the core's.
  const uint32_t unhandled = rig.lines.unhandled(Rig::kLine);
  rig.core.spurious_interrupt();
  CHECK(rig.lines.unhandled(Rig::kLine) == unhandled + 1 && rig.interrupts == interrupts + 1);

  // A fault: the output buffer is gone when the task runs; then the list itself.
  CHECK(clean(rig, __LINE__));
  rig.arena.deallocate(Rig::host(a.out));
  const uint32_t completed = rig.core.tasks_completed();
  rig.start(at, 130);
  CHECK(rig.core.faults() == 1 && rig.core.tasks_completed() == completed && rig.core.task_pending() && rig.core.raw_status() == 0);
  rig.core.pulse_reset();
  rig.arena.deallocate(Rig::host(at));
  rig.start(at, 130);
  CHECK(rig.core.faults() == 2 && rig.core.tasks_completed() == completed);
  rig.core.pulse_reset();
  rig.start(0xFFFFFFF0u, 130);   // runs off the end of the address space
  CHECK(rig.core.faults() == 3);
  rig.core.pulse_reset();
  CHECK(clean(rig, __LINE__));

  // Power and clocks.
  rig.core.set_version(0x1234, 0xABCD5678);
  CHECK(rig.core.pc().read32(0x00) == 0x1234 && rig.core.pc().read32(0x04) == 0xABCD5678);
  rig.core.pc().write32(0x20, 0x300);
  rig.core.set_clocks(false);
  CHECK(rig.core.pc().read32(0x00) == 0xFFFFFFFFu && rig.core.has_violation("access while off: read"));
  rig.core.pc().write32(0x20, 0);
  CHECK(rig.core.has_violation("access while off: write"));
  rig.core.set_clocks(true);
  CHECK(rig.core.pc().read32(0x20) == 0x300);   // the write was dropped, the state kept
  rig.core.cna().write32(0x04, 0xE);
  rig.core.set_powered(false);
  CHECK(rig.core.cna().read32(0x04) == 0xFFFFFFFFu && !rig.core.powered());
  rig.core.set_powered(true);
  CHECK(rig.core.pc().read32(0x20) == 0 && rig.core.cna().read32(0x04) == 0 && rig.core.clocks());   // a power cut loses everything
  rig.core.clear_violations();
  rig.core.clear_logs();
  CHECK(rig.core.accesses().empty() && rig.core.touched().empty());
  (void)rig.core.core().read32(0x04);
  CHECK(rig.core.accesses().size() == 1 && rig.core.accesses()[0].window == FakeRknnCore::Window::Core && !rig.core.accesses()[0].write);

  // A core without an interrupt line: the status is there to be polled.
  FakeRknnCore polled("polled", 0, [&](uint32_t iova, uint32_t bytes, bool) -> uint8_t* {
    return rig.arena.device_range_ok(iova, bytes) ? reinterpret_cast<uint8_t*>(uintptr_t{iova}) : nullptr;
  });
  const Addresses pa = load(rig, op);
  const uint32_t pat = rig.put(emit_convolution(op, whole_task(op), pa));
  polled.pc().write32(0x10, 1);
  polled.cna().write32(0x04, 0xE);
  polled.core().write32(0x04, 0xE);
  polled.pc().write32(0x10, pat);
  polled.pc().write32(0x14, 64);
  polled.pc().write32(0x20, 0x300);
  polled.pc().write32(0x24, 0x300);
  polled.pc().write32(0x30, 0x7001);
  polled.pc().write32(0x34, 0);
  polled.pc().write32(0x08, 1);
  CHECK(polled.pc().read32(0x2C) == 0x100 && polled.pc().read32(0x28) == 0x100 && polled.violations().empty() && compare(op.out, pa.out) <= 1);
}

// Tasks run on three cores at once while other threads look at them.
void test_threads() {
  Conv op = simple_conv(101);
  std::atomic<bool> stop{false};
  std::vector<std::thread> threads;
  std::vector<std::unique_ptr<Rig>> rigs;
  for (uint32_t i = 0; i < 3; ++i) rigs.push_back(std::make_unique<Rig>(i));
  for (uint32_t i = 0; i < 3; ++i) {
    threads.emplace_back([&, i] {
      Rig& rig = *rigs[i];
      const Addresses a = load(rig, op);
      const List list = emit_convolution(op, whole_task(op), a);
      const uint32_t at = rig.put(list);
      for (int n = 0; n < 40; ++n) {
        rig.start(at, 130);
        rig.stop();
      }
      CHECK(rig.core.tasks_completed() == 40 && rig.interrupts == 40 && compare(op.out, a.out) <= 1);
      CHECK(clean(rig, __LINE__));
    });
  }
  threads.emplace_back([&] {
    while (!stop) {
      for (auto& rig : rigs) {
        (void)rig->core.raw_status();
        (void)rig->core.violations();
        (void)rig->core.tasks_started();
        (void)rig->core.last_commands();
        (void)rig->core.peek(0x4020);
        (void)rig->lines.raised(Rig::kLine);
      }
      std::this_thread::yield();
    }
  });
  for (size_t i = 0; i < 3; ++i) threads[i].join();
  stop = true;
  threads[3].join();
}

}  // namespace

int main() {
  test_first_task();
  test_strided_padded();
  test_depthwise();
  test_raw_input();
  test_fused_addition();
  test_addition();
  test_split();
  test_violations();
  test_malformed_lists();
  test_endings();
  test_threads();
  if (g_failed) {
    printf("RknnCoreModelTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnCoreModelTest: all passed\n");
  return 0;
}
