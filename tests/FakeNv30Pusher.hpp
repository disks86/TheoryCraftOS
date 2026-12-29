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

// The DMA pusher of an NV30/NV40 chip with the M2MF engine behind it (docs/Hardware/Nvidia/NV30NV40.md sections 9, 10, 11), on top of the
// VRAM model: what the kernel channel and the uAPI feed the GPU is executed here, so that fences really complete, M2MF copies really move
// bytes between VRAM and system pages, and the methods of other classes are recorded in order for the 3D and 2D tests.
//
// Assumptions of this model (written from the document, not from the driver):
//   - USERD of channel c is at BAR0 0x800000 + c * 0x10000 (Rankine) or 0xc00000 + c * 0x1000 (Curie); PUT (+0x40) starts the pusher,
//     GET (+0x44), REF (+0x48) and, on Curie, CGET (+0x54) read its state. Everything up to PUT is executed at once when PUT is written.
//   - When a channel's MODE bit (0x002504) goes from 0 to 1 its state is taken from RAMFC (Rankine 0x18000 + c * 64, Curie 0x20000 + c *
//     128): GET from word 0x04, the push buffer's DMA object from word 0x0c (bits 15:0 on Rankine) as instance >> 4; REF starts at 0.
//   - Commands: incrementing, non-incrementing, old JUMP (bits 31:29 = 1), new JUMP (bits 1:0 = 1), CALL (bits 1:0 = 2), RETURN (0x00020000),
//     NOP (0). One subroutine level; a CALL inside one, a RETURN outside one, or anything else stops the channel with an error recorded.
//   - OBJECT (method 0) looks the handle up in RAMHT (register 0x002210 gives its size and place; the hash and the context word of
//     section 9; 16 entries searched) and binds the subchannel to the object's engine and class (word 0 bits 15:0 of a PGRAPH object).
//     SET_REFERENCE (0x50) sets REF. A method of 0x100 and above on a subchannel bound to a software object is recorded as trapped.
//   - DMA objects (section 9): word 0 target in bits 17:16, page table bit 12, linear bit 13, adjust in bits 31:20; word 1 the limit; word
//     2 the frame. VRAM target: start + offset. PCI target with a page table and not linear (the NV04 GART object): the PTE of the page
//     at instance + 8 + 4 n. PCI target otherwise: start + offset is a bus address, or, while the NV41 GART is on (0x100800 bit 1), an
//     aperture address translated through the NV41 table at instance (0x100800 & ~0xf). The NV44 table is not modelled (an error).
//   - M2MF (class 0x0039): DMA_BUFFER_IN 0x184, DMA_BUFFER_OUT 0x188, OFFSET_IN 0x30c ... FORMAT 0x324, and the copy runs when
//     BUFFER_NOTIFY (0x328) is written. FORMAT must be 0x101.
//   - System memory is reached through the bus address as a pointer (the DmaArena of the test); an address outside the arena is an error.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "FakeNv30Vram.hpp"

namespace nv30test {

class Nv30PusherModel final : public Bar0Hook {
 public:
  Nv30PusherModel(Bar0Model& bar0, Nv30VramModel& vram, drivertest::DmaArena& arena, bool curie)
      : bar0_(bar0), vram_(vram), arena_(arena), curie_(curie) {}

  struct Method {
    uint32_t channel, subchannel, object_class, method, data;
  };
  std::vector<Method> methods;             // methods of classes other than M2MF and the PFIFO methods, in order
  std::vector<Method> trapped;             // methods that reached a software object
  std::vector<std::string> errors;         // what stopped a channel
  uint32_t copies = 0;
  uint64_t copied_bytes = 0;
  bool frozen = false;                     // the pusher does not run (a hung GPU): PUT is taken, nothing is executed

  uint32_t ref(uint32_t channel) const { return channel < 32 ? state_[channel].ref : 0; }
  uint32_t get(uint32_t channel) const { return channel < 32 ? state_[channel].get : 0; }

  // ---- memory, for the test ----
  uint32_t vram8(uint64_t address) const { return (vram_.vram(address & ~uint64_t{3}) >> (8 * (address & 3))) & 0xff; }
  void set_vram8(uint64_t address, uint8_t value) {
    const uint64_t word = address & ~uint64_t{3};
    const uint32_t shift = 8 * (address & 3);
    vram_.set_vram(word, (vram_.vram(word) & ~(0xffu << shift)) | uint32_t{value} << shift);
  }

  // ---- Bar0Hook ----
  bool hook_read(uint64_t offset, uint8_t bytes, uint64_t* value) override {
    int channel = -1;
    uint32_t reg = 0;
    if (userd(offset, &channel, &reg)) {
      const State& s = state_[channel];
      switch (reg) {
        case 0x40: *value = s.put; break;
        case 0x44: *value = s.get; break;   // at rest no subroutine runs: GET is in the main buffer
        case 0x48: *value = s.ref; break;
        case 0x54: *value = curie_ ? s.get : 0; break;
        default: *value = 0; break;
      }
      return true;
    }
    return vram_.hook_read(offset, bytes, value);
  }
  bool hook_write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    int channel = -1;
    uint32_t reg = 0;
    if (userd(offset, &channel, &reg)) {
      if (reg == 0x40 && bytes == 4) {
        state_[channel].put = static_cast<uint32_t>(value);
        if (!frozen) run(static_cast<uint32_t>(channel));
      }
      return true;
    }
    if (offset == 0x002504 && bytes == 4) {
      const uint32_t before = static_cast<uint32_t>(bar0_.registers.peek(0x002504));
      const uint32_t started = static_cast<uint32_t>(value) & ~before;
      for (uint32_t c = 0; c < 32; ++c) {
        if ((started >> c & 1) != 0) load(c);
      }
      return false;   // the register itself stays in the BAR0 model
    }
    return vram_.hook_write(offset, bytes, value);
  }

  // Runs whatever is pending (after `frozen` is cleared).
  void run_all() {
    for (uint32_t c = 0; c < 32; ++c) run(c);
  }

 private:
  struct Binding {
    uint32_t engine = 0xff;   // 0 software, 1 PGRAPH, 2 PMPEG; 0xff unbound
    uint32_t object_class = 0;
  };
  struct State {
    uint32_t put = 0, get = 0, ref = 0, push_object = 0, ret = 0;
    bool sub = false, stopped = false;
    Binding bound[8];
    uint32_t m2mf[16] = {};   // DMA_BUFFER_IN/OUT handles and the 0x30c-0x328 parameters
  };

  bool userd(uint64_t offset, int* channel, uint32_t* reg) const {
    const uint64_t base = curie_ ? 0xc00000 : 0x800000;
    const uint64_t stride = curie_ ? 0x1000 : 0x10000;
    if (offset < base || offset >= base + 32 * stride) return false;
    *channel = static_cast<int>((offset - base) / stride);
    *reg = static_cast<uint32_t>((offset - base) % stride);
    return true;
  }

  void load(uint32_t c) {
    State& s = state_[c];
    s = State{};
    const uint64_t entry = curie_ ? 0x20000 + c * 128 : 0x18000 + c * 64;
    s.get = vram_.instance(entry + 0x04);
    s.put = s.get;
    const uint32_t dma = vram_.instance(entry + 0x0c);
    s.push_object = (curie_ ? dma : dma & 0xffff) << 4;
  }

  void error(uint32_t c, const std::string& what) {
    state_[c].stopped = true;
    errors.push_back("channel " + std::to_string(c) + ": " + what);
  }

  // ---- DMA objects and memory ----
  // The memory a DMA object's byte `offset` reaches: VRAM (vram true) or a bus address. False outside the object or untranslatable.
  bool translate(uint32_t object, uint64_t offset, bool* vram, uint64_t* address) const {
    const uint32_t w0 = vram_.instance(object), limit = vram_.instance(object + 4), w2 = vram_.instance(object + 8);
    if (offset > limit) return false;
    const uint32_t target = (w0 >> 16) & 3;
    const bool table = (w0 >> 12 & 1) != 0 && (w0 >> 13 & 1) == 0;
    const uint64_t start = uint64_t{w2 & 0xfffff000u} | (w0 >> 20);
    if (target == 0) {
      *vram = true;
      *address = start + offset;
      return true;
    }
    *vram = false;
    if (table) {
      const uint32_t pte = vram_.instance(object + 8 + 4 * static_cast<uint32_t>(offset >> 12));
      if ((pte & 1) == 0) return false;
      *address = uint64_t{pte & 0xfffff000u} | (offset & 0xfff);
      return true;
    }
    const uint64_t at = start + offset;
    const uint32_t nv41 = static_cast<uint32_t>(bar0_.registers.peek(0x100800));
    if ((nv41 & 2) != 0) {
      const uint32_t pte = vram_.instance((nv41 & ~0xfu) + 4 * static_cast<uint32_t>(at >> 12));
      if ((pte & 1) == 0) return false;
      *address = (uint64_t{pte >> 5} << 12) | (at & 0xfff);
      return true;
    }
    *address = at;
    return true;
  }
  bool read8(uint32_t object, uint64_t offset, uint8_t* out) const {
    bool in_vram = false;
    uint64_t a = 0;
    if (!translate(object, offset, &in_vram, &a)) return false;
    if (in_vram) {
      *out = static_cast<uint8_t>(vram8(a));
      return true;
    }
    if (!arena_.device_range_ok(a, 1)) return false;
    *out = *hardware::driver::dma_pointer(a);
    return true;
  }
  bool write8(uint32_t object, uint64_t offset, uint8_t value) {
    bool in_vram = false;
    uint64_t a = 0;
    if (!translate(object, offset, &in_vram, &a)) return false;
    if (in_vram) {
      set_vram8(a, value);
      return true;
    }
    if (!arena_.device_range_ok(a, 1)) return false;
    *hardware::driver::dma_pointer(a) = value;
    return true;
  }
  bool read32(uint32_t object, uint64_t offset, uint32_t* out) const {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      uint8_t b = 0;
      if (!read8(object, offset + i, &b)) return false;
      v |= uint32_t{b} << (8 * i);
    }
    *out = v;
    return true;
  }

  // ---- RAMHT (section 9) ----
  bool lookup(uint32_t c, uint32_t handle, uint32_t* engine, uint32_t* instance) const {
    const uint32_t reg = static_cast<uint32_t>(bar0_.registers.peek(0x002210));
    const uint32_t bits = ((reg >> 16) & 0xff) + 9;
    const uint32_t base = (reg & 0xffff) << 8;
    const uint32_t entries = 1u << bits;
    uint32_t hash = 0;
    for (uint32_t h = handle; h != 0; h >>= bits) hash ^= h & (entries - 1);
    hash ^= c << (bits - 4);
    hash &= entries - 1;
    for (uint32_t i = 0; i < 16; ++i) {
      const uint32_t n = (hash + i) & (entries - 1);
      const uint32_t h = vram_.instance(base + 8 * n), ctx = vram_.instance(base + 8 * n + 4);
      if (ctx == 0 && h == 0) continue;
      const uint32_t channel = curie_ ? (ctx >> 23) & 0x1f : (ctx >> 24) & 0x1f;
      const bool valid = curie_ ? true : (ctx >> 31) != 0;
      if (h == handle && valid && channel == c) {
        *engine = curie_ ? (ctx >> 20) & 3 : (ctx >> 16) & 3;
        *instance = (curie_ ? ctx & 0xfffff : ctx & 0xffff) << 4;
        return true;
      }
    }
    return false;
  }
  bool dma_of(uint32_t c, uint32_t handle, uint32_t* instance) const {
    uint32_t engine = 0;
    return lookup(c, handle, &engine, instance) && engine != 0;
  }

  // ---- execution ----
  void method(uint32_t c, uint32_t subc, uint32_t m, uint32_t data) {
    State& s = state_[c];
    if (m == 0x0000) {
      uint32_t engine = 0, instance = 0;
      if (!lookup(c, data, &engine, &instance)) {
        error(c, "OBJECT: handle not in RAMHT");
        return;
      }
      s.bound[subc].engine = engine;
      s.bound[subc].object_class = engine == 0 ? 0 : vram_.instance(instance) & 0xffff;
      return;
    }
    if (m == 0x0050) {
      s.ref = data;
      return;
    }
    if (m < 0x100) {
      methods.push_back({c, subc, 0, m, data});
      return;
    }
    const Binding& b = s.bound[subc];
    if (b.engine == 0xff) {
      error(c, "method on an unbound subchannel");
      return;
    }
    if (b.engine == 0) {
      trapped.push_back({c, subc, 0, m, data});
      return;
    }
    if (b.object_class == 0x0039) {
      m2mf(c, m, data);
      return;
    }
    methods.push_back({c, subc, b.object_class, m, data});
  }

  void m2mf(uint32_t c, uint32_t m, uint32_t data) {
    State& s = state_[c];
    if (m == 0x184) s.m2mf[0] = data;
    if (m == 0x188) s.m2mf[1] = data;
    if (m >= 0x30c && m <= 0x324) s.m2mf[2 + (m - 0x30c) / 4] = data;
    if (m != 0x328) return;
    uint32_t in = 0, out = 0;
    if (!dma_of(c, s.m2mf[0], &in) || !dma_of(c, s.m2mf[1], &out)) {
      error(c, "M2MF: DMA object not found");
      return;
    }
    const uint32_t offset_in = s.m2mf[2], offset_out = s.m2mf[3], length = s.m2mf[6], lines = s.m2mf[7], format = s.m2mf[8];
    const int32_t pitch_in = static_cast<int32_t>(s.m2mf[4]), pitch_out = static_cast<int32_t>(s.m2mf[5]);
    if (format != 0x101 || lines > 2047) {
      error(c, "M2MF: bad format or line count");
      return;
    }
    for (uint32_t line = 0; line < lines; ++line) {
      const int64_t src = int64_t{offset_in} + int64_t{pitch_in} * line, dst = int64_t{offset_out} + int64_t{pitch_out} * line;
      for (uint32_t i = 0; i < length; ++i) {
        uint8_t v = 0;
        if (src < 0 || dst < 0 || !read8(in, static_cast<uint64_t>(src) + i, &v) || !write8(out, static_cast<uint64_t>(dst) + i, v)) {
          error(c, "M2MF: fault");
          return;
        }
      }
    }
    ++copies;
    copied_bytes += uint64_t{length} * lines;
  }

  void run(uint32_t c) {
    State& s = state_[c];
    uint32_t pending = 0, m = 0, subc = 0;
    bool increment = true;
    for (uint32_t steps = 0; !s.stopped && (s.sub || s.get != s.put || pending != 0); ++steps) {
      if (steps > 4'000'000) {
        error(c, "runaway");
        return;
      }
      uint32_t w = 0;
      if (!read32(s.push_object, s.get, &w)) {
        char text[160];
        snprintf(text, sizeof text, "push buffer fault at 0x%x (object 0x%x: %08x %08x %08x, 0x100800 %08x)", s.get, s.push_object,
                 vram_.instance(s.push_object), vram_.instance(s.push_object + 4), vram_.instance(s.push_object + 8),
                 static_cast<uint32_t>(bar0_.registers.peek(0x100800)));
        error(c, text);
        return;
      }
      s.get += 4;
      if (pending != 0) {
        method(c, subc, m, w);
        if (increment) m += 4;
        --pending;
        continue;
      }
      if (w == 0) continue;
      if ((w >> 29) == 1) {
        s.get = w & 0x1ffffffcu;
      } else if ((w & 3) == 1) {
        s.get = w & ~3u;
      } else if ((w & 3) == 2) {
        if (s.sub) {
          error(c, "CALL_SUBR_ACTIVE");
          return;
        }
        s.ret = s.get;
        s.sub = true;
        s.get = w & ~3u;
      } else if (w == 0x00020000u) {
        if (!s.sub) {
          error(c, "RET_SUBR_INACTIVE");
          return;
        }
        s.get = s.ret;
        s.sub = false;
      } else if ((w & 0xa0030003u) == 0) {
        increment = (w >> 30) == 0;
        m = w & 0x1ffc;
        subc = (w >> 13) & 7;
        pending = (w >> 18) & 0x7ff;
      } else {
        error(c, "INVALID_CMD");
        return;
      }
    }
  }

  Bar0Model& bar0_;
  Nv30VramModel& vram_;
  drivertest::DmaArena& arena_;
  bool curie_;
  State state_[32];
};

// BAR1: VRAM from offset 0, as the CPU sees it.
class Nv30Bar1Model final : public hardware::driver::IRegisterSpace {
 public:
  Nv30Bar1Model(Nv30VramModel& vram, uint64_t bytes) : vram_(vram), bytes_(bytes) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override {
    if (offset > bytes_ || bytes > bytes_ - offset) return ~uint64_t{0};
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) {
      const uint64_t a = offset + i;
      v |= uint64_t{(vram_.vram(a & ~uint64_t{3}) >> (8 * (a & 3))) & 0xff} << (8 * i);
    }
    return v;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (offset > bytes_ || bytes > bytes_ - offset) return;
    for (uint8_t i = 0; i < bytes; ++i) {
      const uint64_t a = offset + i, word = a & ~uint64_t{3};
      const uint32_t shift = 8 * (a & 3);
      vram_.set_vram(word, (vram_.vram(word) & ~(0xffu << shift)) | static_cast<uint32_t>((value >> (8 * i)) & 0xff) << shift);
    }
  }
  uint64_t length() const override { return bytes_; }

 private:
  Nv30VramModel& vram_;
  uint64_t bytes_;
};

}  // namespace nv30test
