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

// A model of the parts of two engines the 3D device (NvMaxwellGraphicsDevice) relies on, installed as FakeNvMaxwellHost::engine:
//   - the copy class (MAXWELL_DMA_COPY_A and later, MethodsOther.md): LAUNCH_DMA of a multi-line copy between pitch and block-linear
//     surfaces, with the state of OFFSET_IN/OUT, PITCH_IN/OUT, LINE_LENGTH_IN, LINE_COUNT and SET_SRC/DST_BLOCK_SIZE / WIDTH / HEIGHT /
//     ORIGIN (widths and x in bytes);
//   - the 3D class: CLEAR_SURFACE of colour target 0 (A8R8G8B8 0xcf, A8B8G8R8 0xd5: SET_COLOR_CLEAR_VALUE as unorm8) and of the depth
//     target (ZF32 0x0a: SET_Z_CLEAR_VALUE), over the whole surface.
// Block-linear surfaces are modelled with one-GOB blocks only (other block sizes are recorded as errors): a GOB is 64 bytes by 8 rows,
// GOBs follow each other along a row of GOBs, rows of GOBs follow each other. The byte order inside a GOB is not modelled (no document
// gives the hardware's swizzle): bytes sit row after row in it. The model therefore proves that the device always reaches block-linear
// bytes through an engine, with consistent pitches, and never by the CPU; it cannot prove the swizzle.
#pragma once
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "FakeNvMaxwellHost.hpp"

namespace nvmtest {

class FakeNvMaxwellEngines {
 public:
  explicit FakeNvMaxwellEngines(FakeNvMaxwellHost& host) : host_(host) {
    host_.engine = [this](const FakeNvMaxwellHost::Method& m, uint64_t pdb) { method(m, pdb); };
  }
  ~FakeNvMaxwellEngines() { host_.engine = nullptr; }

  // The offset of byte x of row y in a block-linear surface whose rows of GOBs are `pitch` bytes wide (a multiple of 64).
  static uint64_t bl_offset(uint32_t pitch, uint32_t x, uint32_t y) {
    return uint64_t{y / 8} * pitch * 8 + uint64_t{x / 64} * 512 + uint64_t{y % 8} * 64 + x % 64;
  }
  // `bytes` at `va` in the space of the last engine call (byte by byte through the page tables); empty where something is not mapped.
  std::vector<uint8_t> read(uint64_t va, uint64_t bytes) {
    std::vector<uint8_t> out;
    for (uint64_t i = 0; i < bytes; ++i) {
      uint8_t* p = host_.gpu_memory(pdb_, va + i, 1, false);
      if (!p) return {};
      out.push_back(*p);
    }
    return out;
  }

  struct Copy {
    uint64_t src = 0, dst = 0;
    bool src_pitch = false, dst_pitch = false;
    uint32_t line = 0, lines = 0;
  };
  std::vector<Copy> copies;
  uint32_t colour_clears = 0, depth_clears = 0;
  std::vector<std::string> errors;

 private:
  uint32_t get(uint32_t channel, uint32_t method) const {
    auto it = state_.find((uint64_t{channel} << 32) | method);
    return it == state_.end() ? 0 : it->second;
  }
  bool put8(uint64_t va, uint8_t v) {
    uint8_t* p = host_.gpu_memory(pdb_, va, 1, true);
    if (!p) return false;
    *p = v;
    return true;
  }
  void method(const FakeNvMaxwellHost::Method& m, uint64_t pdb) {
    pdb_ = pdb;
    state_[(uint64_t{m.channel} << 32) | m.method] = m.data;
    const bool copy = (m.klass & 0xff) == 0xb5, three_d = (m.klass & 0xff) == 0x97;
    if (copy && m.method == 0x0300) launch_dma(m.channel, m.data);
    if (three_d && m.method == 0x19d0) clear_surface(m.channel, m.data);
  }

  void launch_dma(uint32_t c, uint32_t launch) {
    Copy k;
    k.src = (uint64_t{get(c, 0x400) & 0x1ffff} << 32) | get(c, 0x404);
    k.dst = (uint64_t{get(c, 0x408) & 0x1ffff} << 32) | get(c, 0x40c);
    k.src_pitch = (launch >> 7) & 1;
    k.dst_pitch = (launch >> 8) & 1;
    k.line = get(c, 0x418);
    k.lines = get(c, 0x41c);
    copies.push_back(k);
    if ((launch & 3) == 0 || !((launch >> 9) & 1)) {
      errors.push_back("LAUNCH_DMA: not a multi-line transfer");
      return;
    }
    const uint32_t pitch_in = get(c, 0x410), pitch_out = get(c, 0x414);
    // A block-linear side: one-GOB blocks, GOB height FERMI_8, its width (bytes) and height cover the lines, origin 0.
    auto check_bl = [&](uint32_t base, const char* side) {
      const uint32_t block = get(c, base), width = get(c, base + 4), height = get(c, base + 8);
      if ((block & 0xfff) != 0 || ((block >> 12) & 0xf) != 1) errors.push_back(std::string(side) + ": block size not one GOB of 8 rows");
      if (width % 64 != 0 || width < k.line || height < k.lines) errors.push_back(std::string(side) + ": surface smaller than the copy");
      if (get(c, base + 0x14) != 0) errors.push_back(std::string(side) + ": origin not 0");
      return width;
    };
    const uint32_t src_width = k.src_pitch ? 0 : check_bl(0x728, "source");
    const uint32_t dst_width = k.dst_pitch ? 0 : check_bl(0x70c, "destination");
    for (uint32_t y = 0; y < k.lines; ++y)
      for (uint32_t x = 0; x < k.line; ++x) {
        const uint64_t from = k.src + (k.src_pitch ? uint64_t{y} * pitch_in + x : bl_offset(src_width, x, y));
        const uint64_t to = k.dst + (k.dst_pitch ? uint64_t{y} * pitch_out + x : bl_offset(dst_width, x, y));
        uint8_t* p = host_.gpu_memory(pdb_, from, 1, false);
        if (!p || !put8(to, *p)) {
          errors.push_back("LAUNCH_DMA: an address not mapped");
          return;
        }
      }
  }

  void clear_surface(uint32_t c, uint32_t v) {
    if ((v >> 6) & 0xf) errors.push_back("CLEAR_SURFACE of a target other than 0");
    if ((v & 0x3c) && (get(c, 0x121c) & 0xf) >= 1) {
      const uint64_t va = (uint64_t{get(c, 0x800) & 0xff} << 32) | get(c, 0x804);
      const uint32_t width = get(c, 0x808), height = get(c, 0x80c), format = get(c, 0x810), memory = get(c, 0x814);
      if ((memory & 0xfff) != 0 || ((memory >> 12) & 1) != 0) errors.push_back("colour target not block-linear with one-GOB blocks");
      if (format != 0xcf && format != 0xd5) errors.push_back("colour target format " + std::to_string(format));
      uint8_t rgba[4];
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t bits = get(c, 0xd80 + 4 * i);
        float f;
        memcpy(&f, &bits, 4);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        rgba[i] = static_cast<uint8_t>(f * 255.0f + 0.5f);
      }
      const uint8_t bytes[4] = {format == 0xcf ? rgba[2] : rgba[0], rgba[1], format == 0xcf ? rgba[0] : rgba[2], rgba[3]};
      // The enable bit of each byte's component: R 2, G 3, B 4, A 5.
      const uint32_t enable[4] = {format == 0xcf ? 4u : 2u, 3u, format == 0xcf ? 2u : 4u, 5u};
      const uint32_t pitch = (width * 4 + 63) & ~63u;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width * 4; ++x) {
          if (!((v >> enable[x % 4]) & 1)) continue;
          if (!put8(va + bl_offset(pitch, x, y), bytes[x % 4])) {
            errors.push_back("CLEAR_SURFACE: colour target not mapped");
            return;
          }
        }
      ++colour_clears;
    }
    if ((v & 1) && get(c, 0x1538) == 1) {
      const uint64_t va = (uint64_t{get(c, 0xfe0) & 0xff} << 32) | get(c, 0xfe4);
      const uint32_t width = get(c, 0x1228), height = get(c, 0x122c);
      if (get(c, 0xfe8) != 0x0a) errors.push_back("depth target not ZF32");
      const uint32_t z = get(c, 0xd90);
      const uint32_t pitch = (width * 4 + 63) & ~63u;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width * 4; ++x)
          if (!put8(va + bl_offset(pitch, x, y), static_cast<uint8_t>(z >> (8 * (x % 4))))) {
            errors.push_back("CLEAR_SURFACE: depth target not mapped");
            return;
          }
      ++depth_clears;
    }
  }

  FakeNvMaxwellHost& host_;
  uint64_t pdb_ = 0;
  std::map<uint64_t, uint32_t> state_;
};

}  // namespace nvmtest
