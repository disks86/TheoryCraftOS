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

// A model of PFIFO and PGRAPH executing one channel, on top of the board model (tests/FakeNv50Board.hpp), written from
// docs/Hardware/Nvidia/NV50Tesla.md 9.2, 9.6, 10.4, 11 and not from the unit's code:
//  - a write of USERD IB_PUT (0x8c) runs the IB entries from the model's GET up to PUT: each entry's words are fetched through the
//    channel VM and decoded as 10.4 headers (increasing, non-increasing, long non-increasing whose data may come from the next entry);
//    then IB_GET (0x88) is set to PUT;
//  - the channel VM is walked as 9.2 says (page directory in the instance block, PDE and PTE with the contiguous-run field); a PTE with
//    aperture 0 is VRAM (the board's bytes), 2 or 3 system memory (a host address: the tests' DMA arena maps bus addresses 1:1);
//  - method 0 binds a class by its handle; every method is checked against the generated table for the class and chip (ILLEGAL_MTHD
//    otherwise); the last value of each method is kept;
//  - 3D: QUERY_GET writes the short or long report, CLEAR_BUFFERS fills render target 0 or the depth buffer (block-linear, 9.6: the
//    pitch is the width in bytes aligned to 64, as the surfaces are laid out), CB_DEF / CB_ADDR / CB_DATA write constant buffers,
//    VERTEX_BEGIN_GL / END are counted, index elements are collected;
//  - M2MF: the rectangle copy of 11.7 (linear and tiled sides);
//  - 2D: an unscaled blit from a tiled or linear source to a linear destination, 4-byte pixels.
// Anything the model cannot resolve (an unmapped address, a bad header) is counted in `faults`.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <vector>
#include "FakeNv50Board.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50MethodTable.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"

namespace nv50test {

class FakeNv50Gpu {
 public:
  struct Call {
    uint32_t subchannel, method, data;
  };
  // Where the channel's IB ring is: asked at each kick (the channel is made by the code under test).
  struct Ring {
    uint64_t block = 0;    // the instance block's VRAM address
    uint64_t ib_va = 0;
    uint32_t entries = 0;
  };

  FakeNv50Gpu(FakeNv50Board& board, uint32_t channel, std::function<Ring()> ring, std::map<uint32_t, uint16_t> handles)
      : board_(board), chip_(nv50test::chip(board.chipset)), classes_(hardware::nv_nv50::nv50_gfx_classes(chip_)), ring_(std::move(ring)),
        handles_(std::move(handles)), channel_(channel) {
    const uint64_t userd = 0xc00000 + uint64_t{channel} * 0x2000;
    board_.bar0.define(userd + 0x8c).on_write([this, userd](uint64_t put) {
      ++kicks;
      if (stall) return;
      run(static_cast<uint32_t>(put));
      board_.bar0.poke(userd + 0x88, put);
    });
  }

  // Counters and what was seen.
  int kicks = 0, faults = 0, illegal = 0, unbound = 0, reports = 0, clears = 0, begins = 0, ends = 0, copies = 0, blits = 0;
  bool stall = false;            // the GPU never runs anything (a hung engine)
  bool skip_fence = false;       // QUERY_GET writes nothing
  std::vector<Call> calls;
  std::vector<uint32_t> elements;
  std::map<uint32_t, uint32_t> st[8];
  std::vector<uint32_t> ib_lengths;   // words of every IB entry run
  std::vector<bool> ib_not_main;

  uint32_t get(uint32_t subc, uint32_t method) const {
    auto it = st[subc].find(method);
    return it == st[subc].end() ? 0xdeadbeefu : it->second;
  }
  bool has(uint32_t subc, uint32_t method) const { return st[subc].count(method) != 0; }
  int count(uint32_t subc, uint32_t method) const {
    int n = 0;
    for (const Call& c : calls) n += c.subchannel == subc && c.method == method;
    return n;
  }
  // The index of the first call of a method on a subchannel at or after `from` (SIZE_MAX: none).
  size_t find(uint32_t subc, uint32_t method, size_t from = 0) const {
    for (size_t i = from; i < calls.size(); ++i)
      if (calls[i].subchannel == subc && calls[i].method == method) return i;
    return SIZE_MAX;
  }

  // The host byte behind a channel VA (null when unmapped). `kind` receives the PTE kind.
  uint8_t* translate(uint64_t va, uint32_t* kind = nullptr) {
    const Ring r = ring_();
    const uint64_t pd = r.block + (board_.chipset == 0x50 ? 0x1400 : 0x200);
    const uint64_t pde = board_.vram.read64(pd + (va >> 29) * 8);
    const uint32_t size = pde & 3;
    if (size == 0 || ((pde >> 2) & 3) != 0) return nullptr;
    const uint64_t table = pde & 0x000000fffffff000ull;
    const uint32_t shift = size == 1 ? 16 : (size == 2 ? 14 : 12);
    const uint64_t index = (va & ((1ull << 29) - 1)) >> shift;
    const uint64_t pte = board_.vram.read64(table + index * 8);
    if ((pte & 1) == 0) return nullptr;
    const uint64_t run = 1ull << ((pte >> 7) & 7);
    const uint64_t head = board_.vram.read64(table + (index & ~(run - 1)) * 8);
    if ((head & 1) == 0) return nullptr;
    const uint64_t page = (head & 0x000000fffffff000ull) & ~((1ull << shift) - 1);
    const uint64_t physical = page + ((index & (run - 1)) << shift) + (va & ((1ull << shift) - 1));
    if (kind) *kind = static_cast<uint32_t>((pte >> 40) & 0x7f);
    const uint32_t aperture = (pte >> 4) & 3;
    if (aperture == 0) return physical < board_.vram.size() ? board_.vram.data() + physical : nullptr;
    if (aperture == 1) return nullptr;
    return reinterpret_cast<uint8_t*>(physical);   // system memory: the arena's bus addresses are host addresses
  }
  bool read8(uint64_t va, uint8_t* out) {
    uint8_t* p = translate(va);
    if (!p) return ++faults, false;
    *out = *p;
    return true;
  }
  void write8(uint64_t va, uint8_t v) {
    uint8_t* p = translate(va);
    if (!p) return void(++faults);
    *p = v;
  }
  uint32_t read32(uint64_t va) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      uint8_t b = 0;
      (void)read8(va + i, &b);
      v |= uint32_t{b} << (8 * i);
    }
    return v;
  }
  void write32(uint64_t va, uint32_t v) {
    for (int i = 0; i < 4; ++i) write8(va + i, static_cast<uint8_t>(v >> (8 * i)));
  }
  // A byte of a block-linear surface whose rows are `pitch` bytes (9.6).
  uint64_t tiled(uint64_t base, uint32_t pitch, uint32_t rows, uint32_t tile_mode, uint32_t x, uint32_t y) {
    hardware::nv_nv50::Nv50Level level;
    level.pitch = pitch;
    level.rows = rows;
    level.tile_mode = tile_mode;
    uint64_t offset = 0;
    if (!hardware::nv_nv50::nv50_block_linear_offset(level, x, y, 0, &offset)) return ++faults, base;
    return base + offset;
  }

 private:
  uint64_t addr(uint32_t subc, uint32_t high, uint32_t low) { return (uint64_t{get(subc, high)} << 32) | get(subc, low); }

  void run(uint32_t put) {
    const Ring r = ring_();
    if (r.entries == 0 || put >= r.entries) return void(++faults);
    while (get_ != put) {
      const uint32_t w0 = read32(r.ib_va + uint64_t{get_} * 8), w1 = read32(r.ib_va + uint64_t{get_} * 8 + 4);
      const uint64_t address = (w0 & ~3u) | (uint64_t{w1 & 0xff} << 32);
      const uint32_t words = (w1 >> 10) & 0x1fffff;
      if (words == 0) ++faults;
      ib_lengths.push_back(words);
      ib_not_main.push_back((w1 >> 9) & 1);
      for (uint32_t i = 0; i < words; ++i) word(read32(address + uint64_t{i} * 4));
      get_ = (get_ + 1) % r.entries;
    }
  }

  // The 10.4 decoder, one word at a time (a long non-increasing write's data may lie in the next IB entry).
  void word(uint32_t w) {
    if (state_ == State::Header) {
      subc_ = (w >> 13) & 7;
      method_ = w & 0x1ffc;
      const uint32_t count = (w >> 18) & 0x7ff;
      if ((w >> 29) == 2) {
        incr_ = false, left_ = count;
      } else if ((w & 0xe0030000u) == 0x00030000u && count == 0) {
        incr_ = false;
        state_ = State::Count;
        return;
      } else if ((w >> 29) == 0) {
        incr_ = true, left_ = count;
      } else {
        return void(++faults);
      }
      if (left_ == 0) return void(++faults);
      state_ = State::Data;
      return;
    }
    if (state_ == State::Count) {
      left_ = w;
      state_ = left_ == 0 ? State::Header : State::Data;
      if (left_ == 0) ++faults;
      return;
    }
    method_call(subc_, method_, w);
    if (incr_) method_ += 4;
    if (--left_ == 0) state_ = State::Header;
  }

  void method_call(uint32_t subc, uint32_t method, uint32_t data) {
    namespace n = hardware::nv_nv50;
    calls.push_back({subc, method, data});
    if (method == 0) {
      auto it = handles_.find(data);
      bound_[subc] = it == handles_.end() ? 0 : it->second;
      if (bound_[subc] == 0) ++unbound;
      st[subc][0] = data;
      return;
    }
    if (bound_[subc] == 0) return void(++unbound);
    const Optional<n::Nv50MethodClass> cls = n::nv50_method_class(chip_, bound_[subc]);
    if (!cls.has_value() || !n::nv50_method_lookup(*cls, classes_.tag, method).has_value()) {
      printf("illegal method 0x%04x on class %04x\n", method, bound_[subc]);
      return void(++illegal);
    }
    st[subc][method] = data;
    switch (*cls) {
      case n::Nv50MethodClass::ThreeD: three_d(subc, method, data); break;
      case n::Nv50MethodClass::TwoD: two_d(subc, method); break;
      case n::Nv50MethodClass::M2mf: m2mf(subc, method); break;
      default: break;
    }
  }

  void three_d(uint32_t subc, uint32_t method, uint32_t data) {
    namespace d3 = hardware::nv_nv50::mthd_d3;
    if (method == d3::CB_DEF_SET) cb_base_[(data >> 16) & 0x7f] = addr(subc, d3::CB_DEF_ADDRESS_HIGH, d3::CB_DEF_ADDRESS_LOW);
    if (method == d3::CB_ADDR) cb_slot_ = data & 0x7f, cb_id_ = (data >> 8) & 0x3fff;
    if (method == d3::CB_DATA) write32(cb_base_[cb_slot_] + uint64_t{cb_id_++} * 4, data);
    if (method == d3::QUERY_GET && !skip_fence) {
      ++reports;
      const uint64_t a = addr(subc, d3::QUERY_ADDRESS_HIGH, d3::QUERY_ADDRESS_LOW);
      write32(a, get(subc, d3::QUERY_SEQUENCE));
      if ((data & (1u << 28)) == 0) write32(a + 4, 0), write32(a + 8, 0), write32(a + 12, 0);
    }
    if (method == d3::VERTEX_BEGIN_GL) ++begins;
    if (method == d3::VERTEX_END_GL) ++ends;
    if (method == d3::VB_ELEMENT_U32) elements.push_back(data);
    if (method == d3::VB_ELEMENT_U16) elements.push_back(data & 0xffff), elements.push_back(data >> 16);
    if (method == d3::CLEAR_BUFFERS) clear(subc, data);
  }

  static uint8_t unorm8(uint32_t bits) {
    float f;
    __builtin_memcpy(&f, &bits, 4);
    f = f < 0 ? 0 : (f > 1 ? 1 : f);
    return static_cast<uint8_t>(f * 255.0f + 0.5f);
  }
  void clear(uint32_t subc, uint32_t data) {
    namespace d3 = hardware::nv_nv50::mthd_d3;
    namespace fmt = hardware::nv_nv50::fmt;
    ++clears;
    if (data & 0x3c) {
      const uint64_t base = addr(subc, d3::RT_ADDRESS_HIGH, d3::RT_ADDRESS_HIGH + 4);
      const uint32_t format = get(subc, d3::RT_FORMAT), width = get(subc, d3::RT_HORIZ), height = get(subc, d3::RT_VERT);
      const uint32_t mode = get(subc, d3::RT_TILE_MODE);
      const uint8_t r = unorm8(get(subc, d3::CLEAR_COLOR)), g = unorm8(get(subc, d3::CLEAR_COLOR + 4)), b = unorm8(get(subc, d3::CLEAR_COLOR + 8)),
                    a = unorm8(get(subc, d3::CLEAR_COLOR + 12));
      const uint8_t bytes[4] = {format == fmt::SURFACE_FORMAT_BGRA8_UNORM ? b : r, g, format == fmt::SURFACE_FORMAT_BGRA8_UNORM ? r : b, a};
      if ((width & 0x80000000u) != 0) return void(++faults);   // the model clears tiled targets only
      const uint32_t pitch = (width * 4 + 63) & ~63u;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
          for (uint32_t k = 0; k < 4; ++k) write8(tiled(base, pitch, height, mode, x * 4 + k, y), bytes[k]);
    }
    if (data & 1) {
      const uint64_t base = addr(subc, d3::ZETA_ADDRESS_HIGH, d3::ZETA_ADDRESS_HIGH + 4);
      const uint32_t width = get(subc, d3::ZETA_HORIZ), height = get(subc, d3::ZETA_HORIZ + 4), mode = get(subc, d3::ZETA_TILE_MODE);
      const uint32_t pitch = (width * 4 + 63) & ~63u, depth = get(subc, d3::CLEAR_DEPTH);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const uint64_t at = tiled(base, pitch, height, mode, x * 4, y);
          write32(at, depth);
        }
    }
  }

  bool side(uint32_t subc, bool in, uint32_t x, uint32_t line, uint64_t* out) {
    namespace mf = hardware::nv_nv50::mthd_m2mf;
    const uint64_t base = (uint64_t{get(subc, in ? mf::OFFSET_IN_HIGH : mf::OFFSET_OUT_HIGH)} << 32) | get(subc, in ? mf::OFFSET_IN : mf::OFFSET_OUT);
    if (get(subc, in ? mf::LINEAR_IN : mf::LINEAR_OUT) == 1) {
      *out = base + uint64_t{get(subc, in ? mf::PITCH_IN : mf::PITCH_OUT)} * line + x;
      return true;
    }
    const uint32_t pos = get(subc, in ? mf::TILING_POSITION_IN : mf::TILING_POSITION_OUT);
    *out = tiled(base, get(subc, in ? mf::TILING_PITCH_IN : mf::TILING_PITCH_OUT), get(subc, in ? mf::TILING_HEIGHT_IN : mf::TILING_HEIGHT_OUT),
                 get(subc, in ? mf::TILING_MODE_IN : mf::TILING_MODE_OUT), (pos & 0xffff) + x, (pos >> 16) + line);
    return true;
  }
  void m2mf(uint32_t subc, uint32_t method) {
    namespace mf = hardware::nv_nv50::mthd_m2mf;
    if (method != mf::BUF_NOTIFY) return;
    ++copies;
    if (get(subc, mf::FORMAT) != 0x101) return void(++faults);
    const uint32_t length = get(subc, mf::LINE_LENGTH_IN), lines = get(subc, mf::LINE_COUNT);
    for (uint32_t l = 0; l < lines; ++l)
      for (uint32_t x = 0; x < length; ++x) {
        uint64_t src = 0, dst = 0;
        uint8_t b = 0;
        if (!side(subc, true, x, l, &src) || !side(subc, false, x, l, &dst)) return void(++faults);
        if (read8(src, &b)) write8(dst, b);
      }
  }

  void two_d(uint32_t subc, uint32_t method) {
    namespace d2 = hardware::nv_nv50::mthd_d2;
    if (method != d2::BLIT_SRC_Y_INT) return;
    ++blits;
    const uint64_t src = addr(subc, d2::SRC_ADDRESS_HIGH, d2::SRC_ADDRESS_LOW), dst = addr(subc, d2::DST_ADDRESS_HIGH, d2::DST_ADDRESS_LOW);
    if (get(subc, d2::DST_LINEAR) != 1) return void(++faults);
    const uint32_t w = get(subc, d2::BLIT_DST_W), h = get(subc, d2::BLIT_DST_H), dpitch = get(subc, d2::DST_PITCH);
    const bool src_linear = get(subc, d2::SRC_LINEAR) == 1;
    const uint32_t swidth = get(subc, d2::SRC_WIDTH), sheight = get(subc, d2::SRC_HEIGHT);
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        const uint64_t from = src_linear ? src + uint64_t{get(subc, d2::SRC_PITCH)} * y + x * 4
                                         : tiled(src, (swidth * 4 + 63) & ~63u, sheight, get(subc, d2::SRC_BLOCK_DIMENSIONS), x * 4, y);
        write32(dst + uint64_t{dpitch} * y + x * 4, read32(from));
      }
  }

  enum class State { Header, Count, Data };
  FakeNv50Board& board_;
  hardware::nv_nv50::Nv50Chip chip_;
  hardware::nv_nv50::Nv50GfxClasses classes_;
  std::function<Ring()> ring_;
  std::map<uint32_t, uint16_t> handles_;
  uint32_t channel_;
  uint32_t get_ = 0;
  State state_ = State::Header;
  uint32_t subc_ = 0, method_ = 0, left_ = 0;
  bool incr_ = true;
  uint16_t bound_[8] = {};
  uint64_t cb_base_[128] = {};
  uint32_t cb_slot_ = 0, cb_id_ = 0;
};

}  // namespace nv50test
