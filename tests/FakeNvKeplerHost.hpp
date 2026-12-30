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

// The host and a copy engine of a Kepler GPU, as far as a test needs them to run a channel (docs/Hardware/Nvidia/NVE0Kepler.md 10.2,
// 10.6, 10.7, 10.8, 13.1 and NVE0Kepler.MethodsOther.md), written from the document and not from the unit's code: run() reads GP_PUT
// from the channel's USERD (BAR1 buffer of FakeNvKeplerVram), finds the ring through RAMFC GP_BASE in the instance block and the channel
// VM through the block's page directory, fetches each GPFIFO entry and its push segment through that VM, decodes the method headers of
// 10.7, keeps the class bound to each subchannel, runs the host semaphores (SEMAPHOREA-D release with the 16-byte or 4-byte report,
// ACQUIRE / ACQ_GEQ / ACQ_AND checked and stalling when unmet), NON_STALL_INTERRUPT and SET_REFERENCE, and on a 0xa0b5 subchannel the
// copy of LAUNCH_DMA between pitch and block-linear surfaces with its semaphore release; on a KEPLER_COMPUTE_A/B subchannel (11.7) SEND_SIGNALING_PCAS_B with
// SCHEDULE reads the 256-byte QMD at SEND_PCAS_A << 8 through the VM and records it in `qmds` (the work itself is not run), and
// WAIT_FOR_IDLE is counted in `serializes`. On a KEPLER_A/B subchannel (0xa097 / 0xa197, NVE0Kepler.Methods3D.md) it keeps every method's
// last value, runs LOAD_CONSTANT_BUFFER_OFFSET / LOAD_CONSTANT_BUFFER into the buffer SET_CONSTANT_BUFFER_SELECTOR names, CLEAR_SURFACE on
// an A8R8G8B8 / A8B8G8R8 colour target or a ZF32 depth target inside the surface clip (block-linear: 64-byte by 8-row GOBs, BLOCK_HEIGHT
// GOBs a block, rows of a GOB 64 bytes apart, the layout a mapping with the surface's kind shows the CPU, NVE0Kepler.md 9.8), and the
// one-word release of SET_REPORT_SEMAPHORE_D; each DRAW_VERTEX_ARRAY / DRAW_INDEX_BUFFER inside BEGIN / END is recorded in `draws` with
// the state it draws with (nothing is rasterised). Then it writes GP_GET.
//
// Assumptions of this model: a block-linear side of a copy is one GOB wide and deep with 8-row GOBs (the Kepler layout of 9.8, layer 0;
// anything else is counted in `unsupported` and copies nothing); remapping is not modelled (counted the same way); the 16-byte report's time is `timestamp`. A method on an unbound subchannel or of
// an unknown class is counted in `errors`, unless `other_class` (a model of another engine, FakeNvKeplerVp.hpp) takes it.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <optional>
#include <vector>
#include "FakeNvKeplerVram.hpp"

namespace nvktest {

class FakeNvKeplerHost {
 public:
  FakeNvKeplerHost(FakeNvKeplerVram& vram, uint64_t instance, uint64_t userd_bar1) : vram_(vram), instance_(instance), userd_(userd_bar1) {}

  uint64_t timestamp = 0x0000001234567890ull;
  int errors = 0;
  int unsupported = 0;
  int non_stall = 0;
  int launches = 0;
  int serializes = 0;
  std::vector<std::vector<uint32_t>> qmds;                // every QMD a compute launch scheduled, as read at the launch
  bool stalled = false;
  std::vector<std::pair<uint32_t, uint32_t>> methods;   // (subchannel << 16 | method, data), every method seen
  // A class method (0x0100 and up) of a class this model does not know: (host, class, method, data); false counts it in `errors`.
  std::function<bool(FakeNvKeplerHost&, uint32_t, uint32_t, uint32_t)> other_class;
  uint32_t bound_class(uint32_t subc) const {
    const auto it = bound_.find(subc);
    return it == bound_.end() ? 0 : it->second;
  }

  // One draw of the 3D class, as BEGIN, the draw method and the state at that point give it.
  struct Draw {
    uint32_t topology = 0;
    bool indexed = false;
    bool first_instance = false;          // BEGIN INSTANCE_ID FIRST (else SUBSEQUENT)
    uint32_t first = 0, count = 0;
    uint32_t base_vertex = 0, base_instance = 0;
    uint32_t index_size = 0;              // SET_INDEX_BUFFER_E
    uint64_t index_address = 0;
    uint32_t vertex_program = 0, pixel_program = 0;   // SET_PIPELINE_PROGRAM of pipelines 1 and 5 (0: disabled)
    uint64_t stream0 = 0;                 // SET_VERTEX_STREAM_A_LOCATION 0
    uint32_t stream0_format = 0;
    uint32_t attribute0 = 0;
  };
  std::vector<Draw> draws;
  int clears = 0;
  int reports = 0;
  int constant_words = 0;
  uint32_t threed(uint32_t method) const {
    const auto it = threed_state_.find(method);
    return it == threed_state_.end() ? 0 : it->second;
  }
  // The byte offset of pixel (x, y) of a 4-byte-per-pixel block-linear surface `width` pixels wide with 2^block_height GOBs a block.
  static uint64_t blocklinear_offset(uint32_t width, uint32_t block_height, uint32_t x, uint32_t y) {
    const uint64_t gobs_x = (uint64_t{width} * 4 + 63) / 64, rows = uint64_t{8} << block_height;
    const uint64_t block = (y / rows) * gobs_x + (uint64_t{x} * 4) / 64;
    return block * 512 * (uint64_t{1} << block_height) + ((y % rows) / 8) * 512 + (y % 8) * 64 + (uint64_t{x} * 4) % 64;
  }

  // The byte offset of byte `xb` of line `y` of a block-linear surface `width_bytes` wide with 2^block_height GOBs a block (9.8).
  static uint64_t blocklinear_byte_offset(uint32_t width_bytes, uint32_t block_height, uint32_t xb, uint32_t y) {
    const uint64_t gobs_x = (uint64_t{width_bytes} + 63) / 64, rows = uint64_t{8} << block_height;
    const uint64_t block = (y / rows) * gobs_x + xb / 64;
    return block * 512 * (uint64_t{1} << block_height) + ((y % rows) / 8) * 512 + (y % 8) * 64 + xb % 64;
  }
  int blocklinear_copies = 0;   // launches with a block-linear side

  // Processes every entry between GP_GET and GP_PUT (stops early at an unmet acquire). Returns the entries completed.
  int run() {
    stalled = false;
    const uint32_t gp_lo = vram_.read32(instance_ + 0x48), gp_hi = vram_.read32(instance_ + 0x4c);
    const uint64_t ring = gp_lo | (uint64_t{gp_hi & 0xff} << 32);
    const uint32_t entries = 1u << ((gp_hi >> 16) & 0x1f);
    pd_ = vram_.directory_of_block(instance_);
    uint32_t get = vram_.bar1_read32(userd_ + 0x88);
    const uint32_t put = vram_.bar1_read32(userd_ + 0x8c);
    int done = 0;
    while (get != put && !stalled) {
      const uint32_t w0 = read_va(ring + uint64_t{get} * 8), w1 = read_va(ring + uint64_t{get} * 8 + 4);
      const uint64_t address = (w0 & ~3u) | (uint64_t{w1 & 0xff} << 32);
      const uint32_t length = (w1 >> 10) & 0x1fffff;
      if (length != 0) segment(address, length);
      if (stalled) break;
      get = (get + 1) & (entries - 1);
      ++done;
    }
    vram_.bar1_write32(userd_ + 0x88, get);
    return done;
  }

  uint32_t read_va(uint64_t va) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0) {
      ++errors;
      return 0;
    }
    return vram_.read32(p->physical);
  }
  void write_va(uint64_t va, uint32_t value) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0 || p->read_only) {
      ++errors;
      return;
    }
    vram_.write32(p->physical, value);
  }
  // The VRAM address behind `va` (empty when it is not mapped to VRAM): a model that moves many bytes translates once per page.
  std::optional<uint64_t> physical(uint64_t va, bool write) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0 || (write && p->read_only)) return std::nullopt;
    return p->physical;
  }
  std::optional<KeplerPte> pte(uint64_t va) const { return vram_.translate(pd_, va); }
  FakeNvKeplerVram& vram() { return vram_; }
  uint8_t read_byte(uint64_t va) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0) {
      ++errors;
      return 0;
    }
    return vram_.data()[p->physical];
  }
  void write_byte(uint64_t va, uint8_t value) {
    const std::optional<KeplerPte> p = vram_.translate(pd_, va);
    if (!p || p->aperture != 0 || p->read_only) {
      ++errors;
      return;
    }
    vram_.data()[p->physical] = value;
  }

 private:
  void segment(uint64_t address, uint32_t words) {
    uint32_t i = 0;
    while (i < words && !stalled) {
      const uint32_t h = read_va(address + uint64_t{i} * 4);
      ++i;
      const uint32_t type = h >> 29, subc = (h >> 13) & 7, method = (h & 0xfff) << 2, count = (h >> 16) & 0x1fff;
      switch (type) {
        case 1:   // increasing
        case 3:   // non-increasing
        case 5:   // increment once
          for (uint32_t k = 0; k < count && i < words; ++k, ++i) {
            const uint32_t step = type == 1 ? k : (type == 5 ? (k == 0 ? 0 : 1) : 0);
            call(subc, method + 4 * step, read_va(address + uint64_t{i} * 4));
          }
          break;
        case 4:   // immediate
          call(subc, method, count);
          break;
        case 0:
          if (((h >> 16) & 3) == 0) ++errors;   // 1/2/3: subdevice masks, nothing to do with one GPU
          break;
        default:
          ++errors;
          break;
      }
    }
  }

  void call(uint32_t subc, uint32_t method, uint32_t data) {
    methods.emplace_back((subc << 16) | method, data);
    if (method == 0x0000) {
      bound_[subc] = data & 0xffff;
      return;
    }
    if (method < 0x0100) {
      host(subc, method, data);
      return;
    }
    const auto cls = bound_.find(subc);
    if (cls != bound_.end() && (cls->second == 0xa097 || cls->second == 0xa197)) {
      graphics(method, data);
      return;
    }
    if (cls != bound_.end() && (cls->second == 0xa0c0 || cls->second == 0xa1c0)) {
      compute(method, data);
      return;
    }
    if (cls != bound_.end() && cls->second != 0xa0b5 && other_class) {
      if (!other_class(*this, cls->second, method, data)) ++errors;
      return;
    }
    if (cls == bound_.end() || cls->second != 0xa0b5) {
      ++errors;
      return;
    }
    copy_state_[method] = data;
    if (method == 0x0300) launch(data);
  }

  void host(uint32_t subc, uint32_t method, uint32_t data) {
    (void)subc;
    switch (method) {
      case 0x10: sem_[0] = data; return;
      case 0x14: sem_[1] = data; return;
      case 0x18: sem_[2] = data; return;
      case 0x1c: semaphore(data); return;
      case 0x20: ++non_stall; return;
      case 0x50: vram_.bar1_write32(userd_ + 0x48, data); return;
      default: return;
    }
  }

  void semaphore(uint32_t d) {
    const uint64_t va = (uint64_t{sem_[0] & 0xff} << 32) | (sem_[1] & ~3u);
    const uint32_t payload = sem_[2];
    switch (d & 0xf) {
      case 2:   // RELEASE: bit 24 set = 4-byte payload only
        write_va(va, payload);
        if (((d >> 24) & 1) == 0) {
          write_va(va + 4, 0);
          write_va(va + 8, static_cast<uint32_t>(timestamp));
          write_va(va + 12, static_cast<uint32_t>(timestamp >> 32));
        }
        return;
      case 1: stalled = read_va(va) != payload; return;
      case 4: stalled = static_cast<int32_t>(read_va(va) - payload) < 0; return;
      case 8: stalled = (read_va(va) & payload) == 0; return;
      default: ++errors; return;
    }
  }

  void compute(uint32_t method, uint32_t data) {
    compute_state_[method] = data;
    if (method == 0x0110) ++serializes;
    if (method == 0x02bc && (data & 2) != 0) {
      const auto it = compute_state_.find(0x02b4);
      const uint64_t qmd = it == compute_state_.end() ? 0 : uint64_t{it->second} << 8;
      std::vector<uint32_t> words(64, 0);
      for (uint32_t i = 0; i < 64; ++i) words[i] = read_va(qmd + uint64_t{i} * 4);
      qmds.push_back(words);
    }
  }

  uint64_t address(uint32_t upper, uint32_t lower) const { return (uint64_t{threed(upper) & 0xff} << 32) | threed(lower); }

  void graphics(uint32_t method, uint32_t data) {
    threed_state_[method] = data;
    if (method == 0x238c) {
      cb_offset_ = data & 0xffff;
    } else if (method >= 0x2390 && method <= 0x23cc) {
      const uint32_t size = threed(0x2380) & 0x1ffff;
      if (cb_offset_ + 4 > size) {
        ++errors;
      } else {
        write_va(address(0x2384, 0x2388) + cb_offset_, data);
        ++constant_words;
      }
      cb_offset_ += 4;
    } else if (method == 0x19d0) {
      clear(data);
    } else if (method == 0x1618) {
      if (in_begin_) ++errors;
      in_begin_ = true;
    } else if (method == 0x1614) {
      if (!in_begin_) ++errors;
      in_begin_ = false;
    } else if (method == 0x0d78 || method == 0x17e0) {
      if (!in_begin_) {
        ++errors;
        return;
      }
      Draw d;
      const uint32_t begin = threed(0x1618);
      d.topology = begin & 0xffff;
      d.first_instance = ((begin >> 26) & 3) == 0;
      d.indexed = method == 0x17e0;
      d.first = d.indexed ? threed(0x17dc) : threed(0x0d74);
      d.count = data;
      d.base_vertex = threed(0x1434);
      d.base_instance = threed(0x1438);
      d.index_size = threed(0x17d8);
      d.index_address = address(0x17c8, 0x17cc);
      d.vertex_program = (threed(0x2000 + 0x40) & 1) != 0 ? threed(0x2004 + 0x40) : 0;
      d.pixel_program = (threed(0x2000 + 5 * 0x40) & 1) != 0 ? threed(0x2004 + 5 * 0x40) : 0;
      d.stream0 = address(0x1c04, 0x1c08);
      d.stream0_format = threed(0x1c00);
      d.attribute0 = threed(0x1160);
      draws.push_back(d);
    } else if (method == 0x1b0c) {
      const uint64_t va = address(0x1b00, 0x1b04);
      if ((data & 3) == 0 && ((data >> 28) & 1) == 1) {   // RELEASE, ONE_WORD
        write_va(va, threed(0x1b08));
        ++reports;
      } else {
        ++unsupported;
      }
    }
  }

  void clear(uint32_t c) {
    ++clears;
    const uint32_t clip_w = threed(0x0ff4) >> 16, clip_h = threed(0x0ff8) >> 16;
    const uint32_t clip_x = threed(0x0ff4) & 0xffff, clip_y = threed(0x0ff8) & 0xffff;
    const uint32_t mask = (c >> 2) & 0xf, target = (c >> 6) & 0xf;
    if (mask != 0) {
      const uint32_t j = target, base = 0x0800 + j * 0x40;
      const uint32_t format = threed(base + 0x10), memory = threed(base + 0x14), width = threed(base + 0x08);
      if ((threed(0x121c) & 0xf) <= j || (format != 0xcf && format != 0xd5) || ((memory >> 12) & 1) != 0) {
        ++unsupported;
      } else {
        const uint64_t va = address(base, base + 4);
        uint32_t channel[4];   // R, G, B, A as bytes, from the float clear values (0 .. 1 clamped, the model's rounding: v * 255 + 0.5)
        for (uint32_t i = 0; i < 4; ++i) {
          float f;
          const uint32_t bits = threed(0x0d80 + i * 4);
          __builtin_memcpy(&f, &bits, 4);
          f = f < 0 ? 0 : (f > 1 ? 1 : f);
          channel[i] = static_cast<uint32_t>(f * 255.0f + 0.5f);
        }
        // A8R8G8B8: B in byte 0; A8B8G8R8: R in byte 0.
        const uint8_t shift[4] = {static_cast<uint8_t>(format == 0xcf ? 16 : 0), 8, static_cast<uint8_t>(format == 0xcf ? 0 : 16), 24};
        for (uint32_t y = clip_y; y < clip_y + clip_h; ++y) {
          for (uint32_t x = clip_x; x < clip_x + clip_w; ++x) {
            const uint64_t at = va + blocklinear_offset(width, (memory >> 4) & 7, x, y);
            uint32_t pixel = read_va(at);
            for (uint32_t i = 0; i < 4; ++i) {
              if (((mask >> i) & 1) == 0) continue;
              pixel = (pixel & ~(0xffu << shift[i])) | (channel[i] << shift[i]);
            }
            write_va(at, pixel);
          }
        }
      }
    }
    if ((c & 1) != 0) {
      if ((threed(0x1538) & 1) == 0 || threed(0x0fe8) != 0xa) {
        ++unsupported;
        return;
      }
      const uint64_t va = address(0x0fe0, 0x0fe4);
      const uint32_t width = threed(0x1228), block_height = (threed(0x0fec) >> 4) & 0xf;
      for (uint32_t y = clip_y; y < clip_y + clip_h; ++y) {
        for (uint32_t x = clip_x; x < clip_x + clip_w; ++x) write_va(va + blocklinear_offset(width, block_height, x, y), threed(0x0d90));
      }
    }
  }

  uint32_t state(uint32_t method) const {
    const auto it = copy_state_.find(method);
    return it == copy_state_.end() ? 0 : it->second;
  }

  struct Side {
    bool ok = true, pitch = true;
    uint32_t pitch_bytes = 0, width = 0, block_height = 0, origin_x = 0, origin_y = 0;
    uint64_t offset(uint32_t x, uint32_t y) const {
      return pitch ? uint64_t{y} * pitch_bytes + x : blocklinear_byte_offset(width, block_height, origin_x + x, origin_y + y);
    }
  };
  Side side(uint32_t base, bool pitch, uint32_t pitch_bytes) const {
    Side s;
    s.pitch = pitch;
    s.pitch_bytes = pitch_bytes;
    if (pitch) return s;
    const uint32_t block = state(base);
    s.block_height = (block >> 4) & 0xf;
    s.width = state(base + 0x04);
    const uint32_t origin = state(base + 0x14);
    s.origin_x = origin & 0xffff;
    s.origin_y = origin >> 16;
    // One GOB wide, one GOB deep, GOB height 8 (Fermi), layer 0: the only layout this model knows.
    s.ok = (block & 0xf) == 0 && ((block >> 8) & 0xf) == 0 && ((block >> 12) & 0xf) == 1 && s.block_height <= 5 && state(base + 0x10) == 0;
    return s;
  }

  void launch(uint32_t l) {
    ++launches;
    const bool src_pitch = (l >> 7) & 1, dst_pitch = (l >> 8) & 1, multi = (l >> 9) & 1, remap = (l >> 10) & 1;
    const bool src_phys = (l >> 12) & 1, dst_phys = (l >> 13) & 1;
    if (remap || src_phys || dst_phys) {
      ++unsupported;
    } else if ((l & 3) != 0) {
      const uint64_t in = (uint64_t{state(0x400) & 0xff} << 32) | state(0x404);
      const uint64_t out = (uint64_t{state(0x408) & 0xff} << 32) | state(0x40c);
      const uint32_t pitch_in = state(0x410), pitch_out = state(0x414), length = state(0x418);
      const uint32_t lines = multi ? state(0x41c) : 1;
      // A block-linear side (13.1): SET_*_BLOCK_SIZE (GOB height 8 only, one GOB deep), WIDTH in bytes, HEIGHT, ORIGIN in bytes and lines.
      const Side src = side(0x728, src_pitch, pitch_in), dst = side(0x70c, dst_pitch, pitch_out);
      if (!src.ok || !dst.ok) {
        ++unsupported;
      } else {
        if (!src_pitch || !dst_pitch) ++blocklinear_copies;
        for (uint32_t y = 0; y < lines; ++y) {
          for (uint32_t x = 0; x < length; ++x) write_byte(out + dst.offset(x, y), read_byte(in + src.offset(x, y)));
        }
      }
    }
    const uint32_t sem_type = (l >> 3) & 3;
    const uint64_t sva = (uint64_t{state(0x240) & 0xff} << 32) | state(0x244);
    const uint32_t payload = state(0x248);
    if (sem_type == 1) {
      uint32_t value = payload;
      if ((l >> 19) & 1) {
        const uint32_t old = read_va(sva);
        if (((l >> 14) & 0xf) == 5) value = old + payload;   // IADD; the other reductions are not modelled
        else ++unsupported;
      }
      write_va(sva, value);
    } else if (sem_type == 2) {
      write_va(sva, payload);
      write_va(sva + 4, 0);
      write_va(sva + 8, static_cast<uint32_t>(timestamp));
      write_va(sva + 12, static_cast<uint32_t>(timestamp >> 32));
    } else if (sem_type == 3) {
      ++errors;
    }
  }

  FakeNvKeplerVram& vram_;
  uint64_t instance_;
  uint64_t userd_;
  uint64_t pd_ = 0;
  std::map<uint32_t, uint32_t> bound_;
  std::map<uint32_t, uint32_t> copy_state_;
  std::map<uint32_t, uint32_t> compute_state_;
  std::map<uint32_t, uint32_t> threed_state_;
  uint32_t cb_offset_ = 0;
  bool in_begin_ = false;
  uint32_t sem_[3] = {0, 0, 0};
};

}  // namespace nvktest
