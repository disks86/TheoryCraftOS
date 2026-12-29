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

// A model of the Sandy Bridge MFX engine's PAK (docs/Hardware/Intel/Gen6SandyBridge.Video.md 5.2 to 5.5) on top of FakeIntelGen6Mfx: it
// walks the first-level batch (checking the 5.2 order and every address it names), jumps to the second-level slice batch and runs it
// as the PAK would:
//  - MFC_AVC_INSERT_OBJECT: the valid bits go into the bitstream, with emulation prevention after the exempt leading bytes when asked;
//  - MFC_AVC_PAK_OBJECT: the macroblock is coded as the record says (Intra16x16 with the record's luma mode, chroma DC, the object's
//    QP): the source is read from the Y-tiled source surface, predicted from the model's own reconstruction (neighbours of the same
//    slice only), transformed, quantized and written as CAVLC slice data (ITU-T H.264 7.3.5, 9.2), and the reconstruction (before
//    the in-loop filter: the model does not deblock) is written into the reconstructed surface;
//  - the tail object ends the slice: rbsp_slice_trailing_bits, then the tail's zero bytes;
//  - MI_STORE_REGISTER_MEM of the 5.5 registers writes the counts of the frame (bytes and bits of the frame and of the last slice).
// The slices of a picture are appended one after the other from the PAK-BSE start (every slice state names offset 0).
//
// CABAC is not modelled: with `headers_only` the model writes the inserted headers and no slice data (for tests of the commands of a
// CABAC stream); otherwise a CABAC picture is a problem. Knobs inject what a real engine could report: a QP suggestion, a frame size
// that makes no sense, a bitstream that does not start with a start code.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeIntelGen6Mfx.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Encode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6VideoDecode.hpp"
#include "Hardware/VideoCodec/Software/H264Core.hpp"

namespace hardware::h264 {
#include "Hardware/VideoCodec/Software/H264Tables.inc"
}

namespace drivertest {

class FakeIntelGen6Pak {
 public:
  explicit FakeIntelGen6Pak(FakeIntelGen6Mfx& engine) : engine_(engine) {
    engine_.on_batch = [this](const std::vector<uint32_t>& w) { run(w); };
  }
  ~FakeIntelGen6Pak() { engine_.on_batch = nullptr; }
  FakeIntelGen6Pak(const FakeIntelGen6Pak&) = delete;
  FakeIntelGen6Pak& operator=(const FakeIntelGen6Pak&) = delete;

  // Knobs.
  bool headers_only = false;
  int32_t suggest_qp = 0;              // MFC_IMAGE_STATUS_CONTROL bits 23:16
  int64_t frame_bytes_override = -1;   // the frame byte count reported instead of the real one
  bool break_start_code = false;       // the first byte written is 0xFF

  // What the last picture was.
  struct Slice {
    uint32_t first_mb = 0, mbs = 0, qp = 0, idc = 0, inserts = 0;
    bool last = false, emulation = false;
  };
  std::vector<Slice> slices;
  std::vector<uint32_t> first_level_opcodes;   // header >> 16 of each command of the first-level batch
  std::vector<uint32_t> mb_qps;
  uint32_t width_mbs = 0, height_mbs = 0, pitch = 0, chroma_row = 0;
  bool cabac = false;
  uint64_t pictures = 0, macroblocks = 0, nonzero_blocks = 0;
  uint64_t source = 0, reconstructed = 0;
  std::vector<uint8_t> recon_y, recon_c;   // the model's reconstruction (luma, interleaved chroma), linear

 private:
  // ------------------------------------------------------------ the bitstream
  struct Out {
    std::vector<uint8_t> bytes;
    uint32_t acc = 0, count = 0;
    uint32_t zeros = 0;
    bool escape = false;
    uint32_t skip = 0;     // leading bytes exempt from emulation prevention
    uint64_t bits = 0;     // bits written (before emulation bytes)
    void byte(uint8_t b) {
      if (skip > 0) {
        --skip;
      } else if (escape && zeros >= 2 && b <= 3) {
        bytes.push_back(3);
        zeros = 0;
      }
      bytes.push_back(b);
      zeros = b == 0 ? zeros + 1 : 0;
    }
    void bit(uint32_t b) {
      acc = (acc << 1) | (b & 1u);
      ++bits;
      if (++count == 8) {
        byte(static_cast<uint8_t>(acc));
        acc = count = 0;
      }
    }
    void put(uint32_t value, uint32_t n) {
      for (uint32_t i = n; i-- > 0;) bit(value >> i);
    }
    void ue(uint32_t v) {
      const uint64_t x = uint64_t{v} + 1u;
      uint32_t len = 0;
      while ((x >> (len + 1)) != 0) ++len;
      put(0, len);
      for (uint32_t i = len + 1; i-- > 0;) bit(static_cast<uint32_t>(x >> i));
    }
    void se(int32_t v) { ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * v)); }
    bool aligned() const { return count == 0; }
  };

  static void vlc(Out& o, const hardware::h264::VlcEntry* table, int n, int sym, FakeIntelGen6Mfx& engine) {
    for (int i = 0; i < n; ++i) {
      if (table[i].sym == sym) {
        o.put(table[i].code, table[i].len);
        return;
      }
    }
    engine.problem("no VLC code for symbol " + std::to_string(sym));
  }

  // 9.2: one residual block, `coeffs` in scan order, `max` coefficients; nC -1 for chroma DC. Returns TotalCoeff.
  int residual(Out& o, const int* coeffs, int max, int nc) {
    using namespace hardware::h264;
    int levels[16], runs[16];
    int tc = 0, total_zeros = 0, last = -1;
    for (int i = max - 1; i >= 0; --i) {
      if (coeffs[i] != 0) {
        if (last < 0) last = i;
        levels[tc] = coeffs[i];
        // zeros before this coefficient down to the previous non-zero one
        int run = 0;
        for (int j = i - 1; j >= 0 && coeffs[j] == 0; --j) ++run;
        runs[tc] = run;
        ++tc;
      }
    }
    if (last >= 0) {
      for (int i = 0; i < last; ++i) total_zeros += coeffs[i] == 0;
    }
    int t1 = 0;
    while (t1 < tc && t1 < 3 && (levels[t1] == 1 || levels[t1] == -1)) ++t1;
    const int sym = tc * 4 + t1;
    if (nc == -1) vlc(o, kCoeffTokenChromaDc, 14, sym, engine_);
    else if (nc < 2) vlc(o, kCoeffToken0, 62, sym, engine_);
    else if (nc < 4) vlc(o, kCoeffToken1, 62, sym, engine_);
    else if (nc < 8) vlc(o, kCoeffToken2, 62, sym, engine_);
    else vlc(o, kCoeffToken3, 62, sym, engine_);
    if (tc == 0) return 0;
    for (int i = 0; i < t1; ++i) o.bit(levels[i] < 0 ? 1u : 0u);
    int sl = (tc > 10 && t1 < 3) ? 1 : 0;
    for (int i = t1; i < tc; ++i) {
      const int level = levels[i];
      int code = level > 0 ? 2 * level - 2 : -2 * level - 1;
      if (i == t1 && t1 < 3) code -= 2;
      level_code(o, code, sl);
      if (sl == 0) sl = 1;
      if (abs(level) > (3 << (sl - 1)) && sl < 6) ++sl;
    }
    if (tc < max) {
      if (max == 4) {
        static const VlcEntry* const kDc[3] = {kTotalZerosChromaDc1, kTotalZerosChromaDc2, kTotalZerosChromaDc3};
        static const int kDcN[3] = {4, 3, 2};
        vlc(o, kDc[tc - 1], kDcN[tc - 1], total_zeros, engine_);
      } else {
        static const VlcEntry* const kTz[15] = {kTotalZeros1,  kTotalZeros2,  kTotalZeros3,  kTotalZeros4,  kTotalZeros5,
                                                kTotalZeros6,  kTotalZeros7,  kTotalZeros8,  kTotalZeros9,  kTotalZeros10,
                                                kTotalZeros11, kTotalZeros12, kTotalZeros13, kTotalZeros14, kTotalZeros15};
        static const int kTzN[15] = {16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2};
        vlc(o, kTz[tc - 1], kTzN[tc - 1], total_zeros, engine_);
      }
    }
    static const VlcEntry* const kRb[7] = {kRunBefore1, kRunBefore2, kRunBefore3, kRunBefore4, kRunBefore5, kRunBefore6, kRunBefore7};
    static const int kRbN[7] = {2, 3, 4, 5, 6, 7, 15};
    int zeros_left = total_zeros;
    for (int i = 0; i < tc - 1 && zeros_left > 0; ++i) {
      const int run = runs[i];
      const int t = zeros_left > 7 ? 6 : zeros_left - 1;
      vlc(o, kRb[t], kRbN[t], run, engine_);
      zeros_left -= run;
    }
    return tc;
  }

  // 9.2.2.1 read backwards: level_prefix and level_suffix for levelCode `code` at suffixLength `sl`.
  void level_code(Out& o, int code, int sl) {
    auto write = [&](int prefix, uint32_t suffix, int size) {
      o.put(0, static_cast<uint32_t>(prefix));
      o.bit(1);
      if (size > 0) o.put(suffix, static_cast<uint32_t>(size));
    };
    if (sl == 0) {
      if (code < 14) return write(code, 0, 0);
      if (code < 30) return write(14, static_cast<uint32_t>(code - 14), 4);
    } else if ((code >> sl) < 15) {
      return write(code >> sl, static_cast<uint32_t>(code & ((1 << sl) - 1)), sl);
    }
    for (int prefix = 15; prefix < 28; ++prefix) {
      int base = (15 << sl) + (sl == 0 ? 15 : 0);
      if (prefix >= 16) base += (1 << (prefix - 3)) - 4096;
      const int size = prefix - 3;
      if (code >= base && code - base < (1 << size)) return write(prefix, static_cast<uint32_t>(code - base), size);
    }
    engine_.problem("level beyond every escape");
  }

  // ------------------------------------------------------------ transforms (8.5)
  static constexpr int kMf[6][3] = {{13107, 5243, 8066}, {11916, 4660, 7490}, {10082, 4194, 6554},
                                    {9362, 3647, 5825},  {8192, 3355, 5243},  {7282, 2893, 4559}};
  static constexpr int kV[6][3] = {{10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23}};
  static int pos_class(int r) {
    const int x = r & 3, y = r >> 2;
    return ((x & 1) == 0 && (y & 1) == 0) ? 0 : ((x & 1) == 1 && (y & 1) == 1) ? 1 : 2;
  }
  static void forward4(const int* in, int* out) {   // raster in, raster out
    int t[16];
    for (int y = 0; y < 4; ++y) {
      const int* p = in + 4 * y;
      const int s03 = p[0] + p[3], d03 = p[0] - p[3], s12 = p[1] + p[2], d12 = p[1] - p[2];
      t[4 * y + 0] = s03 + s12;
      t[4 * y + 1] = 2 * d03 + d12;
      t[4 * y + 2] = s03 - s12;
      t[4 * y + 3] = d03 - 2 * d12;
    }
    for (int x = 0; x < 4; ++x) {
      const int s03 = t[x] + t[12 + x], d03 = t[x] - t[12 + x], s12 = t[4 + x] + t[8 + x], d12 = t[4 + x] - t[8 + x];
      out[x] = s03 + s12;
      out[4 + x] = 2 * d03 + d12;
      out[8 + x] = s03 - s12;
      out[12 + x] = d03 - 2 * d12;
    }
  }
  static void inverse4(const int* d, int* r) {   // 8.5.12.2, raster
    int f[16];
    for (int y = 0; y < 4; ++y) {
      const int* p = d + 4 * y;
      const int e = p[0] + p[2], g = p[0] - p[2], h = (p[1] >> 1) - p[3], k = p[1] + (p[3] >> 1);
      f[4 * y + 0] = e + k;
      f[4 * y + 1] = g + h;
      f[4 * y + 2] = g - h;
      f[4 * y + 3] = e - k;
    }
    for (int x = 0; x < 4; ++x) {
      const int e = f[x] + f[8 + x], g = f[x] - f[8 + x], h = (f[4 + x] >> 1) - f[12 + x], k = f[4 + x] + (f[12 + x] >> 1);
      r[x] = (e + k + 32) >> 6;
      r[4 + x] = (g + h + 32) >> 6;
      r[8 + x] = (g - h + 32) >> 6;
      r[12 + x] = (e - k + 32) >> 6;
    }
  }
  static void hadamard4(const int* in, int* out) {
    int t[16];
    for (int y = 0; y < 4; ++y) {
      const int* p = in + 4 * y;
      const int a = p[0] + p[1], b = p[0] - p[1], c = p[2] + p[3], d = p[2] - p[3];
      t[4 * y + 0] = a + c;   // (1, 1, 1, 1)
      t[4 * y + 1] = a - c;   // (1, 1, -1, -1)
      t[4 * y + 2] = b - d;   // (1, -1, -1, 1)
      t[4 * y + 3] = b + d;   // (1, -1, 1, -1)
    }
    for (int x = 0; x < 4; ++x) {
      const int a = t[x] + t[4 + x], b = t[x] - t[4 + x], c = t[8 + x] + t[12 + x], d = t[8 + x] - t[12 + x];
      out[x] = a + c;
      out[4 + x] = a - c;
      out[8 + x] = b - d;
      out[12 + x] = b + d;
    }
  }
  static int quant(int w, int mf, int qbits, int f) {
    const int a = abs(w);
    const int l = static_cast<int>((static_cast<int64_t>(a) * mf + f) >> qbits);
    return w < 0 ? -l : l;
  }
  static int dequant_ac(int c, int qp, int r) {
    const int ls = 16 * kV[qp % 6][pos_class(r)];
    return qp >= 24 ? c * ls * (1 << (qp / 6 - 4)) : (c * ls + (1 << (3 - qp / 6))) >> (4 - qp / 6);
  }
  static uint8_t clip(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

  // ------------------------------------------------------------ the picture
  struct MbCounts {
    bool coded = false;
    uint32_t slice = 0;
    uint8_t luma[16] = {};      // total coefficients per 4x4 block, raster in the macroblock
    uint8_t chroma[2][4] = {};
  };

  uint8_t& ry(uint32_t x, uint32_t y) { return recon_y[size_t{y} * width_mbs * 16 + x]; }
  uint8_t& rc(uint32_t plane, uint32_t x, uint32_t y) { return recon_c[size_t{y} * width_mbs * 16 + 2 * x + plane]; }

  bool available(uint32_t mbx, uint32_t mby, int dx, int dy, uint32_t slice) const {
    const int x = static_cast<int>(mbx) + dx, y = static_cast<int>(mby) + dy;
    if (x < 0 || y < 0 || x >= static_cast<int>(width_mbs) || y >= static_cast<int>(height_mbs)) return false;
    const MbCounts& m = counts_[size_t(y) * width_mbs + size_t(x)];
    return m.coded && m.slice == slice;
  }

  // nC of luma block (bx, by) (raster 4x4 units in the macroblock) or of chroma block of `plane` (cb = 0, cr = 1, plane >= 0).
  int nc_of(uint32_t mbx, uint32_t mby, int bx, int by, int plane, uint32_t slice, const MbCounts& cur) const {
    const int span = plane < 0 ? 4 : 2;
    auto count = [&](int x, int y, bool* ok) -> int {
      int mx = static_cast<int>(mbx), my = static_cast<int>(mby);
      if (x < 0) { --mx; x += span; }
      if (y < 0) { --my; y += span; }
      const MbCounts* m = &cur;
      if (mx != static_cast<int>(mbx) || my != static_cast<int>(mby)) {
        if (!available(mbx, mby, mx - static_cast<int>(mbx), my - static_cast<int>(mby), slice)) {
          *ok = false;
          return 0;
        }
        m = &counts_[size_t(my) * width_mbs + size_t(mx)];
      }
      *ok = true;
      return plane < 0 ? m->luma[y * 4 + x] : m->chroma[plane][y * 2 + x];
    };
    bool a_ok = false, b_ok = false;
    const int na = count(bx - 1, by, &a_ok), nb = count(bx, by - 1, &b_ok);
    if (a_ok && b_ok) return (na + nb + 1) >> 1;
    if (a_ok) return na;
    if (b_ok) return nb;
    return 0;
  }

  void code_macroblock(Out& o, uint32_t mbx, uint32_t mby, uint32_t mode, uint32_t qp, int* prev_qp, uint32_t slice,
                       uint32_t availability_bits) {
    const bool left = available(mbx, mby, -1, 0, slice), top = available(mbx, mby, 0, -1, slice);
    const bool top_left = available(mbx, mby, -1, -1, slice);
    const bool top_right = available(mbx, mby, 1, -1, slice);
    const uint32_t expect = (left ? hardware::intel_gen6::kAvcAvailLeft : 0u) | (top ? hardware::intel_gen6::kAvcAvailTop : 0u) |
                            (top_right ? hardware::intel_gen6::kAvcAvailTopRight : 0u) |
                            (top_left ? hardware::intel_gen6::kAvcAvailTopLeft : 0u);
    if ((availability_bits & 0x7Cu) != expect) engine_.problem("record availability differs from the slice's neighbours");
    // Source samples.
    uint8_t src[256], srcc[2][64];
    ByteView src_surface = engine_.rest(source);
    for (uint32_t y = 0; y < 16; ++y) {
      if (!hardware::intel_gen6::read_y_tiled(src_surface, pitch, engine_.swizzle, mbx * 16, mby * 16 + y, ByteView(src + 16 * y, 16)))
        engine_.problem("source surface too small");
    }
    for (uint32_t y = 0; y < 8; ++y) {
      uint8_t pairs[16];
      if (!hardware::intel_gen6::read_y_tiled(src_surface, pitch, engine_.swizzle, mbx * 16, chroma_row + mby * 8 + y, ByteView(pairs, 16)))
        engine_.problem("source chroma too small");
      for (uint32_t x = 0; x < 8; ++x) {
        srcc[0][8 * y + x] = pairs[2 * x];
        srcc[1][8 * y + x] = pairs[2 * x + 1];
      }
    }
    // 8.3.3: the luma prediction from the reconstruction.
    const uint32_t x0 = mbx * 16, y0 = mby * 16;
    int pred[256];
    if ((mode == 0 && !top) || (mode == 1 && !left) || (mode == 3 && !(top && left && top_left)) || mode > 3) {
      engine_.problem("record mode needs a neighbour that is not available");
      mode = 2;
    }
    if (mode == 0) {
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) pred[16 * y + x] = ry(x0 + x, y0 - 1);
    } else if (mode == 1) {
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) pred[16 * y + x] = ry(x0 - 1, y0 + y);
    } else if (mode == 2) {
      int sum = 0, v = 128;
      if (top) for (int x = 0; x < 16; ++x) sum += ry(x0 + x, y0 - 1);
      if (left) for (int y = 0; y < 16; ++y) sum += ry(x0 - 1, y0 + y);
      if (top && left) v = (sum + 16) >> 5;
      else if (top || left) v = (sum + 8) >> 4;
      for (int& p : pred) p = v;
    } else {
      auto p = [&](int x, int y) -> int { return y < 0 ? ry(x0 + x, y0 - 1) : ry(x0 - 1, y0 + y); };   // x == -1 or y == -1
      int h = 0, v = 0;
      for (int i = 0; i < 8; ++i) {
        h += (i + 1) * (ry(x0 + 8 + i, y0 - 1) - (6 - i >= 0 ? ry(x0 + 6 - i, y0 - 1) : ry(x0 - 1, y0 - 1)));
        v += (i + 1) * (ry(x0 - 1, y0 + 8 + i) - (6 - i >= 0 ? ry(x0 - 1, y0 + 6 - i) : ry(x0 - 1, y0 - 1)));
      }
      const int a = 16 * (p(-1, 15) + p(15, -1));
      const int b = (5 * h + 32) >> 6, c = (5 * v + 32) >> 6;
      for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) pred[16 * y + x] = clip((a + b * (x - 7) + c * (y - 7) + 16) >> 5);
    }
    // Luma residual: the 16 blocks' transforms, their DCs through the Hadamard transform.
    const int qbits = 15 + static_cast<int>(qp) / 6, f = (1 << qbits) / 3;
    int ac[16][16], dc_in[16], dc_level[16];
    for (int b = 0; b < 16; ++b) {
      const int bx = b & 3, by = b >> 2;
      int diff[16], w[16];
      for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) diff[4 * y + x] = src[16 * (4 * by + y) + 4 * bx + x] - pred[16 * (4 * by + y) + 4 * bx + x];
      forward4(diff, w);
      dc_in[b] = w[0];
      for (int r = 0; r < 16; ++r) ac[b][r] = r == 0 ? 0 : quant(w[r], kMf[qp % 6][pos_class(r)], qbits, f);
    }
    int dc_t[16];
    hadamard4(dc_in, dc_t);
    for (int r = 0; r < 16; ++r) dc_level[r] = quant(dc_t[r] / 2, kMf[qp % 6][0], qbits + 1, 2 * f);
    bool any_ac = false;
    for (int b = 0; b < 16; ++b)
      for (int r = 1; r < 16; ++r) any_ac |= ac[b][r] != 0;
    // Chroma: DC prediction per 4x4 block (8.3.4), 2x2 DC transform.
    const uint32_t qpc = hardware::h264::kChromaQp[qp];
    const int cqbits = 15 + static_cast<int>(qpc) / 6, cf = (1 << cqbits) / 3;
    int cpred[2][64], cac[2][4][16], cdc[2][4];
    bool any_cdc = false, any_cac = false;
    const uint32_t cx0 = mbx * 8, cy0 = mby * 8;
    for (int pl = 0; pl < 2; ++pl) {
      int cw[4][16];
      for (int b = 0; b < 4; ++b) {
        const int xo = (b & 1) * 4, yo = (b >> 1) * 4;
        int st = 0, sl = 0;
        if (top) for (int i = 0; i < 4; ++i) st += rc(pl, cx0 + xo + i, cy0 - 1);
        if (left) for (int i = 0; i < 4; ++i) sl += rc(pl, cx0 - 1, cy0 + yo + i);
        int v = 128;
        if ((xo == 0 && yo == 0) || (xo > 0 && yo > 0)) {
          v = (top && left) ? (st + sl + 4) >> 3 : left ? (sl + 2) >> 2 : top ? (st + 2) >> 2 : 128;
        } else if (xo > 0) {
          v = top ? (st + 2) >> 2 : left ? (sl + 2) >> 2 : 128;
        } else {
          v = left ? (sl + 2) >> 2 : top ? (st + 2) >> 2 : 128;
        }
        int diff[16];
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) {
            cpred[pl][8 * (yo + y) + xo + x] = v;
            diff[4 * y + x] = srcc[pl][8 * (yo + y) + xo + x] - v;
          }
        forward4(diff, cw[b]);
        for (int r = 0; r < 16; ++r) {
          cac[pl][b][r] = r == 0 ? 0 : quant(cw[b][r], kMf[qpc % 6][pos_class(r)], cqbits, cf);
          any_cac |= cac[pl][b][r] != 0;
        }
      }
      const int d0 = cw[0][0], d1 = cw[1][0], d2 = cw[2][0], d3 = cw[3][0];
      const int t[4] = {d0 + d1 + d2 + d3, d0 - d1 + d2 - d3, d0 + d1 - d2 - d3, d0 - d1 - d2 + d3};
      for (int i = 0; i < 4; ++i) {
        cdc[pl][i] = quant(t[i], kMf[qpc % 6][0], cqbits + 1, 2 * cf);
        any_cdc |= cdc[pl][i] != 0;
      }
    }
    const uint32_t cbp_chroma = any_cac ? 2u : any_cdc ? 1u : 0u;
    // The syntax (7.3.5): mb_type, intra_chroma_pred_mode (DC), mb_qp_delta, the residual.
    o.ue(1u + mode + 4u * cbp_chroma + (any_ac ? 12u : 0u));
    o.ue(0);
    o.se(static_cast<int32_t>(qp) - *prev_qp);
    *prev_qp = static_cast<int>(qp);
    MbCounts& cur = counts_[size_t{mby} * width_mbs + mbx];
    cur = MbCounts();
    cur.slice = slice;
    const uint8_t* zz = hardware::h264::kZigzag4x4;
    {
      int scan[16];
      for (int i = 0; i < 16; ++i) scan[i] = dc_level[zz[i]];
      (void)residual(o, scan, 16, nc_of(mbx, mby, 0, 0, -1, slice, cur));
    }
    if (any_ac) {
      for (int blk = 0; blk < 16; ++blk) {
        const int bx = ((blk >> 2) & 1) * 2 + (blk & 1), by = ((blk >> 2) >> 1) * 2 + ((blk >> 1) & 1);
        const int b = by * 4 + bx;
        int scan[15];
        for (int i = 1; i < 16; ++i) scan[i - 1] = ac[b][zz[i]];
        const int nc = nc_of(mbx, mby, bx, by, -1, slice, cur);
        cur.luma[b] = static_cast<uint8_t>(residual(o, scan, 15, nc));
        nonzero_blocks += cur.luma[b] != 0;
      }
    } else {
      for (int b = 0; b < 16; ++b)
        for (int r = 1; r < 16; ++r) ac[b][r] = 0;
    }
    if (cbp_chroma != 0) {
      for (int pl = 0; pl < 2; ++pl) (void)residual(o, cdc[pl], 4, -1);
    }
    if (cbp_chroma == 2) {
      for (int pl = 0; pl < 2; ++pl)
        for (int b = 0; b < 4; ++b) {
          int scan[15];
          for (int i = 1; i < 16; ++i) scan[i - 1] = cac[pl][b][zz[i]];
          const int nc = nc_of(mbx, mby, b & 1, b >> 1, pl, slice, cur);
          cur.chroma[pl][b] = static_cast<uint8_t>(residual(o, scan, 15, nc));
        }
    } else {
      for (int pl = 0; pl < 2; ++pl)
        for (int b = 0; b < 4; ++b)
          for (int r = 1; r < 16; ++r) cac[pl][b][r] = 0;
    }
    if (cbp_chroma == 0) {
      for (int pl = 0; pl < 2; ++pl)
        for (int i = 0; i < 4; ++i) cdc[pl][i] = 0;
    }
    cur.coded = true;
    // The reconstruction as a decoder makes it (8.5.2, 8.5.11, 8.5.12).
    int dcy[16];
    hadamard4(dc_level, dcy);
    const int ls0 = 16 * kV[qp % 6][0];
    for (int& v : dcy) v = qp >= 36 ? v * ls0 * (1 << (qp / 6 - 6)) : (v * ls0 + (1 << (5 - qp / 6))) >> (6 - qp / 6);
    for (int b = 0; b < 16; ++b) {
      const int bx = b & 3, by = b >> 2;
      int d[16], r[16];
      for (int i = 0; i < 16; ++i) d[i] = i == 0 ? dcy[b] : dequant_ac(ac[b][i], static_cast<int>(qp), i);
      inverse4(d, r);
      for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) ry(x0 + 4 * bx + x, y0 + 4 * by + y) = clip(pred[16 * (4 * by + y) + 4 * bx + x] + r[4 * y + x]);
    }
    const int cls0 = 16 * kV[qpc % 6][0];
    for (int pl = 0; pl < 2; ++pl) {
      const int c0 = cdc[pl][0], c1 = cdc[pl][1], c2 = cdc[pl][2], c3 = cdc[pl][3];
      const int fdc[4] = {c0 + c1 + c2 + c3, c0 - c1 + c2 - c3, c0 + c1 - c2 - c3, c0 - c1 - c2 + c3};
      for (int b = 0; b < 4; ++b) {
        const int xo = (b & 1) * 4, yo = (b >> 1) * 4;
        int d[16], r[16];
        for (int i = 0; i < 16; ++i)
          d[i] = i == 0 ? (fdc[b] * cls0 * (1 << (qpc / 6))) >> 5 : dequant_ac(cac[pl][b][i], static_cast<int>(qpc), i);
        inverse4(d, r);
        for (int y = 0; y < 4; ++y)
          for (int x = 0; x < 4; ++x) rc(pl, cx0 + xo + x, cy0 + yo + y) = clip(cpred[pl][8 * (yo + y) + xo + x] + r[4 * y + x]);
      }
    }
    ++macroblocks;
  }

  // ------------------------------------------------------------ the batches
  struct Walk {
    const uint32_t* w;
    size_t n;
    size_t at = 0;
  };

  void write_reconstruction() {
    ByteView surface = engine_.rest(reconstructed);
    const uint32_t pw = width_mbs * 16;
    for (uint32_t y = 0; y < height_mbs * 16; ++y)
      if (!hardware::intel_gen6::write_y_tiled(surface, pitch, engine_.swizzle, 0, y, ConstByteView(&recon_y[size_t{y} * pw], pw)))
        engine_.problem("reconstructed surface too small");
    for (uint32_t y = 0; y < height_mbs * 8; ++y)
      if (!hardware::intel_gen6::write_y_tiled(surface, pitch, engine_.swizzle, 0, chroma_row + y, ConstByteView(&recon_c[size_t{y} * pw], pw)))
        engine_.problem("reconstructed chroma too small");
  }

 public:
  void run(const std::vector<uint32_t>& w) {
    using namespace hardware::intel_gen6;
    namespace surf = hardware::intel_gen6::cmd::mfx_surface_state;
    namespace img = hardware::intel_gen6::cmd::mfx_avc_img_state;
    namespace ss = hardware::intel_gen6::cmd::mfx_avc_slice_state;
    first_level_opcodes.clear();
    slices.clear();
    mb_qps.clear();
    uint64_t bitstream = 0, bitstream_end = 0, vme = 0, second = 0;
    bool encode = false;
    size_t i = 0;
    while (i < w.size()) {
      const uint32_t h = w[i];
      if (h == 0) { ++i; continue; }
      if (h == 0x05000000u) break;
      if ((h >> 23) == 0x26) { first_level_opcodes.push_back(h >> 16); i += (h & 0x3F) + 2; continue; }   // MI_FLUSH_DW
      if ((h >> 23) == 0x31) {   // MI_BATCH_BUFFER_START
        first_level_opcodes.push_back(h >> 16);
        if ((h & (1u << 8)) == 0) engine_.problem("slice batch not started from the PPGTT (bit 8)");
        second = w[i + 1];
        break;
      }
      if ((h >> 29) != 3) { engine_.problem("unknown command in the PAK batch"); return; }
      const size_t len = (h & 0xFFF) + 2;
      if (i + len > w.size()) { engine_.problem("truncated command"); return; }
      const uint32_t op = h >> 16;
      first_level_opcodes.push_back(op);
      const uint32_t* c = &w[i];
      if (op == mfx::kPipeModeSelect >> 16) {
        encode = (c[1] & (1u << 4)) != 0;
        if ((c[1] & (1u << 10)) == 0) engine_.problem("stream-out off");
      } else if (op == mfx::kSurfaceState >> 16) {
        pitch = surf::kSurfacePitch.take(c[3]) + 1;
        chroma_row = surf::kYOffsetForUCb.take(c[4]);
      } else if (op == mfx::kPipeBufAddrState >> 16) {
        reconstructed = c[2];
        source = c[3];
        if (c[1] != 0) engine_.problem("pre-deblocking output while encoding");
        (void)engine_.bytes(c[4], 16, "stream-out buffer");
        (void)engine_.bytes(c[5], 64, "intra row store");
        (void)engine_.bytes(c[6], 256, "deblocking row store");
        (void)engine_.bytes(c[23], 16, "macroblock status buffer");
      } else if (op == mfx::kIndObjBaseAddrState >> 16) {
        vme = c[3] & ~0xFFFu;
        bitstream = c[9] & ~0xFFFu;
        bitstream_end = c[10] & ~0xFFFu;
      } else if (op == mfx::kAvcImgState >> 16) {
        width_mbs = img::kFrameWidth.take(c[2]);
        height_mbs = img::kFrameHeight.take(c[2]);
        cabac = img::kEntropyCoding.take(c[4]) != 0;
      }
      i += len;
    }
    if (!encode) engine_.problem("MFX_PIPE_MODE_SELECT not in encode mode");
    if (second == 0 || width_mbs == 0 || height_mbs == 0 || bitstream == 0 || bitstream_end <= bitstream) {
      engine_.problem("PAK batch incomplete");
      return;
    }
    if (cabac && !headers_only) engine_.problem("CABAC slice data is not modelled");
    (void)engine_.bytes(vme, uint64_t{width_mbs} * height_mbs * kAvcIntraRecordBytes, "VME output");
    (void)engine_.bytes(source, 4096, "source surface");
    (void)engine_.bytes(reconstructed, 4096, "reconstructed surface");
    const uint32_t pw = width_mbs * 16;
    recon_y.assign(size_t{pw} * height_mbs * 16, 0);
    recon_c.assign(size_t{pw} * height_mbs * 8, 0);
    counts_.assign(size_t{width_mbs} * height_mbs, MbCounts());

    // The second-level batch.
    ByteView rest = engine_.rest(second);
    if (rest.size() < 8) { engine_.problem("slice batch address outside every buffer"); return; }
    const ArrayView<const uint32_t> s = ConstByteView(rest).first(rest.size() & ~uint64_t{3}).cast<const uint32_t>();
    Out out;
    uint64_t frame_bits = 0, slice_bytes = 0, slice_bits = 0, slice_start = 0;
    int prev_qp = 0;
    uint32_t slice_index = 0;
    bool in_slice = false, data_started = false, ended = false, last_in_slice = false;
    Slice cur;
    size_t k = 0;
    while (k < s.size()) {
      const uint32_t h = s[k];
      if (h == 0) { ++k; continue; }
      if (h == 0x05000000u) { ended = true; break; }
      if ((h >> 23) == 0x26) { k += (h & 0x3F) + 2; continue; }
      if ((h >> 23) == 0x24) {   // MI_STORE_REGISTER_MEM
        const uint32_t reg = s[k + 1];
        const uint64_t at = s[k + 2];
        if ((h & (1u << 22)) == 0) engine_.problem("status read not through the GGTT");
        const uint64_t bytes_written = out.bytes.size();
        uint32_t value = 0;
        switch (reg) {
          case 0x12408: value = static_cast<uint32_t>(slice_bytes); break;
          case 0x1240C: value = static_cast<uint32_t>(slice_bits); break;
          case 0x1241C: value = (static_cast<uint32_t>(suggest_qp) & 0xFFu) << 16; break;
          case 0x12420: value = static_cast<uint32_t>(frame_bytes_override >= 0 ? static_cast<uint64_t>(frame_bytes_override) : bytes_written); break;
          case 0x12424: value = static_cast<uint32_t>(frame_bits); break;
          default: value = 0; break;
        }
        ByteView dst = engine_.bytes(at, 4, "status block");
        if (dst.size() == 4) {
          for (uint32_t b = 0; b < 4; ++b) dst[b] = static_cast<uint8_t>(value >> (8 * b));
        }
        k += (h & 0x3F) + 2;
        continue;
      }
      if ((h >> 29) != 3) { engine_.problem("unknown command in the slice batch"); return; }
      const size_t len = (h & 0xFFF) + 2;
      if (k + len > s.size()) { engine_.problem("truncated slice command"); return; }
      const uint32_t op = h >> 16;
      const uint32_t* c = &s[k];
      if (op == mfx::kAvcSliceState >> 16) {
        if (in_slice) engine_.problem("slice state inside a slice");
        cur = Slice();
        cur.first_mb = ss::kSliceStartMbNumber.take(c[4]);
        cur.qp = ss::kSliceQuantizationParameter.take(c[3]);
        cur.idc = ss::kDisableDeblockingFilterIndicator.take(c[3]);
        cur.last = ss::kLastSliceGroup.take(c[6]) != 0;
        cur.emulation = ss::kEmulationByteSliceInsertEnable.take(c[6]) != 0;
        if (ss::kIndirectPakBseDataStartAddress.take(c[7]) != 0) engine_.problem("slice output offset not 0");
        if (ss::kSliceType.take(c[1]) != 2) engine_.problem("not an I slice");
        prev_qp = static_cast<int>(cur.qp);
        in_slice = true;
        data_started = false;
        slice_start = out.bytes.size();
        out.zeros = 0;
      } else if (op == mfx::kAvcInsertObject >> 16) {
        const uint32_t flags = c[1];
        const uint32_t dwords = static_cast<uint32_t>(len) - 2;
        const uint32_t last_bits = (flags >> 8) & 0x3F;
        const uint32_t bits = 32 * (dwords - 1) + last_bits;
        const bool end_of_slice = (flags & 2u) != 0;
        if (!in_slice) engine_.problem("insert object outside a slice");
        if (end_of_slice) {
          if (!data_started && !headers_only) engine_.problem("tail before any macroblock");
          if (!last_in_slice) engine_.problem("the slice's last macroblock is not marked");
          last_in_slice = false;
          // rbsp_slice_trailing_bits (as slice data), then the tail's bits.
          if (!headers_only) {
            out.escape = cur.emulation;
            out.bit(1);
            while (!out.aligned()) out.bit(0);
          }
          slice_bits = out.bits;
          frame_bits += out.bits;
          out.bits = 0;
          out.escape = (flags & 8u) != 0;
          out.skip = (flags >> 4) & 0xF;
          for (uint32_t b = 0; b < bits; ++b) out.bit((c[2 + b / 32] >> (8 * ((b / 8) % 4) + 7 - b % 8)) & 1u);
          if (!out.aligned()) engine_.problem("tail not a whole byte");
          slice_bytes = out.bytes.size() - slice_start;
          slices.push_back(cur);
          in_slice = false;
          ++slice_index;
        } else {
          if (data_started) engine_.problem("header after slice data");
          if (out.aligned()) {
            out.escape = (flags & 8u) != 0;
            out.skip = (flags >> 4) & 0xF;
          } else if ((flags & 8u) == 0 || ((flags >> 4) & 0xF) != 0) {
            engine_.problem("header continuing mid-byte changes the emulation settings");
          }
          for (uint32_t b = 0; b < bits; ++b) out.bit((c[2 + b / 32] >> (8 * ((b / 8) % 4) + 7 - b % 8)) & 1u);
          ++cur.inserts;
          if (headers_only && (flags & 4u) != 0) {
            while (!out.aligned()) out.bit(0);
          }
        }
      } else if (op == mfx::kAvcPakObject >> 16) {
        if (!in_slice) engine_.problem("PAK object outside a slice");
        const uint32_t x = c[4] & 0xFF, y = (c[4] >> 8) & 0xFF;
        const uint32_t qp = c[6] & 0x3F;
        mb_qps.push_back(qp);
        if (x >= width_mbs || y >= height_mbs) { engine_.problem("macroblock outside the picture"); return; }
        if ((c[3] & kAvcRecordIntraFlag) == 0 || ((c[3] >> 4) & 3u) != 0) engine_.problem("not an Intra16x16 record");
        if (y * width_mbs + x != cur.first_mb + cur.mbs) engine_.problem("macroblocks out of order");
        if (last_in_slice) engine_.problem("macroblock after the one marked last of the slice");
        last_in_slice = ((c[6] >> 26) & 1u) != 0;
        if (!data_started) {
          out.escape = cur.emulation;
          out.skip = 0;
          data_started = true;
        }
        ++cur.mbs;
        if (!headers_only) code_macroblock(out, x, y, c[7] & 0xF, qp, &prev_qp, slice_index, c[9]);
      }
      k += len;
    }
    if (!ended) engine_.problem("slice batch without MI_BATCH_BUFFER_END");
    if (in_slice) engine_.problem("slice without a tail");
    uint32_t covered = 0;
    for (const Slice& sl : slices) {
      if (sl.first_mb != covered) engine_.problem("slices with a gap");
      covered += sl.mbs;
    }
    if (covered != width_mbs * height_mbs) engine_.problem("slices do not cover the picture");
    if (!slices.empty() && !slices.back().last) engine_.problem("last slice not marked");
    if (break_start_code && !out.bytes.empty()) out.bytes[0] = 0xFF;
    // The bitstream (the bound of IND_OBJ dword 10 is the limit).
    if (out.bytes.size() > bitstream_end - bitstream) {
      engine_.problem("bitstream beyond its upper bound");
    } else {
      ByteView dst = engine_.bytes(bitstream, out.bytes.size() == 0 ? 1 : out.bytes.size(), "PAK-BSE");
      if (dst.size() == out.bytes.size()) dst.copy_from(ConstByteView(out.bytes.data(), out.bytes.size()));
    }
    if (!headers_only) write_reconstruction();
    last_stream.assign(out.bytes.begin(), out.bytes.end());
    ++pictures;
  }

  std::vector<uint8_t> last_stream;

 private:
  FakeIntelGen6Mfx& engine_;
  std::vector<MbCounts> counts_;
};

}  // namespace drivertest
