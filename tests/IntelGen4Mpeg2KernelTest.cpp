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

// The MPEG-2 VLD-mode macroblock kernels of the Intel Gen4 unit (IntelGen4Mpeg2Kernels, Gen4Gen5.Media.md 3.1 and 3.2) assembled for
// the 965GM, G45 and Ironlake and run on the media thread model of tests/FakeIntelGen4MediaThread.hpp, every selector of frame and
// field pictures. The planes they write are compared with a decoder written here from ISO/IEC 13818-2: inverse quantisation (7.4.2,
// 7.4.3 saturation, 7.4.4 mismatch control), the inverse DCT by its definition in double precision (A.1) rounded to nearest, the
// prediction of 7.6 (half-sample averages, field selection, chroma vectors halved toward zero, the average of two predictions) and
// the frame/field DCT order of 6.1.3. A sample is compared exactly unless the double-precision transform lands within 1e-3 of a
// rounding boundary (the kernel computes in single precision), where either neighbour is accepted.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4MediaThread.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mpeg2Kernels.hpp"

using namespace hardware::intel_gen4;
namespace e = hardware::intel_eu;
using fake_intel_eu_shader::Placed;
using fake_intel_gen4_media::MediaThread;
using fake_intel_gen4_media::Plane;

static int g_failed = 0;
static uint32_t g_runs = 0, g_mismatch_effects = 0, g_ambiguous = 0, g_half[4] = {}, g_same_frame = 0, g_uncoded = 0, g_saturated = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Group kGroups[] = {Group::I965GM, Group::G45, Group::Ironlake};
const char* gname(Group g) { return g == Group::I965GM ? "965GM" : (g == Group::G45 ? "G45" : "Ironlake"); }

uint32_t g_seed = 12345;
uint32_t rnd() {
  g_seed = g_seed * 1103515245u + 12345u;
  return (g_seed >> 8) & 0xFFFFFFu;
}
int32_t rnd_range(int32_t lo, int32_t hi) { return lo + int32_t(rnd() % uint32_t(hi - lo + 1)); }

constexpr uint32_t kMbW = 4, kMbH = 4;   // a 64x64 frame
constexpr uint32_t kW = kMbW * 16, kH = kMbH * 16;

struct Frame {
  Plane p[3];
  Frame() : p{Plane(kW, kH), Plane(kW / 2, kH / 2), Plane(kW / 2, kH / 2)} {}
  void randomise() {
    for (Plane& q : p)
      for (uint8_t& v : q.px) v = uint8_t(rnd());
  }
};

struct Mb {
  Mpeg2KernelKey key;
  uint32_t mbx = 1, mby = 1;
  uint8_t cbp = 0x3F;
  uint8_t qcode = 1;
  bool qtype = false;
  uint8_t dc_precision = 0;
  bool no_mismatch = false;
  int16_t mv[4][2] = {};   // field 0 forward, field 0 backward, field 1 forward, field 1 backward; [x, y]
  uint8_t select = 0;      // bit i: the field vector i reads
  bool second_field = false;
  uint8_t picture_type = 2;
  uint8_t structure = 3;   // 1 top, 2 bottom, 3 frame
  int16_t qf[6][64] = {};
  uint8_t intra_w[64], non_intra_w[64];
};

// --- The reference decoder ------------------------------------------------------------------------------------------------------

struct Residual {
  int32_t v[6][64] = {};
  bool ambiguous[6][64] = {};
};

void dequantise(const Mb& mb, uint32_t b, bool intra, bool mismatch, int32_t (&f)[64]) {
  const uint32_t qs = mpeg2_quantiser_scale(mb.qtype, mb.qcode);
  int32_t sum = 0;
  for (uint32_t i = 0; i < 64; ++i) {
    const int32_t q = mb.qf[b][i];
    int32_t v;
    if (intra && i == 0) {
      v = q * (8 >> mb.dc_precision);
    } else {
      const int32_t k = intra ? 0 : (q > 0) - (q < 0);
      v = ((2 * q + k) * int32_t(intra ? mb.intra_w[i] : mb.non_intra_w[i]) * int32_t(qs)) / 32;
    }
    if (v > 2047) v = 2047;
    if (v < -2048) v = -2048;
    f[i] = v;
    sum += v;
  }
  if (mismatch && (sum & 1) == 0) f[63] += (f[63] & 1) ? -1 : 1;
}

void idct(const int32_t (&f)[64], int32_t (&out)[64], bool (&ambiguous)[64]) {
  const double pi = 3.14159265358979323846;
  for (uint32_t y = 0; y < 8; ++y)
    for (uint32_t x = 0; x < 8; ++x) {
      double s = 0;
      for (uint32_t v = 0; v < 8; ++v)
        for (uint32_t u = 0; u < 8; ++u) {
          const double cu = u == 0 ? sqrt(0.5) : 1.0, cv = v == 0 ? sqrt(0.5) : 1.0;
          s += cu * cv * f[v * 8 + u] * cos((2 * x + 1) * u * pi / 16) * cos((2 * y + 1) * v * pi / 16);
        }
      s /= 4;
      double r = floor(s + 0.5);
      if (r > 255) r = 255;
      if (r < -256) r = -256;
      out[y * 8 + x] = int32_t(r);
      const double frac = s - floor(s);
      ambiguous[y * 8 + x] = fabs(frac - 0.5) < 1e-3 && s > -256.5 && s < 255.5;
    }
}

Residual residual(const Mb& mb) {
  Residual r;
  const bool intra = mb.key.prediction == Mpeg2Prediction::Intra;
  for (uint32_t b = 0; b < 6; ++b) {
    const bool coded = intra || ((mb.cbp >> (5 - b)) & 1u);
    if (!coded) continue;
    int32_t f[64];
    dequantise(mb, b, intra, !mb.no_mismatch, f);
    idct(f, r.v[b], r.ambiguous[b]);
    // Whether mismatch control changed this block's samples (so the tests are seen to exercise it).
    int32_t g[64], other[64];
    bool amb[64];
    dequantise(mb, b, intra, mb.no_mismatch, g);
    idct(g, other, amb);
    for (uint32_t i = 0; i < 64; ++i) g_mismatch_effects += other[i] != r.v[b][i];
  }
  return r;
}

// A sample of a reference plane: frame rows, or the rows of one field.
uint8_t sample(const Plane& p, int32_t x, int32_t y, int field) {
  if (field < 0) return p.at(x, y);
  const int32_t rows = int32_t((p.height - uint32_t(field) + 1) / 2);
  y = y < 0 ? 0 : (y >= rows ? rows - 1 : y);
  return p.at(x, y * 2 + field);
}

// One prediction block: w x h samples at (x0, y0) of `ref` (rows of `field`, or frame rows) displaced by the half-sample vector.
void predict_block(const Plane& ref, int field, int32_t x0, int32_t y0, int32_t mvx, int32_t mvy, uint32_t w, uint32_t h,
                   std::vector<int32_t>& out, uint32_t out_w, uint32_t row0, uint32_t step) {
  const int32_t ix = mvx >> 1, iy = mvy >> 1, hx = mvx & 1, hy = mvy & 1;
  ++g_half[hx + 2 * hy];
  for (uint32_t r = 0; r < h; ++r)
    for (uint32_t c = 0; c < w; ++c) {
      const int32_t x = x0 + ix + int32_t(c), y = y0 + iy + int32_t(r);
      const int32_t a = sample(ref, x, y, field), b = sample(ref, x + hx, y, field), cc = sample(ref, x, y + hy, field),
                    d = sample(ref, x + hx, y + hy, field);
      out[(row0 + r * step) * out_w + c] = (a + b + cc + d + 2) >> 2;
    }
}

struct Refs {
  const Frame* forward;
  const Frame* backward;
  const Frame* current;   // the destination before the macroblock (the first field of the frame)
};

void predict_plane(const Mb& mb, const Refs& refs, uint32_t plane, bool backward, std::vector<int32_t>& out) {
  const bool chroma = plane != 0;
  const uint32_t w = chroma ? 8 : 16, h = w;
  const int32_t x0 = int32_t(mb.mbx * w);
  const Frame& ref = backward ? *refs.backward : *refs.forward;
  const uint32_t v0 = backward ? 1 : 0, v1 = backward ? 3 : 2;
  auto vec = [&](uint32_t i, int32_t& x, int32_t& y) {
    x = mb.mv[i][0];
    y = mb.mv[i][1];
    if (chroma) {
      x /= 2;   // toward zero
      y /= 2;
    }
  };
  int32_t mx, my;
  if (mb.key.picture == Mpeg2Picture::Frame) {
    if (mb.key.motion == Mpeg2Motion::FramePrediction) {
      vec(v0, mx, my);
      predict_block(ref.p[plane], -1, x0, int32_t(mb.mby * h), mx, my, w, h, out, w, 0, 1);
      return;
    }
    for (uint32_t f = 0; f < 2; ++f) {
      const uint32_t i = f ? v1 : v0;
      vec(i, mx, my);
      predict_block(ref.p[plane], (mb.select >> i) & 1, x0, int32_t(mb.mby * h / 2), mx, my, w, h / 2, out, w, f, 2);
    }
    return;
  }
  const int parity = mb.structure == 2 ? 1 : 0;
  auto source = [&](uint32_t i) -> const Frame& {
    const int f = (mb.select >> i) & 1;
    if (!backward && mb.second_field && mb.picture_type == 2 && f != parity) {
      ++g_same_frame;
      return *refs.current;
    }
    return ref;
  };
  if (mb.key.motion == Mpeg2Motion::FieldPrediction) {
    vec(v0, mx, my);
    predict_block(source(v0).p[plane], (mb.select >> v0) & 1, x0, int32_t(mb.mby * h), mx, my, w, h, out, w, 0, 1);
    return;
  }
  for (uint32_t half = 0; half < 2; ++half) {
    const uint32_t i = half ? v1 : v0;
    vec(i, mx, my);
    predict_block(source(i).p[plane], (mb.select >> i) & 1, x0, int32_t(mb.mby * h + half * h / 2), mx, my, w, h / 2, out, w,
                  half * h / 2, 1);
  }
}

// The expected destination after the macroblock, and which samples may differ by one.
void reference(const Mb& mb, const Refs& refs, Frame& expect, std::vector<bool> (&loose)[3]) {
  const Residual res = residual(mb);
  for (uint32_t plane = 0; plane < 3; ++plane) {
    const bool chroma = plane != 0;
    const uint32_t w = chroma ? 8 : 16;
    std::vector<int32_t> pred(w * w, 0), q(w * w, 0);
    switch (mb.key.prediction) {
      case Mpeg2Prediction::Intra: break;
      case Mpeg2Prediction::Forward: predict_plane(mb, refs, plane, false, pred); break;
      case Mpeg2Prediction::Backward: predict_plane(mb, refs, plane, true, pred); break;
      case Mpeg2Prediction::Bidirectional:
        predict_plane(mb, refs, plane, false, pred);
        predict_plane(mb, refs, plane, true, q);
        for (uint32_t i = 0; i < w * w; ++i) pred[i] = (pred[i] + q[i] + 1) >> 1;
        break;
    }
    Plane& out = expect.p[plane];
    for (uint32_t y = 0; y < w; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        uint32_t block, row;
        if (chroma) {
          block = 3 + plane;
          row = y;
        } else if (mb.key.field_dct) {
          block = (y & 1) * 2 + x / 8;
          row = y / 2;
        } else {
          block = (y / 8) * 2 + x / 8;
          row = y % 8;
        }
        int32_t v = pred[y * w + x] + res.v[block][row * 8 + (x % 8)];
        g_saturated += v < 0 || v > 255;
        v = v < 0 ? 0 : (v > 255 ? 255 : v);
        const uint32_t fy = mb.key.picture == Mpeg2Picture::Frame ? mb.mby * w + y : 2 * (mb.mby * w + y) + (mb.structure == 2 ? 1u : 0u);
        const uint32_t fx = mb.mbx * w + x;
        out.px[fy * out.width + fx] = uint8_t(v);
        if (res.ambiguous[block][row * 8 + (x % 8)]) {
          loose[plane][fy * out.width + fx] = true;
          ++g_ambiguous;
        }
      }
  }
}

// --- Running a kernel -------------------------------------------------------------------------------------------------------------

struct Built {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k{arena};
  std::vector<Placed> code;
};

bool build(Group group, const Mpeg2KernelKey& key, Built& b) {
  if (build_mpeg2_kernel(b.arena, group, key, b.k) != KernelStatus::Ok) return false;
  const e::DeviceTraits d = eu_device(group);
  return fake_intel_gen4_eu::decode_program(d, b.k.code.qwords.view().data(), b.k.code.qwords.count(), b.code);
}

uint32_t mv_dword(const int16_t (&v)[2]) { return (uint32_t(uint16_t(v[1])) << 16) | uint16_t(v[0]); }

bool run_mb(Group group, const Built& b, const Mb& mb, Frame& dest, Frame& fwd, Frame& bwd, const char** why) {
  MediaThread th(eu_generation(group));
  auto& m = th.t.m;
  m.set_dword(0, 2, 0x1240);
  m.set_dword(0, 4, 0x80);
  m.set_dword(0, 5, 0x37);
  uint8_t constants[kMpeg2ConstantBytes];
  if (build_mpeg2_constants(mb.intra_w, mb.non_intra_w, mb.qtype, ArrayView<uint8_t>(constants)) != MemStatus::Ok) return false;
  memcpy(&m.grf[32], constants, sizeof(constants));
  const uint32_t p = 1 + kMpeg2ConstantRegisters;
  const bool intra = mb.key.prediction == Mpeg2Prediction::Intra;
  const bool bwd_flag = mb.key.prediction == Mpeg2Prediction::Backward || mb.key.prediction == Mpeg2Prediction::Bidirectional;
  const bool fwd_flag = mb.key.prediction == Mpeg2Prediction::Forward || mb.key.prediction == Mpeg2Prediction::Bidirectional;
  const uint32_t motion_type = mb.key.motion == Mpeg2Motion::FramePrediction ? 2u : 1u;
  m.set_dword(p, 0, (uint32_t(mb.select) << 28) | (uint32_t(mb.second_field) << 27) | (motion_type << 24) |
                        (uint32_t(mb.key.field_dct) << 21) | (uint32_t(bwd_flag) << 18) | (uint32_t(fwd_flag) << 17) |
                        (uint32_t(intra) << 16));
  m.set_dword(p, 2, (uint32_t(mb.picture_type) << 18) | (uint32_t(mb.structure) << 16) | (uint32_t(mb.dc_precision) << 13) |
                        (uint32_t(mb.no_mismatch) << 12) | (uint32_t(mb.cbp & 0x3F) << 6) | (uint32_t(mb.qtype) << 5) | mb.qcode);
  m.set_dword(p, 3, (mb.mby << 20) | (mb.mbx << 4));
  for (uint32_t i = 0; i < 4; ++i) m.set_dword(p, 4 + i, mv_dword(mb.mv[i]));
  uint32_t reg = p + 1;
  for (uint32_t blk = 0; blk < 6; ++blk) {
    if (!intra && !((mb.cbp >> (5 - blk)) & 1u)) continue;
    memcpy(&m.grf[reg * 32], mb.qf[blk], 128);
    reg += 4;
  }
  // Unused registers hold garbage, so that a kernel relying on zeroes fails.
  for (uint32_t r = reg; r < 128; ++r)
    for (uint32_t d = 0; d < 8; ++d) m.set_dword(r, d, 0xDEADBEEFu ^ (r * 8 + d));
  th.surfaces[kMpeg2DestinationY] = &dest.p[0];
  th.surfaces[kMpeg2DestinationY + 1] = &dest.p[1];
  th.surfaces[kMpeg2DestinationY + 2] = &dest.p[2];
  for (uint32_t i = 0; i < 3; ++i) {
    th.surfaces[kMpeg2ForwardY + i] = &fwd.p[i];
    th.surfaces[kMpeg2BackwardY + i] = &bwd.p[i];
  }
  const bool ran = th.run(b.code);
  *why = th.error;
  if (!ran) return false;
  if (th.writes != 3) {
    *why = "the kernel did not write three blocks";
    return false;
  }
  if (mb.key.picture == Mpeg2Picture::Field && th.field_writes != 3) {
    *why = "a field picture's blocks not written to field rows";
    return false;
  }
  return true;
}

uint32_t compare(const Frame& got, const Frame& expect, const std::vector<bool> (&loose)[3]) {
  uint32_t bad = 0;
  for (uint32_t plane = 0; plane < 3; ++plane)
    for (size_t i = 0; i < got.p[plane].px.size(); ++i) {
      const int32_t a = got.p[plane].px[i], b = expect.p[plane].px[i];
      const int32_t d = a > b ? a - b : b - a;
      if (d > (loose[plane][i] ? 1 : 0)) {
        if (bad < 4)
          printf("    plane %u sample (%zu, %zu): got %d expected %d\n", plane, i % got.p[plane].width, i / got.p[plane].width, a, b);
        ++bad;
      }
    }
  return bad;
}

void random_matrix(uint8_t (&w)[64]) {
  for (uint8_t& v : w) v = uint8_t(rnd_range(1, 255));
}

void random_levels(Mb& mb, bool intra) {
  memset(mb.qf, 0, sizeof(mb.qf));
  for (uint32_t b = 0; b < 6; ++b) {
    const uint32_t count = uint32_t(rnd_range(0, 10));
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t at = uint32_t(rnd_range(0, 63));
      mb.qf[b][at] = int16_t(rnd_range(-40, 40));
    }
    if (rnd() % 8 == 0) mb.qf[b][uint32_t(rnd_range(1, 63))] = int16_t(rnd_range(-2047, 2047));   // saturates
    if (intra) mb.qf[b][0] = int16_t(rnd_range(0, (256 << mb.dc_precision) - 1));
  }
}

// A macroblock for `key` with random parameters the key allows.
Mb random_mb(const Mpeg2KernelKey& key) {
  Mb mb;
  mb.key = key;
  const bool intra = key.prediction == Mpeg2Prediction::Intra;
  mb.qtype = rnd() & 1;
  mb.qcode = uint8_t(rnd_range(1, 31));
  mb.dc_precision = uint8_t(rnd_range(0, 3));
  mb.no_mismatch = rnd() % 4 == 0;
  mb.cbp = intra ? 0x3F : uint8_t(rnd() & 0x3F);
  for (uint32_t b = 0; b < 6; ++b) g_uncoded += !intra && !((mb.cbp >> (5 - b)) & 1u);
  random_matrix(mb.intra_w);
  random_matrix(mb.non_intra_w);
  random_levels(mb, intra);
  for (auto& v : mb.mv) {
    v[0] = int16_t(rnd_range(-14, 14));
    v[1] = int16_t(rnd_range(-14, 14));
  }
  mb.select = uint8_t(rnd() & 15);
  mb.mbx = uint32_t(rnd_range(0, kMbW - 1));
  if (key.picture == Mpeg2Picture::Frame) {
    mb.structure = 3;
    mb.mby = uint32_t(rnd_range(0, kMbH - 1));
    mb.picture_type = key.prediction == Mpeg2Prediction::Forward ? 2 : 3;
  } else {
    mb.structure = uint8_t(rnd_range(1, 2));
    mb.mby = uint32_t(rnd_range(0, kMbH / 2 - 1));
    mb.second_field = rnd() & 1;
    mb.picture_type = key.prediction == Mpeg2Prediction::Forward ? 2 : (intra ? uint8_t(rnd_range(1, 2)) : 3);
    if (key.prediction == Mpeg2Prediction::Bidirectional && rnd() % 3 == 0) mb.picture_type = 2;   // dual prime in a P picture
  }
  if (intra) mb.picture_type = 1;
  return mb;
}

bool run_case(Group group, const Built& b, const Mb& mb, const char* name) {
  Frame fwd, bwd, dest;
  fwd.randomise();
  bwd.randomise();
  dest.randomise();
  Frame expect = dest;
  const Frame before = dest;
  std::vector<bool> loose[3];
  for (uint32_t i = 0; i < 3; ++i) loose[i].assign(dest.p[i].px.size(), false);
  const Refs refs{&fwd, &bwd, &before};
  reference(mb, refs, expect, loose);
  const char* why = nullptr;
  ++g_runs;
  if (!run_mb(group, b, mb, dest, fwd, bwd, &why)) {
    printf("  [%s %s] %s\n", gname(group), name, why ? why : "?");
    return false;
  }
  const uint32_t bad = compare(dest, expect, loose);
  if (bad) printf("  [%s %s] %u samples differ (mb %u,%u cbp %02x)\n", gname(group), name, bad, mb.mbx, mb.mby, mb.cbp);
  return bad == 0;
}

// --- Tests ----------------------------------------------------------------------------------------------------------------------

void test_selectors() {
  Mpeg2KernelKey k;
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 0, &k) && k.prediction == Mpeg2Prediction::Intra && !k.field_dct);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 1, &k) && k.prediction == Mpeg2Prediction::Forward && k.motion == Mpeg2Motion::FramePrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 2, &k) && k.prediction == Mpeg2Prediction::Forward && k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 3, &k) && k.prediction == Mpeg2Prediction::Bidirectional &&
        k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 4, &k) && k.prediction == Mpeg2Prediction::Backward && k.motion == Mpeg2Motion::FramePrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 5, &k) && k.prediction == Mpeg2Prediction::Backward && k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 6, &k) && k.prediction == Mpeg2Prediction::Bidirectional &&
        k.motion == Mpeg2Motion::FramePrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 7, &k) && k.prediction == Mpeg2Prediction::Bidirectional &&
        k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 9, &k) && k.prediction == Mpeg2Prediction::Forward && k.field_dct);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, 15, &k) && k.field_dct && k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(!mpeg2_selector_key(Mpeg2Picture::Frame, 16, &k));
  CHECK(mpeg2_selector_key(Mpeg2Picture::Field, 0, &k) && k.prediction == Mpeg2Prediction::Intra && k.picture == Mpeg2Picture::Field);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Field, 1, &k) && k.motion == Mpeg2Motion::FieldPrediction);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Field, 2, &k) && k.motion == Mpeg2Motion::Prediction16x8 && k.prediction == Mpeg2Prediction::Forward);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Field, 3, &k) && k.motion == Mpeg2Motion::FieldPrediction &&
        k.prediction == Mpeg2Prediction::Bidirectional);
  CHECK(mpeg2_selector_key(Mpeg2Picture::Field, 7, &k) && k.motion == Mpeg2Motion::Prediction16x8 &&
        k.prediction == Mpeg2Prediction::Bidirectional);
  CHECK(!mpeg2_selector_key(Mpeg2Picture::Field, 8, &k));
  for (uint32_t s = 0; s < kMpeg2FrameSelectors; ++s) CHECK(mpeg2_selector_key(Mpeg2Picture::Frame, s, &k) && mpeg2_key_valid(k));
  for (uint32_t s = 0; s < kMpeg2FieldSelectors; ++s) CHECK(mpeg2_selector_key(Mpeg2Picture::Field, s, &k) && mpeg2_key_valid(k));
}

void test_constants() {
  uint8_t intra[64], non[64];
  for (uint32_t i = 0; i < 64; ++i) {
    intra[i] = uint8_t(8 + i);
    non[i] = uint8_t(16 + i);
  }
  uint8_t out[kMpeg2ConstantBytes];
  CHECK(build_mpeg2_constants(intra, non, false, ArrayView<uint8_t>(out)) == MemStatus::Ok);
  CHECK(out[0] == 8 && out[63] == 71 && out[64] == 16 && out[127] == 79);
  CHECK(out[128] == 0 && out[129] == 2 && out[128 + 31] == 62);
  CHECK(build_mpeg2_constants(intra, non, true, ArrayView<uint8_t>(out)) == MemStatus::Ok);
  CHECK(out[129] == 1 && out[128 + 9] == 10 && out[128 + 17] == 28 && out[128 + 25] == 64 && out[128 + 31] == 112);
  CHECK(build_mpeg2_constants(intra, non, false, ArrayView<uint8_t>(out, kMpeg2ConstantBytes - 1)) == MemStatus::BadArgument);
  intra[5] = 0;
  CHECK(build_mpeg2_constants(intra, non, false, ArrayView<uint8_t>(out)) == MemStatus::BadArgument);
  intra[5] = 1;
  non[63] = 0;
  CHECK(build_mpeg2_constants(intra, non, false, ArrayView<uint8_t>(out)) == MemStatus::BadArgument);
  CHECK(mpeg2_quantiser_scale(false, 0) == 0 && mpeg2_quantiser_scale(true, 0) == 0 && mpeg2_quantiser_scale(false, 32) == 0);
  CHECK(mpeg2_quantiser_scale(false, 31) == 62 && mpeg2_quantiser_scale(true, 8) == 8 && mpeg2_quantiser_scale(true, 16) == 24 && mpeg2_quantiser_scale(true, 15) == 22);
}

void test_refusals() {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  Mpeg2KernelKey key;
  CHECK(build_mpeg2_kernel(arena, Group::I965G, key, k) == KernelStatus::Unsupported);
  key.picture = Mpeg2Picture::Field;
  key.field_dct = true;
  CHECK(build_mpeg2_kernel(arena, Group::G45, key, k) == KernelStatus::BadArgument);
  key = Mpeg2KernelKey{};
  key.motion = Mpeg2Motion::FieldPrediction;   // intra with a motion type
  CHECK(build_mpeg2_kernel(arena, Group::G45, key, k) == KernelStatus::BadArgument);
  key.prediction = Mpeg2Prediction::Forward;
  key.motion = Mpeg2Motion::Prediction16x8;    // 16x8 in a frame picture
  CHECK(build_mpeg2_kernel(arena, Group::Ironlake, key, k) == KernelStatus::BadArgument);
  key.picture = Mpeg2Picture::Field;
  key.motion = Mpeg2Motion::FramePrediction;   // frame prediction in a field picture
  CHECK(build_mpeg2_kernel(arena, Group::Ironlake, key, k) == KernelStatus::BadArgument);
  key.motion = Mpeg2Motion::Prediction16x8;
  CHECK(build_mpeg2_kernel(arena, Group::Ironlake, key, k) == KernelStatus::Ok);
  CHECK(k.grf_registers == kMpeg2KernelRegisters && k.code.bytes() % 16 == 0 && k.code.bytes() > 0);
}

// Every selector of both picture types, several random macroblocks each.
void test_all_kernels() {
  for (Group group : kGroups) {
    for (uint32_t pic = 0; pic < 2; ++pic) {
      const Mpeg2Picture picture = pic ? Mpeg2Picture::Field : Mpeg2Picture::Frame;
      const uint32_t selectors = pic ? kMpeg2FieldSelectors : kMpeg2FrameSelectors;
      for (uint32_t s = 0; s < selectors; ++s) {
        Mpeg2KernelKey key;
        CHECK(mpeg2_selector_key(picture, s, &key));
        Built b;
        const bool built = build(group, key, b);
        if (!built) printf("  [%s] %s selector %u did not build\n", gname(group), pic ? "field" : "frame", s);
        CHECK(built);
        if (!built) continue;
        char name[48];
        snprintf(name, sizeof(name), "%s selector %u", pic ? "field" : "frame", s);
        for (uint32_t i = 0; i < 4; ++i) CHECK(run_case(group, b, random_mb(key), name));
      }
    }
  }
}

// Intra DC alone: every sample is F[0][0] / 8 exactly (no rounding question), for each intra_dc_precision; mismatch control is then
// what decides F[7][7].
void test_intra_dc() {
  for (Group group : kGroups) {
    Mpeg2KernelKey key;
    Built b;
    CHECK(build(group, key, b));
    for (uint8_t prec = 0; prec < 4; ++prec) {
      Mb mb;
      mb.key = key;
      mb.dc_precision = prec;
      mb.qcode = 4;
      for (uint32_t i = 0; i < 64; ++i) mb.intra_w[i] = mb.non_intra_w[i] = 16;
      for (uint32_t blk = 0; blk < 6; ++blk) mb.qf[blk][0] = int16_t((100 + 10 * blk) << prec);
      CHECK(run_case(group, b, mb, "intra DC"));
      mb.no_mismatch = true;
      CHECK(run_case(group, b, mb, "intra DC without mismatch control"));
    }
  }
}

// Non-intra rounding toward zero and the sign term: one negative level at the DC position.
void test_non_intra_rounding() {
  for (Group group : kGroups) {
    Mpeg2KernelKey key;
    key.prediction = Mpeg2Prediction::Forward;
    Built b;
    CHECK(build(group, key, b));
    for (int16_t level : {int16_t(-1), int16_t(-3), int16_t(1), int16_t(5), int16_t(-2047), int16_t(2047)}) {
      Mb mb;
      mb.key = key;
      mb.cbp = 0x20;   // Y0 only
      mb.qcode = 3;
      for (uint32_t i = 0; i < 64; ++i) mb.intra_w[i] = mb.non_intra_w[i] = uint8_t(17 + i);
      mb.qf[0][0] = level;
      mb.qf[0][9] = int16_t(-level);
      mb.mv[0][0] = 3;
      mb.mv[0][1] = -5;
      CHECK(run_case(group, b, mb, "non-intra rounding"));
    }
  }
}

void test_out_of_memory() {
  bool done = false;
  Mpeg2KernelKey key;
  key.picture = Mpeg2Picture::Field;
  key.prediction = Mpeg2Prediction::Bidirectional;
  key.motion = Mpeg2Motion::Prediction16x8;
  for (uint32_t n = 0; n < 100000 && !done; ++n) {
    drivertest::DmaArena arena;
    const uint64_t before = arena.live_heap_allocations();
    KernelStatus s;
    {
      IntelGen4FfKernel k(arena);
      arena.fail_after(n);
      s = build_mpeg2_kernel(arena, Group::Ironlake, key, k);
      arena.clear_failures();
    }
    CHECK(s == KernelStatus::Ok || s == KernelStatus::OutOfMemory);
    CHECK(arena.live_heap_allocations() == before);
    done = s == KernelStatus::Ok;
  }
  CHECK(done);
}

}  // namespace

int main() {
  test_selectors();
  test_constants();
  test_refusals();
  test_intra_dc();
  test_non_intra_rounding();
  test_all_kernels();
  test_out_of_memory();
  // The cases must have exercised every half-sample case, mismatch control, skipped blocks, saturation and the current-frame fields.
  CHECK(g_half[0] && g_half[1] && g_half[2] && g_half[3]);
  CHECK(g_mismatch_effects > 0 && g_uncoded > 0 && g_saturated > 0 && g_same_frame > 0);
  printf("%u macroblocks, half-sample cases %u/%u/%u/%u, %u samples changed by mismatch control, %u near a rounding boundary, %u "
         "current-frame fields, %u saturated\n",
         g_runs, g_half[0], g_half[1], g_half[2], g_half[3], g_mismatch_effects, g_ambiguous, g_same_frame, g_saturated);
  if (g_failed) {
    printf("IntelGen4Mpeg2KernelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4Mpeg2KernelTest: all passed\n");
  return 0;
}
