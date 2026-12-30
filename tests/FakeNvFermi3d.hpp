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

// The engines behind the subchannels of a Fermi channel, for the board of FakeNvFermiGpu.hpp (installed on its host's method hook):
//  - every method is recorded (channel, subchannel, method, value) and kept as the subchannel's last value (the method state);
//  - 3D (subchannel 0): SET_REPORT_SEMAPHORE_D writes SET_REPORT_SEMAPHORE_C at the address of A/B (the one-word release, 11.6) through
//    the channel's page tables; CLEAR_SURFACE with R/G/B/A set fills colour target 0 (block linear, SET_COLOR_TARGET_A/B, WIDTH, HEIGHT,
//    FORMAT A8R8G8B8 or A8B8G8R8, MEMORY's block height) with SET_COLOR_CLEAR_VALUE converted to 8-bit unorm;
//  - M2MF (subchannel 2): LAUNCH_DMA copies LINE_COUNT lines of LINE_LENGTH_IN bytes between pitch and block-linear surfaces (13.2:
//    OFFSET_IN/OUT, PITCH_IN/OUT or the SET_SRC/DST_BLOCK_SIZE, WIDTH (bytes), HEIGHT and ORIGIN), then the semaphore of a
//    RELEASE_SEMAPHORE completion.
// Block-linear memory is modelled as the CPU sees it through a BAR1 mapping of the surface's kind (9.4): GOBs of 64 bytes by 8 rows stored
// row by row, blocks of 2^h GOBs stacked vertically, blocks in rows of ceil(width bytes / 64). This is the model's own addressing,
// independent of NvFermiBlockLinear, so a test that writes through one and reads through the other checks both.
//
// FakeFermiBar1Window is the CPU's view of BAR1 for NvFermiGraphicsDevice: the device's BAR1 page tables resolved to the VRAM array
// (a range whose pages are not contiguous in VRAM, or not mapped, gives an empty view).
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeNvFermiGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraphicsDevice.hpp"

namespace nvfermitest {

struct FakeFermiMethod {
  uint32_t channel, subchannel, method, value;
};

class FakeFermi3d {
 public:
  explicit FakeFermi3d(FakeFermiBoard& board) : board_(board) {}
  void install() {
    board_.host.on_method = [this](uint32_t channel, uint32_t subc, uint32_t method, uint32_t value) { run(channel, subc, method, value); };
  }

  std::vector<FakeFermiMethod> log;
  uint32_t fences = 0, clears = 0, copies = 0, faults = 0;
  bool drop_fences = false;   // SET_REPORT_SEMAPHORE writes nothing (a GPU that loses the 3D fence)

  uint32_t state(uint32_t subc, uint32_t method) const { return state_[subc & 7][(method >> 2) & 0xfff]; }
  // The number of times `method` was sent on `subc`.
  uint32_t sent(uint32_t subc, uint32_t method) const {
    uint32_t n = 0;
    for (const FakeFermiMethod& m : log) n += m.subchannel == subc && m.method == method;
    return n;
  }
  // The block-linear byte offset of byte x of row y (the file comment's layout).
  static uint64_t bl_offset(uint32_t width_bytes, uint32_t block_height_log2, uint32_t x, uint32_t y) {
    const uint32_t gobs_per_row = (width_bytes + 63) / 64;
    const uint32_t gob_y = y / 8, block_y = gob_y >> block_height_log2, gob_in_block = gob_y & ((1u << block_height_log2) - 1);
    const uint64_t block_bytes = uint64_t{512} << block_height_log2;
    return (uint64_t{block_y} * gobs_per_row + x / 64) * block_bytes + uint64_t{gob_in_block} * 512 + (y % 8) * 64 + (x % 64);
  }

 private:
  uint8_t* at(uint32_t channel, uint64_t va) {
    hardware::nv_fermi::NvFermiVm* vm = board_.host.channel_vm(channel);
    return vm != nullptr ? board_.host.byte_pointer(*vm, va) : nullptr;
  }
  static uint8_t unorm8(uint32_t bits) {
    float f = __builtin_bit_cast(float, bits);
    f = f != f ? 0.0f : f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
    return static_cast<uint8_t>(f * 255.0f + 0.5f);
  }
  void run(uint32_t channel, uint32_t subc, uint32_t method, uint32_t value) {
    log.push_back({channel, subc, method, value});
    state_[subc & 7][(method >> 2) & 0xfff] = value;
    if (subc == 0 && method == 0x1b0c) report(channel);
    if (subc == 0 && method == 0x19d0) clear(channel, value);
    if (subc == 2 && method == 0x0300) m2mf(channel, value);
  }
  void report(uint32_t channel) {
    if (drop_fences) return;
    const uint64_t address = (uint64_t{state(0, 0x1b00) & 0xff} << 32) | state(0, 0x1b04);
    if (board_.host.write32(channel, address, state(0, 0x1b08))) ++fences;
    else ++faults;
  }
  void clear(uint32_t channel, uint32_t value) {
    if (((value >> 2) & 0xf) == 0) return;   // only colour clears are modelled
    const uint32_t target = (value >> 6) & 0xf;
    const uint32_t base = 0x0800 + target * 0x40;
    const uint64_t address = (uint64_t{state(0, base) & 0xff} << 32) | state(0, base + 4);
    const uint32_t width = state(0, base + 8), height = state(0, base + 0xc), format = state(0, base + 0x10);
    const uint32_t bh = (state(0, base + 0x14) >> 4) & 0xf;
    const uint8_t r = unorm8(state(0, 0x0d80)), g = unorm8(state(0, 0x0d84)), b = unorm8(state(0, 0x0d88)), a = unorm8(state(0, 0x0d8c));
    const uint32_t pixel = format == 0xcf ? (uint32_t{a} << 24 | uint32_t{r} << 16 | uint32_t{g} << 8 | b)
                                          : (uint32_t{a} << 24 | uint32_t{b} << 16 | uint32_t{g} << 8 | r);
    ++clears;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        for (uint32_t k = 0; k < 4; ++k) {
          uint8_t* p = at(channel, address + bl_offset(width * 4, bh, x * 4 + k, y));
          if (p == nullptr) {
            ++faults;
            return;
          }
          *p = static_cast<uint8_t>(pixel >> (8 * k));
        }
      }
    }
  }
  struct Side {
    uint64_t address;
    bool pitch;
    uint32_t pitch_bytes, width, bh, x, y;
    uint64_t offset(uint32_t xb, uint32_t line) const {
      return pitch ? address + uint64_t{y + line} * pitch_bytes + x + xb : address + bl_offset(width, bh, x + xb, y + line);
    }
  };
  void m2mf(uint32_t channel, uint32_t launch) {
    const Side src{(uint64_t{state(2, 0x030c) & 0xff} << 32) | state(2, 0x0310), ((launch >> 4) & 1) != 0, state(2, 0x0314),
                   state(2, 0x0208), (state(2, 0x0204) >> 4) & 0xf, state(2, 0x0344), state(2, 0x0348)};
    const Side dst{(uint64_t{state(2, 0x0238) & 0xff} << 32) | state(2, 0x023c), ((launch >> 8) & 1) != 0, state(2, 0x0318),
                   state(2, 0x0224), (state(2, 0x0220) >> 4) & 0xf, state(2, 0x034c), state(2, 0x0350)};
    if ((launch & 1) != 0) return;   // inline uploads are not modelled
    const uint32_t bytes = state(2, 0x031c), lines = state(2, 0x0320);
    ++copies;
    for (uint32_t line = 0; line < lines; ++line) {
      for (uint32_t xb = 0; xb < bytes; ++xb) {
        const uint8_t* s = at(channel, src.offset(xb, line));
        uint8_t* d = at(channel, dst.offset(xb, line));
        if (s == nullptr || d == nullptr) {
          ++faults;
          return;
        }
        *d = *s;
      }
    }
    if (((launch >> 12) & 3) == 2) {
      const uint64_t address = (uint64_t{state(2, 0x032c) & 0xff} << 32) | state(2, 0x0330);
      if (!board_.host.write32(channel, address, state(2, 0x0334))) ++faults;
    }
  }

  FakeFermiBoard& board_;
  uint32_t state_[8][0x1000] = {};
};

// The CPU's window onto BAR1 (see the file comment).
class FakeFermiBar1Window final : public hardware::nv_fermi::INvFermiBar1Window {
 public:
  FakeFermiBar1Window(FakeFermiBoard& board, hardware::nv_fermi::NvFermiDevice& device) : board_(board), device_(device) {}
  ByteView bar1_view(uint64_t bar1, uint64_t bytes) override {
    ++views;
    if (refuse || bytes == 0) return ByteView();
    hardware::nv_fermi::NvFermiMemory* memory = device_.memory_under_lock();
    if (memory == nullptr) return ByteView();
    uint64_t first = 0;
    for (uint64_t page = 0; page < bytes; page += 4096) {
      const Optional<hardware::nv_memfifo::NvMemFifoTranslation> t = memory->bar1().space.translate(bar1 + page);
      if (!t.has_value() || t.value().pte.aperture != hardware::nv_memfifo::NvMemFifoAperture::Vram) return ByteView();
      if (page == 0) first = t.value().physical;
      else if (t.value().physical != first + page) return ByteView();
      kinds.push_back(t.value().pte.kind);
    }
    if (first > board_.bar0.vram.size() || bytes > board_.bar0.vram.size() - first) return ByteView();
    return ByteView(board_.bar0.vram.data() + first, bytes);
  }
  uint32_t views = 0;
  bool refuse = false;
  std::vector<uint8_t> kinds;   // the kind of every page resolved

 private:
  FakeFermiBoard& board_;
  hardware::nv_fermi::NvFermiDevice& device_;
};

}  // namespace nvfermitest
