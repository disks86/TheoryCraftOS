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

// Host tests only: what an Ethos-U computes, from the parameter registers a stream has set, written from docs/Hardware/Arm/EthosU.md 9.3, 10.3, 10.4,
// 11.4-11.5 and EthosU.Formats.md (not from the driver's compiler). FakeEthosUNpu calls it for NPU_OP_CONV, NPU_OP_DEPTHWISE, NPU_OP_POOL,
// NPU_OP_ELEMENTWISE and for the DMA modes its own 1D copy does not cover; tests also use its MLW decoder and weight-order walk directly.
//
// What it computes:
// - Feature maps through the TILE2X2 rule (9.3) in NHWC or NHCWB16, 8/16/32-bit, signed or not; padding reads as the IFM zero point (10.4).
// - Convolution and depthwise: the weight stream decoded (Formats 3.4, the chunked decoder as written there) and put back in place by walking the
//   traversal of Formats 2.1 (U55/U65) or 2.2 (U85) with the block depths the stream programs; the decoded values the walk marks as padding must be 0.
//   acc = bias + sum (ifm - ifm_zp) * w per output, scaled by the channel's record (Formats 1) with the rounding of Formats 5.4.
// - Pooling MAX, AVERAGE, SUM (U85) and REDUCE_SUM, scaled by OFM_SCALE; elementwise ADD, SUB, MUL, MIN, MAX with the input scaling of 10.4.
// - The output: plus the OFM zero point, clamped to ACTIVATION_MIN/MAX (signed or unsigned as the OFM), through an 8-bit LUT when ACTIVATION selects one
//   (11.5: entry i is the output for value q_min + i), saturated to the OFM type.
// - DMA in 2D and 3D (10.4): U85 with separate source and destination strides read as distances between row (plane) starts; U65 with SKIP0/SKIP1
//   added after each row (plane) on each side whose stride_mode is not 1D; an internal destination writes the LUT memory (U85: offset 0-2047; U55/U65:
//   the last 2 KiB of SHRAM, the address being a SHRAM byte address).
//
// Assumptions where the document is silent (each named in docs/Hardware/Status/Arm/EthosU.md):
// - U55/U65 elementwise ADD/SUB in scale_mode 1 or 2: the operand OPA_SCALE does not apply to is taken as (value - zero point) << 19, which is what the
//   Mesa formulas of Formats 5.3 imply; scale_mode 0 multiplies each operand by its 16-bit multiplier with no shift.
// - The U85 IFM block depth of the weight order (no register carries it) is Mesa's: 16 for part-kernel-first, 32 when the OFM micro-block is 16 deep
//   on the 128/256 configurations, 64 otherwise.
// - The LUT is applied after the activation clamp.
// Anything else (broadcast, scalars, upscaling, chained or TILE3X1 storage, transposes, sparsity, fast weights, 16-bit LUTs) is counted as unmodelled
// and writes nothing.
#pragma once
#include <stdint.h>
#include <algorithm>
#include <functional>
#include <string>
#include <vector>
#include "Hardware/Driver/DmaMemory.hpp"

namespace drivertest {

class FakeEthosUCompute {
 public:
  enum class Device { U55, U65, U85 };
  enum class Result { Done, BusError, Unmodelled };

  struct Context {
    Device device = Device::U65;
    uint32_t macs = 256;
    uint32_t shram_bytes = 48 * 1024;
    // A parameter the stream set: its 16-bit parameter and payload. False if unset.
    std::function<bool(uint16_t code, uint16_t* param, uint32_t* payload)> param;
    std::function<uint64_t(uint32_t region)> region_base;
    std::function<bool(uint64_t address, uint64_t bytes)> memory_ok;
  };

  uint8_t lut[2048] = {};
  std::vector<std::string> notes;   // why something was not modelled, or a decoding mismatch

  // ------------------------------------------------------------------------------------------------------------------------------ MLW decoder

  // Formats 3: the values of a weight stream, or false (with a note) on a malformed stream.
  bool mlw_decode(const uint8_t* data, uint64_t bytes, std::vector<int16_t>* out) {
    Bits in{data, bytes * 8, 0};
    std::vector<uint32_t> palette;
    uint32_t dirofs = 0, palbits = 2;
    bool have_palette_state = false;
    while (true) {
      if (in.total - in.pos < 3) {
        while (in.pos < in.total) {
          if (in.read(1) != 1) return note("MLW: trailing bits not all 1");
        }
        return true;
      }
      const uint32_t zdiv = in.read(3);
      if (zdiv == 7) {
        in.pos = (in.pos + 7) / 8 * 8;
        if (in.pos >= in.total) return true;
        continue;
      }
      const uint32_t slicelen = in.read(15), wdiv = in.read(3), wtrunc = in.read(1), newpal = in.read(1);
      if (newpal) {
        dirofs = in.read(5);
        const uint32_t field = in.read(5);
        palbits = in.read(3) + 2;
        const uint32_t palsize = field ? field + 1 : 0;
        palette.assign(palsize, 0);
        for (uint32_t& p : palette) p = in.read(palbits);
        have_palette_state = true;
      }
      if (!have_palette_state) return note("MLW: a slice without a palette state");
      if (zdiv > 3 && zdiv != 6) return note("MLW: ZDIV 4 or 5");
      if (wdiv > 5 && wdiv != 7) return note("MLW: WDIV 6");
      const uint32_t palsize = static_cast<uint32_t>(palette.size());
      const uint64_t w_cnt = uint64_t{slicelen} + 1, z_cnt = newpal ? w_cnt + 1 : w_cnt;
      const bool use_z = zdiv != 6;
      const bool uncompressed = wdiv == 7;
      uint32_t u = palbits;
      if (palsize) {
        u = 0;
        while ((1u << u) < palsize) ++u;
      }
      const uint32_t wd = uncompressed ? u : wdiv;
      const uint32_t z_unary_len = zdiv < 3 ? 12 : 8;
      std::vector<uint64_t> wsym, zsym, prev_w, prev_z;
      uint64_t w_pos = 0, z_pos = 0, wq = 0, zq = 0;
      while (true) {
        const int64_t balance = use_z ? static_cast<int64_t>(w_pos) - static_cast<int64_t>(z_pos) : 0;
        const bool w_en = (balance < 8 || !use_z) && w_pos < w_cnt;
        const bool z_en = use_z && balance >= 0 && z_pos < z_cnt;
        const uint32_t wunary0 = (w_en && !uncompressed) ? in.read(12) : 0;
        std::vector<uint64_t> cur_w, cur_z;
        if (z_en) {
          const uint32_t zunary = in.read(z_unary_len);
          for (uint32_t b = 0; b < z_unary_len; ++b) {
            if ((zunary >> b) & 1) {
              ++zq;
            } else {
              cur_z.push_back(zq);
              zq = 0;
            }
          }
          z_pos += cur_z.size();
        }
        if (w_en) {
          const uint32_t max = (uncompressed && u > 5) ? 8 : 12;
          const uint32_t ones = static_cast<uint32_t>(__builtin_popcount(wunary0 & ((1u << max) - 1)));
          const uint32_t wunary1 = in.read(ones);
          uint32_t j = 0;
          for (uint32_t i = 0; i < max && cur_w.size() < w_cnt - w_pos; ++i) {
            const uint32_t code = ((wunary0 >> i) & 1) ? 1 + ((wunary1 >> j++) & 1) : 0;
            wq += code;
            if (code < 2 || wtrunc) {
              cur_w.push_back(wq);
              wq = 0;
            }
          }
          w_pos += cur_w.size();
        }
        for (uint64_t q : prev_w) wsym.push_back((q << wd) + in.read(wd));
        for (uint64_t q : prev_z) zsym.push_back((q << zdiv) + (zdiv ? in.read(zdiv) : 0));
        if (in.over) return note("MLW: stream ends inside a slice");
        if (!w_en && !z_en) break;
        prev_w = cur_w;
        prev_z = cur_z;
      }
      if (wsym.size() != w_cnt || (use_z && zsym.size() < z_cnt)) return note("MLW: symbol counts do not match the slice header");
      auto emit_zeros = [&](uint64_t n) { out->insert(out->end(), n, int16_t{0}); };
      if (newpal && use_z) emit_zeros(zsym[0]);
      for (uint64_t i = 0; i < w_cnt; ++i) {
        const uint64_t idx = wsym[i];
        const uint64_t folded = idx < palsize ? palette[idx] : idx - palsize + dirofs;
        const int32_t magnitude = static_cast<int32_t>(folded >> 1);
        out->push_back(static_cast<int16_t>((folded & 1) ? -magnitude : magnitude));
        if (use_z) emit_zeros(zsym[i + newpal]);
      }
    }
  }

  // ---------------------------------------------------------------------------------------------------------------------------- weight order

  struct Position {
    int32_t o, ky, kx, i;   // o < 0: padding (the value must be 0)
  };
  struct Order {
    Device device;
    int traversal;          // 0 depth-first, 1 part-kernel, 2 depthwise
    uint32_t ofm_depth, ifm_depth, kh, kw, dil_x, dil_y, stride_x, stride_y;
    uint32_t ofm_block_depth, ublock_depth, ifm_block_depth, macs;
    bool ifm16;
  };
  // The positions the stream's values stand for, in stream order (Formats 2.1, 2.2).
  static std::vector<Position> weight_order(const Order& p) {
    std::vector<Position> out;
    const bool dw = p.traversal == 2, pk = p.traversal == 1;
    const uint32_t O = p.ofm_depth, I = dw ? 1 : p.ifm_depth;
    auto push = [&](bool valid, uint32_t o, uint32_t ky, uint32_t kx, uint32_t i) {
      out.push_back(valid ? Position{int32_t(o), int32_t(ky), int32_t(kx), int32_t(i)} : Position{-1, 0, 0, 0});
    };
    const uint32_t sxs = 8 / p.dil_x, sys = 8 / p.dil_y;
    if (p.device != Device::U85) {
      const uint32_t ibd = (pk || p.ifm16) ? 16 : 32, rnd = dw ? 4 : pk ? (p.ifm16 ? 2 : 4) : 1, ub = p.ublock_depth;
      for (uint32_t obz = 0; obz < O; obz += p.ofm_block_depth)
        for (uint32_t ibz = 0; ibz < (dw ? 1 : I); ibz += ibd) {
          const uint32_t blk = dw ? 8 : pk ? std::min(ibd, I - ibz) : ibd;
          for (uint32_t sy = 0; sy < p.kh; sy += sys)
            for (uint32_t sx = 0; sx < p.kw; sx += sxs) {
              const uint32_t w = std::min(p.kw - sx, sxs), h = std::min(p.kh - sy, sys);
              const uint32_t elems = (w * h + rnd - 1) / rnd * rnd;
              for (uint32_t io = 0; io < (pk ? blk : 1); io += 8)
                for (uint32_t ou = 0; ou < std::min(p.ofm_block_depth, O - obz); ou += ub)
                  for (uint32_t e = 0; e < elems; ++e)
                    for (uint32_t ii = 0; ii < (pk ? 1 : blk); ii += 8)
                      for (uint32_t oz = 0; oz < ub; ++oz)
                        for (uint32_t iz = 0; iz < (dw ? 1u : 8u); ++iz) {
                          const uint32_t o = obz + ou + oz, i = ibz + io + ii + iz, kx = e % w, ky = e / w;
                          push(o < O && i < I && ky < h, o, sy + ky, sx + kx, i);
                        }
            }
        }
      return out;
    }
    const uint32_t ub = p.ublock_depth, ibd = p.ifm_block_depth;
    const uint32_t stx = pk ? p.stride_x : 1, sty = pk ? p.stride_y : 1;
    const uint32_t rnd = dw ? 10 : pk ? (p.ifm16 ? 10 : 5) : 1;
    const uint32_t iud = dw ? 1 : (pk && p.ifm16) ? 8 : ibd, step = dw ? 1 : 8;
    const uint32_t pad = (!p.ifm16 && p.macs <= 256) ? 0 : p.macs <= 512 ? 2 : 6;
    int64_t dir = -int64_t(ibd), z = 0;
    for (uint32_t obz = 0; obz < O; obz += p.ofm_block_depth) {
      dir = -dir;
      int64_t last = z;
      for (int64_t ibz = z; ibz >= 0 && ibz < (dw ? 1 : int64_t(I)); ibz += dir) {
        last = ibz;
        const uint32_t blk = uint32_t(std::min<int64_t>(ibd, int64_t(I) - ibz));
        for (uint32_t sx0 = 0; sx0 < p.kw; sx0 += sxs)
          for (uint32_t sy0 = 0; sy0 < p.kh; sy0 += sys) {
            const uint32_t w = std::min(p.kw - sx0, sxs), h = std::min(p.kh - sy0, sys);
            for (uint32_t io = 0; io < (dw ? 1 : blk); io += iud)
              for (uint32_t oo = 0; oo < std::min(p.ofm_block_depth, O - obz); oo += ub) {
                int64_t remaining = (w * h + rnd - 1) / rnd * rnd;
                for (uint32_t ssy = 0; ssy < sty; ++ssy)
                  for (uint32_t ssx = 0; ssx < stx; ++ssx) {
                    const uint32_t kh = h > ssy ? (h - ssy + sty - 1) / sty : 0, kw = w > ssx ? (w - ssx + stx - 1) / stx : 0;
                    for (uint32_t ky = 0; ky < kh; ++ky)
                      for (uint32_t k = 0; k < kw; ++k) {
                        const uint32_t kx = (ky & 1) ? kw - 1 - k : k;
                        --remaining;
                        for (uint32_t ii = 0; ii < iud; ii += step)
                          for (uint32_t zo = 0; zo < ub; zo += 4)
                            for (uint32_t zi = 0; zi < 4; ++zi)
                              for (uint32_t iz = 0; iz < step; ++iz) {
                                const uint64_t i = uint64_t(ibz) + io + ii + iz;
                                const uint32_t o = obz + oo + zo + zi;
                                push(i < I && o < O, o, sy0 + ssy + ky * sty, sx0 + ssx + kx * stx, uint32_t(i));
                              }
                        if (dw && remaining % rnd == 0) out.insert(out.end(), size_t(pad) * ub, Position{-1, 0, 0, 0});
                      }
                  }
                if (remaining > 0) out.insert(out.end(), size_t(remaining + (dw ? pad : 0)) * iud * ub, Position{-1, 0, 0, 0});
              }
          }
      }
      z = last;
    }
    return out;
  }

  // --------------------------------------------------------------------------------------------------------------------------- 5.4 rounding

  static int64_t rounded(int64_t x, uint64_t multiplier, uint32_t shift, uint32_t mode, uint32_t dbl_rnd) {
    const __int128 v = __int128(x) * __int128(multiplier);
    if (shift == 0) return int64_t(v);
    const __int128 r = __int128(1) << (shift - 1);
    const __int128 d = (dbl_rnd <= 30 && shift > 31 - dbl_rnd) ? __int128(1) << (30 - dbl_rnd) : 0;
    __int128 a = 0;
    switch (mode) {   // U85 round_mode_ofm numbering
      case 0: a = v >= 0 ? r + d : r - d; break;
      case 1: a = r; break;
      case 2: a = r + d; break;
      case 3: a = v < 0 ? r - 1 : r; break;
      case 4: a = v < 0 ? (__int128(1) << shift) - 1 : 0; break;
      default: a = 0; break;
    }
    return int64_t((v + a) >> shift);
  }
  // A U55/U65 round_mode field as the U85 numbering above (0 double, 1 truncate towards zero, 2 natural).
  static uint32_t u65_mode(uint32_t field) { return field == 1 ? 4 : field == 2 ? 1 : 0; }

  // ------------------------------------------------------------------------------------------------------------------------------- operations

  Result operation(Context& c, uint16_t code, uint16_t param) {
    ctx_ = &c;
    Result r = Result::Unmodelled;
    if (code == 0x0002) r = convolution(false, param);
    else if (code == 0x0003) r = convolution(true, 0);
    else if (code == 0x0005) r = pool(param);
    else if (code == 0x0006) r = elementwise(param);
    ctx_ = nullptr;
    return r;
  }

  // 2D / 3D or internal-destination DMA (the 1D external copy is the NPU model's own).
  Result dma(Context& c) {
    ctx_ = &c;
    const Result r = dma_now();
    ctx_ = nullptr;
    return r;
  }

 private:
  struct Bits {
    const uint8_t* data;
    uint64_t total, pos;
    bool over = false;
    uint32_t read(uint32_t n) {
      uint32_t v = 0;
      for (uint32_t b = 0; b < n; ++b) {
        if (pos >= total) {
          over = true;
          return v;
        }
        v |= uint32_t((data[pos / 8] >> (pos % 8)) & 1) << b;
        ++pos;
      }
      return v;
    }
  };
  bool note(const std::string& text) {
    notes.push_back(text);
    return false;
  }
  Result unmodelled(const std::string& text) {
    notes.push_back(text);
    return Result::Unmodelled;
  }

  bool has(uint16_t code) const {
    uint16_t p;
    uint32_t d;
    return ctx_->param(code, &p, &d);
  }
  uint32_t p16(uint16_t code) const {
    uint16_t p = 0;
    uint32_t d = 0;
    (void)ctx_->param(code, &p, &d);
    return p;
  }
  uint32_t payload(uint16_t code) const {
    uint16_t p = 0;
    uint32_t d = 0;
    (void)ctx_->param(code, &p, &d);
    return d;
  }
  uint64_t wide(uint16_t code) const {
    uint16_t p = 0;
    uint32_t d = 0;
    (void)ctx_->param(code, &p, &d);
    return ctx_->device == Device::U55 ? d : (uint64_t(p & 0xFF) << 32) | d;
  }
  bool u85() const { return ctx_->device == Device::U85; }

  // One feature map from its commands (9.3).
  struct Map {
    uint64_t region_base = 0;
    uint64_t base[4] = {};
    uint64_t sx = 0, sy = 0, sc = 0;
    uint32_t h = 0, w = 0, d = 0, w0 = 0, h0 = 0, h1 = 0;
    uint32_t es = 1;
    bool is_signed = false, brick = false;
    int32_t zp = 0;
  };
  bool read_map(Map* m, uint16_t region, uint16_t base0, uint16_t h0, uint16_t h1, uint16_t w0, uint16_t sx, uint16_t precision, uint16_t zp, bool ofm) {
    m->region_base = ctx_->region_base(p16(region) & 7);
    for (int t = 0; t < 4; ++t) m->base[t] = wide(uint16_t(base0 + t));
    m->h0 = p16(h0) + 1;
    m->h1 = p16(h1) + 1;
    m->w0 = p16(w0) + 1;
    m->sx = wide(sx);
    m->sy = wide(uint16_t(sx + 1));
    m->sc = wide(uint16_t(sx + 2));
    const uint32_t pr = p16(precision);
    m->is_signed = pr & 1;
    m->es = 1u << (ofm ? (pr >> 1) & 3 : (pr >> 2) & 3);
    m->brick = ((pr >> 6) & 3) == 1;
    const uint32_t storage = (pr >> 14) & 3;
    m->zp = m->is_signed ? int32_t(int16_t(p16(zp))) : int32_t(p16(zp));
    if (((pr >> 6) & 3) > 1 || (u85() && storage != 0) || m->es > 4) return false;
    if (ofm && u85() && ((pr >> 9) & 0x1F) != 0) return false;   // reverse / transpose
    return true;
  }
  bool address(const Map& m, uint32_t y, uint32_t x, uint32_t c, uint64_t* out) const {
    uint32_t tile = 0;
    if (x >= m.w0) {
      x -= m.w0;
      tile = 1;
    }
    const uint32_t top = tile == 0 ? m.h0 : m.h1;
    if (y >= top) {
      y -= top;
      tile += 2;
    }
    // 9.3: NHWC y*stride_y + x*stride_x + c*elem_size; NHCWB16 y*stride_y + (c/16)*stride_c + (16x + c%16)*elem_size.
    uint64_t off = m.brick ? uint64_t(y) * m.sy + uint64_t(c / 16) * m.sc + (16 * uint64_t(x) + c % 16) * m.es
                           : uint64_t(y) * m.sy + uint64_t(x) * m.sx + uint64_t(c) * m.es;
    *out = m.region_base + m.base[tile] + off;
    return ctx_->memory_ok(*out, m.es);
  }
  bool load(const Map& m, uint32_t y, uint32_t x, uint32_t c, int64_t* v) const {
    uint64_t at = 0;
    if (!address(m, y, x, c, &at)) return false;
    const uint8_t* p = hardware::driver::dma_pointer(at);
    uint64_t raw = 0;
    for (uint32_t b = 0; b < m.es; ++b) raw |= uint64_t(p[b]) << (8 * b);
    if (m.is_signed) {
      const uint32_t bits = 8 * m.es;
      *v = bits == 64 ? int64_t(raw) : int64_t(raw << (64 - bits)) >> (64 - bits);
    } else {
      *v = int64_t(raw);
    }
    return true;
  }
  bool store(const Map& m, uint32_t y, uint32_t x, uint32_t c, int64_t v) const {
    uint64_t at = 0;
    if (!address(m, y, x, c, &at)) return false;
    uint8_t* p = hardware::driver::dma_pointer(at);
    for (uint32_t b = 0; b < m.es; ++b) p[b] = uint8_t(uint64_t(v) >> (8 * b));
    return true;
  }
  // Activation clamp, LUT, saturation to the OFM type (11.4, 11.5).
  int64_t finish(const Map& ofm, int64_t v) {
    const uint32_t amin = p16(0x0126), amax = p16(0x0127);
    const int64_t lo = ofm.is_signed ? int64_t(int16_t(amin)) : int64_t(amin), hi = ofm.is_signed ? int64_t(int16_t(amax)) : int64_t(amax);
    v = v < lo ? lo : v > hi ? hi : v;
    const uint32_t act = p16(0x0125);
    const uint32_t function = act & 0x1F;
    int lut_slot = -1;
    if (!u85() && function >= 0x10) lut_slot = int(function - 0x10);
    if (u85() && (function == 1 || function == 4)) lut_slot = int((act >> 5) & 7);
    if (lut_slot >= 0) {
      const int64_t qmin = ofm.is_signed ? -128 : 0;
      const int64_t index = v - qmin;
      const uint8_t entry = lut[uint32_t(lut_slot) * 256 + uint32_t(index < 0 ? 0 : index > 255 ? 255 : index)];
      v = ofm.is_signed ? int64_t(int8_t(entry)) : int64_t(entry);
    }
    const uint32_t bits = 8 * ofm.es;
    const int64_t tmin = ofm.is_signed ? -(int64_t(1) << (bits - 1)) : 0, tmax = ofm.is_signed ? (int64_t(1) << (bits - 1)) - 1 : (int64_t(1) << bits) - 1;
    return v < tmin ? tmin : v > tmax ? tmax : v;
  }
  bool activation_supported() {
    const uint32_t act = p16(0x0125), function = act & 0x1F;
    if (u85()) return function == 0 || function == 1 || function == 4;
    return function == 0 || function >= 0x10;
  }
  // OFM scaling: U85 OFM_SCALE carries the rounding; U55/U65 OFM_PRECISION.round_mode.
  void output_rounding(uint32_t* mode, uint32_t* dbl) {
    if (u85()) {
      const uint32_t p = p16(0x4024);
      *mode = (p >> 13) & 7;
      *dbl = (p >> 6) & 0x1F;
    } else {
      *mode = u65_mode((p16(0x0114) >> 14) & 3);
      *dbl = 0;
    }
  }

  Result convolution(bool depthwise, uint16_t param) {
    if (param & 1) return unmodelled("matmul");
    Map ifm, ofm;
    if (!read_map(&ifm, 0x010F, 0x4000, 0x010B, 0x010C, 0x010A, 0x4004, 0x0105, 0x0109, false) ||
        !read_map(&ofm, 0x011F, 0x4010, 0x011B, 0x011C, 0x011A, 0x4014, 0x0114, 0x0118, true)) {
      return unmodelled("feature map storage, format or transpose");
    }
    if ((p16(0x0107) & 3) != 0) return unmodelled("upscale");
    if (!activation_supported()) return unmodelled("activation function");
    if (u85() && p16(0x012E) != 0) return unmodelled("fast or sparse weights");
    ofm.w = p16(0x0111) + 1;
    ofm.h = p16(0x0112) + 1;
    ofm.d = p16(0x0113) + 1;
    ifm.d = p16(0x0104) + 1;
    const uint32_t ks = p16(0x0122);
    const uint32_t sx = 1 + ((ks & 1) | (((ks >> 6) & 1) << 1)), sy = 1 + (((ks >> 1) & 1) | (((ks >> 9) & 1) << 1));
    const bool part_kernel = (ks >> 2) & 1;
    const uint32_t dx = 1 + ((ks >> 3) & 1), dy = 1 + ((ks >> 4) & 1);
    const uint32_t dkw = p16(0x0120) + 1, dkh = p16(0x0121) + 1;
    const uint32_t kw = (dkw - 1) / dx + 1, kh = (dkh - 1) / dy + 1;
    const int32_t pt = int32_t(p16(0x0100)), pl = int32_t(p16(0x0101)), pr = int32_t(p16(0x0102)), pb = int32_t(p16(0x0103));
    ifm.w = uint32_t(int32_t((ofm.w - 1) * sx + dkw) - pl - pr);
    ifm.h = uint32_t(int32_t((ofm.h - 1) * sy + dkh) - pt - pb);
    // The weights.
    const uint64_t wbase = ctx_->region_base(p16(0x0128) & 7) + wide(0x4020), wlen = wide(0x4021);
    if (!ctx_->memory_ok(wbase, wlen)) return Result::BusError;
    std::vector<int16_t> values;
    if (!mlw_decode(hardware::driver::dma_pointer(wbase), wlen, &values)) return Result::Unmodelled;
    Order order{};
    order.device = ctx_->device;
    order.traversal = depthwise ? 2 : part_kernel ? 1 : 0;
    order.ofm_depth = ofm.d;
    order.ifm_depth = ifm.d;
    order.kh = kh;
    order.kw = kw;
    order.dil_x = dx;
    order.dil_y = dy;
    order.stride_x = sx;
    order.stride_y = sy;
    order.ofm_block_depth = p16(0x0117) + 1;
    order.ifm16 = ifm.es == 2;
    order.macs = ctx_->macs;
    if (u85()) {
      const uint32_t micro = (p16(0x0124) >> 8) & 7;
      order.ublock_depth = ctx_->macs == 128 ? (micro == 0 ? 16 : 8) : (micro == 1 ? 16 : 8);
      order.ifm_block_depth = part_kernel ? 16 : (ctx_->macs <= 256 && order.ublock_depth == 16) ? 32 : 64;
      if (depthwise) order.ifm_block_depth = order.ofm_block_depth;
    } else {
      order.ublock_depth = ctx_->macs == 32 ? 4 : 8;
    }
    const std::vector<Position> walk = weight_order(order);
    if (values.size() < walk.size()) return unmodelled("weight stream shorter than the traversal");
    const uint32_t I = depthwise ? 1 : ifm.d;
    std::vector<int32_t> weights(size_t(ofm.d) * kh * kw * I, 0);
    for (size_t n = 0; n < walk.size(); ++n) {
      const Position& q = walk[n];
      if (q.o < 0) {
        if (values[n] != 0) notes.push_back("weight stream: a non-zero value where the order pads");
        continue;
      }
      weights[((size_t(q.o) * kh + q.ky) * kw + q.kx) * I + q.i] = values[n];
    }
    // The bias/scale records (Formats 1).
    const uint64_t sbase = ctx_->region_base(p16(0x0129) & 7) + wide(0x4022);
    if (!ctx_->memory_ok(sbase, uint64_t(ofm.d) * 10)) return Result::BusError;
    const uint8_t* records = hardware::driver::dma_pointer(sbase);
    uint32_t mode = 0, dbl = 0;
    output_rounding(&mode, &dbl);
    if (depthwise && ifm.d < ofm.d) return unmodelled("depthwise with fewer IFM channels");
    for (uint32_t oy = 0; oy < ofm.h; ++oy)
      for (uint32_t ox = 0; ox < ofm.w; ++ox)
        for (uint32_t o = 0; o < ofm.d; ++o) {
          const uint8_t* r = records + size_t(o) * 10;
          int64_t bias;
          uint64_t mult;
          uint32_t shift;
          if (u85()) {
            bias = int32_t(uint32_t(r[0]) | uint32_t(r[1]) << 8 | uint32_t(r[2]) << 16 | uint32_t(r[3]) << 24);
            mult = (uint32_t(r[4]) | uint32_t(r[5]) << 8 | uint32_t(r[6]) << 16 | uint32_t(r[7]) << 24) & 0x7FFFFFFFu;
            shift = r[8] & 0x3F;
          } else {
            uint64_t b = 0;
            for (int k = 0; k < 5; ++k) b |= uint64_t(r[k]) << (8 * k);
            bias = int64_t(b << 24) >> 24;
            mult = uint32_t(r[5]) | uint32_t(r[6]) << 8 | uint32_t(r[7]) << 16 | uint32_t(r[8]) << 24;
            shift = r[9] & 0x3F;
          }
          int64_t acc = bias;
          for (uint32_t ky = 0; ky < kh; ++ky)
            for (uint32_t kx = 0; kx < kw; ++kx) {
              const int64_t iy = int64_t(oy) * sy - pt + int64_t(ky) * dy, ix = int64_t(ox) * sx - pl + int64_t(kx) * dx;
              if (iy < 0 || ix < 0 || iy >= ifm.h || ix >= ifm.w) continue;   // padding: the zero point, (x - zp) = 0
              for (uint32_t i = 0; i < I; ++i) {
                int64_t x = 0;
                if (!load(ifm, uint32_t(iy), uint32_t(ix), depthwise ? o : i, &x)) return Result::BusError;
                acc += (x - ifm.zp) * weights[((size_t(o) * kh + ky) * kw + kx) * I + i];
              }
            }
          const int64_t v = finish(ofm, rounded(acc, mult, shift, mode, dbl) + ofm.zp);
          if (!store(ofm, oy, ox, o, v)) return Result::BusError;
        }
    return Result::Done;
  }

  Result pool(uint16_t mode) {
    Map ifm, ofm;
    if (!read_map(&ifm, 0x010F, 0x4000, 0x010B, 0x010C, 0x010A, 0x4004, 0x0105, 0x0109, false) ||
        !read_map(&ofm, 0x011F, 0x4010, 0x011B, 0x011C, 0x011A, 0x4014, 0x0114, 0x0118, true)) {
      return unmodelled("feature map storage, format or transpose");
    }
    if (mode > 3 || (mode == 3 && !u85())) return unmodelled("pooling mode");
    if ((p16(0x0107) & 3) != 0) return unmodelled("upscale");
    if (!activation_supported()) return unmodelled("activation function");
    ofm.w = p16(0x0111) + 1;
    ofm.h = p16(0x0112) + 1;
    ofm.d = p16(0x0113) + 1;
    ifm.d = p16(0x0104) + 1;
    const uint32_t ks = p16(0x0122);
    const uint32_t sx = 1 + ((ks & 1) | (((ks >> 6) & 1) << 1)), sy = 1 + (((ks >> 1) & 1) | (((ks >> 9) & 1) << 1));
    const uint32_t kw = p16(0x0120) + 1, kh = p16(0x0121) + 1;
    const int32_t pt = int32_t(p16(0x0100)), pl = int32_t(p16(0x0101)), pr = int32_t(p16(0x0102)), pb = int32_t(p16(0x0103));
    ifm.w = uint32_t(int32_t((ofm.w - 1) * sx + kw) - pl - pr);
    ifm.h = uint32_t(int32_t((ofm.h - 1) * sy + kh) - pt - pb);
    const uint32_t shift = p16(0x4024) & 0x3F;
    const uint64_t mult = u85() ? (payload(0x4024) & 0x7FFFFFFFu) : payload(0x4024);
    uint32_t rmode = 0, dbl = 0;
    output_rounding(&rmode, &dbl);
    for (uint32_t oy = 0; oy < ofm.h; ++oy)
      for (uint32_t ox = 0; ox < ofm.w; ++ox)
        for (uint32_t o = 0; o < ofm.d; ++o) {
          int64_t acc = mode == 0 ? INT64_MIN : 0;
          for (uint32_t ky = 0; ky < kh; ++ky)
            for (uint32_t kx = 0; kx < kw; ++kx) {
              const int64_t iy = int64_t(oy) * sy - pt + ky, ix = int64_t(ox) * sx - pl + kx;
              const uint32_t channels = mode == 2 ? ifm.d : 1;
              for (uint32_t c = 0; c < channels; ++c) {
                int64_t x = 0;   // padding: the zero point
                if (iy >= 0 && ix >= 0 && iy < ifm.h && ix < ifm.w) {
                  int64_t raw = 0;
                  if (!load(ifm, uint32_t(iy), uint32_t(ix), mode == 2 ? c : o, &raw)) return Result::BusError;
                  x = raw - ifm.zp;
                }
                acc = mode == 0 ? std::max(acc, x) : acc + x;
              }
            }
          const int64_t v = finish(ofm, rounded(acc, mult, shift, rmode, dbl) + ofm.zp);
          if (!store(ofm, oy, ox, o, v)) return Result::BusError;
        }
    return Result::Done;
  }

  Result elementwise(uint16_t mode) {
    Map a, b, ofm;
    if (!read_map(&a, 0x010F, 0x4000, 0x010B, 0x010C, 0x010A, 0x4004, 0x0105, 0x0109, false) ||
        !read_map(&b, 0x018F, 0x4080, 0x018B, 0x018C, 0x018A, 0x4084, 0x0185, 0x0189, false) ||
        !read_map(&ofm, 0x011F, 0x4010, 0x011B, 0x011C, 0x011A, 0x4014, 0x0114, 0x0118, true)) {
      return unmodelled("feature map storage, format or transpose");
    }
    if (mode > 4) return unmodelled("elementwise mode");
    const uint32_t bcast2 = p16(0x0180), bcast1 = u85() ? p16(0x0108) : 0;
    if (bcast2 != 0 || bcast1 != 0) return unmodelled("broadcast or scalar");
    if (!activation_supported()) return unmodelled("activation function");
    ofm.w = p16(0x0111) + 1;
    ofm.h = p16(0x0112) + 1;
    ofm.d = p16(0x0113) + 1;
    a.w = b.w = ofm.w;
    a.h = b.h = ofm.h;
    a.d = b.d = ofm.d;
    const uint32_t oshift = p16(0x4024) & 0x3F;
    const uint64_t omult = u85() ? (payload(0x4024) & 0x7FFFFFFFu) : payload(0x4024);
    uint32_t rmode = 0, dbl = 0;
    output_rounding(&rmode, &dbl);
    const uint32_t ifm_precision = p16(0x0105);
    const uint32_t scale_mode = u85() ? 0 : (ifm_precision >> 8) & 3;
    const uint32_t in_mode_u65 = u65_mode((ifm_precision >> 14) & 3);
    for (uint32_t y = 0; y < ofm.h; ++y)
      for (uint32_t x = 0; x < ofm.w; ++x)
        for (uint32_t c = 0; c < ofm.d; ++c) {
          int64_t va = 0, vb = 0;
          if (!load(a, y, x, c, &va) || !load(b, y, x, c, &vb)) return Result::BusError;
          va -= a.zp;
          vb -= b.zp;
          int64_t s = 0;
          if (mode == 1 || mode == 2) {
            if (u85()) {
              const uint32_t pa = p16(0x4025), pb = p16(0x4026);
              va = rounded(va, payload(0x4025) & 0x7FFFFFFFu, pa & 0x3F, (pa >> 13) & 1 ? 1 : 0, (pa >> 6) & 0x1F);
              vb = rounded(vb, payload(0x4026) & 0x7FFFFFFFu, pb & 0x3F, (pb >> 13) & 1 ? 1 : 0, (pb >> 6) & 0x1F);
            } else if (scale_mode == 0) {
              va *= int64_t(payload(0x4025) & 0xFFFF);
              vb *= int64_t(payload(0x4026) & 0xFFFF);
            } else if (scale_mode == 1) {
              va = rounded(va, payload(0x4025), p16(0x4025) & 0x3F, in_mode_u65, 0);
              vb *= int64_t(1) << 19;
            } else {
              vb = rounded(vb, payload(0x4025), p16(0x4025) & 0x3F, in_mode_u65, 0);
              va *= int64_t(1) << 19;
            }
            s = mode == 1 ? va + vb : va - vb;
          } else if (mode == 0) {
            s = va * vb;
          } else {
            s = mode == 3 ? std::min(va, vb) : std::max(va, vb);
          }
          const int64_t v = finish(ofm, rounded(s, omult, oshift, rmode, dbl) + ofm.zp);
          if (!store(ofm, y, x, c, v)) return Result::BusError;
        }
    return Result::Done;
  }

  Result dma_now() {
    const uint32_t src_region = p16(0x0130), dst_region = p16(0x0131);
    if (u85() && ((src_region | dst_region) & 0x800)) return unmodelled("indexed DMA");
    if (src_region & 0x100) return unmodelled("internal DMA source");
    const uint32_t mode = (src_region >> 9) & 3;
    const bool internal = dst_region & 0x100;
    const uint64_t len = wide(0x4032);
    const uint64_t rows = mode >= 1 ? std::max<uint32_t>(1, p16(0x0132)) : 1, planes = mode == 2 ? std::max<uint32_t>(1, p16(0x0133)) : 1;
    const uint64_t src0 = ctx_->region_base(src_region & 7) + wide(0x4030);
    const uint64_t dst0 = internal ? wide(0x4031) : ctx_->region_base(dst_region & 7) + wide(0x4031);
    // Row and plane steps of each side.
    int64_t s_row = int64_t(len), s_plane = 0, d_row = int64_t(len), d_plane = 0;
    if (u85()) {
      auto signed40 = [&](uint16_t code) { return int64_t(wide(code) << 24) >> 24; };
      if (mode >= 1) {
        s_row = signed40(0x4033);
        d_row = signed40(0x4035);
      }
      if (mode == 2) {
        s_plane = signed40(0x4034);
        d_plane = signed40(0x4036);
      }
    } else {
      const uint32_t dst_mode = (dst_region >> 9) & 3;
      const int64_t skip0 = int64_t(wide(0x4033)), skip1 = int64_t(wide(0x4034));
      if (mode >= 1) s_row = int64_t(len) + skip0;
      if (dst_mode >= 1) d_row = int64_t(len) + skip0;
      s_plane = int64_t(rows) * s_row + (mode == 2 ? skip1 : 0);
      d_plane = int64_t(rows) * d_row + (dst_mode == 2 ? skip1 : 0);
      if (mode < 2) s_plane = 0;
      if (dst_mode < 2) d_plane = 0;
    }
    uint64_t lut_origin = 0;
    if (internal) {
      lut_origin = u85() ? 0 : ctx_->shram_bytes - 2048;
      if (!u85() && (dst_region & 0xFF) != 3 && (dst_region & 0xFF) != 1) return unmodelled("internal destination core mask");
    }
    for (uint64_t pl = 0; pl < planes; ++pl)
      for (uint64_t r = 0; r < rows; ++r) {
        const uint64_t from = src0 + uint64_t(int64_t(r) * s_row + int64_t(pl) * (u85() ? s_plane : s_plane));
        const uint64_t to = dst0 + uint64_t(int64_t(r) * d_row + int64_t(pl) * d_plane);
        if (!ctx_->memory_ok(from, len)) return Result::BusError;
        const uint8_t* f = hardware::driver::dma_pointer(from);
        if (internal) {
          if (to < lut_origin || to - lut_origin > 2048 || len > 2048 - (to - lut_origin)) return unmodelled("internal destination outside the LUT");
          for (uint64_t k = 0; k < len; ++k) lut[to - lut_origin + k] = f[k];
          continue;
        }
        if (!ctx_->memory_ok(to, len)) return Result::BusError;
        uint8_t* t = hardware::driver::dma_pointer(to);
        for (uint64_t k = 0; k < len; ++k) t[k] = f[k];
      }
    return Result::Done;
  }

  Context* ctx_ = nullptr;
};

}  // namespace drivertest
