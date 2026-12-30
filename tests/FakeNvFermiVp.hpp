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

// A model of the three Fermi video engines behind the host of FakeNvFermiGpu.hpp, as NVC0Fermi.Video.md and NVE0Kepler.Video.md 3-8
// describe their method interface (the firmware's decoding itself is not modelled):
//  - the objects bound by SET_OBJECT on subchannels 5, 6, 7 (any other subchannel or handle is counted as an error), the codec and
//    timeout methods, the semaphore methods 0x240-0x248 released at EXECUTE (0x300) when its data is 1;
//  - BSP: reads the stream parameters (+0x100: length) and the raw stream (+0x700) of the bitstream buffer named by 0x0400, checks the end
//    sequence of Kepler 5.1, takes the sum of the stream's bytes (without the end sequence) as the picture's tag and writes its sequence
//    and status 2 into the status area (0x070c);
//  - VP: checks that BSP ran for the same sequence and that no reference slot (0x0730, 0x0734, 0x0400...) is the target (but for an
//    MPEG second field, or an H.264 picture whose VP parameters (0x0710) carry the second-field bit), records the run, and "decodes": the
//    target slot (0x072c) takes the picture's tag; the status area gets VP's
//    sequence, status and stage 0xff;
//  - PPP: converts the target slot (0x0708, the sizes of 0x0704) into a frame of its tag (each luma byte tag + x + 3y, each Cb
//    tag * 2 + x, each Cr tag * 3 + y) in the two output surfaces of Kepler 8 (0x0718/0x071c
//    luma layers, 0x0720/0x0724 chroma), each layer one field, block linear with 2-GOB blocks, addressed here independently of the driver;
//  - the host ACQ_GEQ semaphores (0x10-0x1c, operation 4): counted, and counted as out of order when the word is below the payload (the
//    model runs every method at once, so a correct order never waits).
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeNvFermiGpu.hpp"

namespace nvfermitest {

struct FakeFermiVpRun {
  uint32_t channel = 0, sequence = 0, codec = 0;
  uint32_t tag = 0;
  uint32_t target = 0;            // the target slot's address (>> 8)
  uint32_t refs[16] = {};         // the reference words as given
  uint32_t ref_count = 0;
  uint32_t slices = 0;            // H.264: 0x0438
  uint32_t h264_flags = 0;        // H.264: word 0x30 of the VP picture parameters (bit 5 field picture, 6 bottom, 7 second field)
};

class FakeFermiVp {
 public:
  explicit FakeFermiVp(FakeFermiBoard& board) : board_(board) {}
  void install() {
    board_.host.on_method = [this](uint32_t channel, uint32_t subc, uint32_t method, uint32_t value) { run(channel, subc, method, value); };
  }

  std::vector<FakeFermiVpRun> runs;   // VP runs in order
  uint32_t errors = 0;                // methods on unbound subchannels, bad end sequences, bad references, unknown addresses
  uint32_t bsp_runs = 0, vp_runs = 0, ppp_runs = 0;
  uint32_t acquires = 0, out_of_order = 0;
  uint32_t vp_status = 1;             // VP's frame status written (above 1: a decoding error)
  bool drop_ppp_semaphore = false;    // PPP releases nothing (a lost stage)
  bool skip_bsp_status = false;

  uint32_t bound(uint32_t channel, uint32_t subc) const {
    auto it = channels_.find(channel);
    return it == channels_.end() ? 0 : it->second.object[subc & 7];
  }
  uint32_t codec(uint32_t channel, uint32_t subc) const {
    auto it = channels_.find(channel);
    return it == channels_.end() ? 0 : it->second.m[subc & 7][0x200 >> 2];
  }

 private:
  struct Channel {
    uint32_t object[8] = {};
    uint32_t m[8][0x800 >> 2] = {};
    uint32_t host_upper = 0, host_lower = 0, host_payload = 0;
    uint32_t bsp_sequence = 0, bsp_tag = 0;
    std::map<uint32_t, uint32_t> slot_tag;   // slot address (>> 8) -> the tag decoded into it
  };

  uint8_t* byte(uint32_t channel, uint64_t va) {
    hardware::nv_fermi::NvFermiVm* vm = board_.host.channel_vm(channel);
    return vm == nullptr ? nullptr : board_.host.byte_pointer(*vm, va);
  }
  bool read32(uint32_t channel, uint64_t va, uint32_t* out) {
    uint32_t v = 0;
    for (uint32_t k = 0; k < 4; ++k) {
      const uint8_t* b = byte(channel, va + k);
      if (b == nullptr) return false;
      v |= uint32_t{*b} << (8 * k);
    }
    *out = v;
    return true;
  }
  bool write8(uint32_t channel, uint64_t va, uint8_t value) {
    uint8_t* b = byte(channel, va);
    if (b == nullptr) return false;
    *b = value;
    return true;
  }
  void write32(uint32_t channel, uint64_t va, uint32_t value) {
    if (!board_.host.write32(channel, va, value)) ++errors;
  }
  void release(uint32_t channel, uint32_t subc) {
    Channel& c = channels_[channel];
    const uint64_t va = (uint64_t{c.m[subc][0x240 >> 2] & 0xff} << 32) | c.m[subc][0x244 >> 2];
    write32(channel, va, c.m[subc][0x248 >> 2]);
  }

  void run(uint32_t channel, uint32_t subc, uint32_t method, uint32_t value) {
    Channel& c = channels_[channel];
    if (method < 0x100) {   // host methods
      if (method == 0x10) c.host_upper = value;
      if (method == 0x14) c.host_lower = value;
      if (method == 0x18) c.host_payload = value;
      if (method == 0x1c && (value & 7) == 4) {
        ++acquires;
        uint32_t word = 0;
        if (!read32(channel, (uint64_t{c.host_upper & 0xff} << 32) | c.host_lower, &word)) ++errors;
        else if (word < c.host_payload) ++out_of_order;
      }
      if (method == 0) {
        const uint32_t expected = subc == 5 ? 0x000390b1 : subc == 6 ? 0x000190b2 : subc == 7 ? 0x000290b3 : 0;
        if (value != expected) ++errors;
        c.object[subc & 7] = value;
      }
      return;
    }
    if (c.object[subc & 7] == 0) {
      ++errors;
      return;
    }
    if (method < 0x800) c.m[subc][method >> 2] = value;
    if (method != 0x300) return;
    if (subc == 5) bsp(channel, c);
    if (subc == 6) vp(channel, c);
    if (subc == 7) ppp(channel, c);
    if (value == 1 && !(subc == 7 && drop_ppp_semaphore)) release(channel, subc);
  }

  void bsp(uint32_t channel, Channel& c) {
    ++bsp_runs;
    const uint32_t* m = c.m[5];
    const uint64_t bits = uint64_t{m[0x400 >> 2]} << 8;
    if (m[0x704 >> 2] != m[0x400 >> 2] + 1 || m[0x708 >> 2] != m[0x400 >> 2] + 7 || m[0x70c >> 2] != m[0x400 >> 2] + 5) ++errors;
    uint32_t length = 0;
    if (!read32(channel, bits + 0x100, &length) || length < 16) {
      ++errors;
      return;
    }
    // The end sequence (Kepler 5.1): marker, 0, marker, 0.
    uint32_t e[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
      if (!read32(channel, bits + 0x700 + length - 16 + i * 4, &e[i])) ++errors;
    }
    if (e[1] != 0 || e[3] != 0 || e[0] != e[2] || (e[0] != 0xb7010000 && e[0] != 0x0b010000 && e[0] != 0x0a010000)) ++errors;
    uint32_t tag = 0;
    for (uint32_t i = 0; i < length - 16; ++i) {
      const uint8_t* b = byte(channel, bits + 0x700 + i);
      if (b == nullptr) {
        ++errors;
        return;
      }
      tag += *b;
    }
    c.bsp_sequence = m[0x710 >> 2];
    c.bsp_tag = tag & 0xff;
    if (skip_bsp_status) return;
    const uint64_t status = uint64_t{m[0x70c >> 2]} << 8;
    write32(channel, status + 0x000, c.bsp_sequence);
    write32(channel, status + 0x008 + (c.bsp_sequence & 15) * 4, 2);
  }

  void vp(uint32_t channel, Channel& c) {
    ++vp_runs;
    const uint32_t* m = c.m[6];
    FakeFermiVpRun r;
    r.channel = channel;
    r.sequence = m[0x704 >> 2];
    r.codec = c.m[6][0x200 >> 2];
    r.tag = c.bsp_tag;
    r.target = m[0x72c >> 2];
    r.slices = m[0x438 >> 2];
    const bool h264 = r.codec == 3;
    if (c.bsp_sequence != r.sequence) ++errors;   // BSP of this frame first
    // References: the null slot (one past the slots a layout holds: never written) or a decoded slot other than the target.
    r.refs[0] = m[0x730 >> 2];
    r.refs[1] = m[0x734 >> 2];
    r.ref_count = 2;
    if (h264) {
      for (uint32_t i = 2; i < 16; ++i) r.refs[i] = m[(0x400 >> 2) + (i - 2)];
      r.ref_count = 16;
    }
    if (h264 && !read32(channel, (uint64_t{m[0x710 >> 2]} << 8) + 0x30, &r.h264_flags)) ++errors;
    // A reference naming the target: only a second field may (it predicts from its own frame's first field, already in the slot); for
    // H.264 the VP parameters must say so.
    for (uint32_t i = 0; i < r.ref_count; ++i) {
      const bool own_frame = (!h264 || (r.h264_flags & 0x80) != 0) && c.slot_tag.count(r.target) != 0;
      if (r.refs[i] == r.target && !own_frame) ++errors;
    }
    c.slot_tag[r.target] = r.tag;
    runs.push_back(r);
    const uint64_t status = uint64_t{m[0x724 >> 2]} << 8;
    write32(channel, status + 0x100, r.sequence);
    write32(channel, status + 0x108 + (r.sequence & 15) * 4, vp_status);
    write32(channel, status + 0x168, 0xff);
  }

  // Byte (x, y) of a layer `pitch` bytes wide in block linear with 2-GOB blocks: GOBs of 64 bytes x 8 rows, a block two GOBs high.
  static uint64_t tiled(uint32_t pitch, uint32_t x, uint32_t y) {
    const uint64_t block = uint64_t{y / 16} * (pitch / 64) + x / 64;
    return block * 1024 + ((y % 16) / 8) * 512 + (y % 8) * 64 + x % 64;
  }

  void ppp(uint32_t channel, Channel& c) {
    ++ppp_runs;
    const uint32_t* m = c.m[7];
    const uint32_t slot = m[0x708 >> 2];
    const uint32_t mb_w = m[0x704 >> 2] & 0xff, mb_h = (m[0x704 >> 2] >> 8) & 0xff;
    const uint32_t width = mb_w * 16, height = mb_h * 16;
    auto it = c.slot_tag.find(slot);
    if (it == c.slot_tag.end()) {
      ++errors;
      return;
    }
    const uint32_t tag = it->second;
    const uint32_t luma_pitch = (width + 63) & ~63u, chroma_pitch = luma_pitch;
    const uint64_t luma[2] = {uint64_t{m[0x718 >> 2]} << 8, uint64_t{m[0x71c >> 2]} << 8};
    const uint64_t chroma[2] = {uint64_t{m[0x720 >> 2]} << 8, uint64_t{m[0x724 >> 2]} << 8};
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        if (!write8(channel, luma[y & 1] + tiled(luma_pitch, x, y >> 1), static_cast<uint8_t>(tag + x + 3 * y))) {
          ++errors;
          return;
        }
      }
    }
    for (uint32_t y = 0; y < height / 2; ++y) {
      for (uint32_t x = 0; x < width / 2; ++x) {
        const uint64_t at = chroma[y & 1] + tiled(chroma_pitch, 2 * x, y >> 1);
        if (!write8(channel, at, static_cast<uint8_t>(tag * 2 + x)) || !write8(channel, at + 1, static_cast<uint8_t>(tag * 3 + y))) {
          ++errors;
          return;
        }
      }
    }
  }

  FakeFermiBoard& board_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace nvfermitest
