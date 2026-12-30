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

// Host tests only: a stand-in for the NVJPG firmware's decoder behind the host1x model (tests/FakeNvTegraHost1x.hpp, its engine_method hook), written
// from docs/Hardware/Nvidia/Tegra.VideoEngines.md 2.1, 2.5, the E7D0 table and section 6, with the unit's readings of what the document leaves open
// (status file, "NVJPG decode details"). Every offset and bit position here is typed from the document, not taken from the generated header.
//
// It collects METHOD_OFFSET (0x10) / METHOD_DATA (0x11) pairs per channel, and on EXECUTE (0x300) with AWAKEN (bit 8):
// - checks SET_APPLICATION_ID 1 (decoder), SET_CONTROL_PARAMS GPTIMER_ON, that the setup (2880 bytes), the status (32 bytes), the bitstream and the
//   output planes lie in live DMA memory, and the fixed values the unit sends (pitch linear, YUV output, no down-scaling, alpha 0xff, 8x8 blocks,
//   each Huffman entry naming its own position);
// - decodes the entropy-coded data with nothing but the structure: per component its block control (table slot, quantiser slot, blocks per MCU),
//   the slot's MINCODE/VALPTR by code length and its symbols, the quantisers by zig-zag index, the restart interval (RSTn markers in order, the
//   DC predictions reset), a floating-point inverse DCT; writes each block into its plane;
// - fills nvjpg_dec_status: the bytes consumed, the MCU reached, error_status 0 or ERROR_JPGINVALID_INPUT (a code no table has, data that ends
//   early, a restart marker out of order), or `error_status` when a test sets it.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTegraHost1x.hpp"

namespace drivertest {

class FakeNvTegraJpeg {
 public:
  static constexpr uint32_t kClass = 0xC0;
  static constexpr uint32_t kInvalidInput = 0x30000002;

  FakeNvTegraJpeg(FakeNvTegraHost1x& host1x, DmaArena& arena, uint32_t engine_class = kClass) : arena_(arena), class_(engine_class) {
    host1x.engine_method = [this](uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) { method(ch, cls, offset, value); };
  }

  uint32_t error_status = 0;        // when not 0: reported instead of the decode's own result (the picture is still written)
  std::vector<std::string> violations;
  uint32_t executes = 0;
  uint32_t decoded_clean = 0;       // jobs whose data decoded without an error
  std::map<uint32_t, uint32_t> last_methods;
  std::vector<uint8_t> last_setup;

 private:
  struct Channel {
    uint32_t pending = ~0u;
    std::map<uint32_t, uint32_t> methods;
  };

  void violation(const std::string& what) { violations.push_back("job " + std::to_string(executes) + ": " + what); }

  static uint32_t word(const std::vector<uint8_t>& s, uint32_t offset) {
    return uint32_t(s[offset]) | uint32_t(s[offset + 1]) << 8 | uint32_t(s[offset + 2]) << 16 | uint32_t(s[offset + 3]) << 24;
  }
  static uint32_t bits(uint32_t w, uint32_t hi, uint32_t lo) { return (w >> lo) & ((hi - lo == 31) ? ~0u : ((1u << (hi - lo + 1)) - 1)); }

  uint8_t* buffer(const Channel& c, uint32_t method, uint64_t bytes, const std::string& what, uint64_t extra = 0) {
    auto it = c.methods.find(method);
    if (it == c.methods.end()) {
      violation("no " + what);
      return nullptr;
    }
    const uint64_t address = (uint64_t{it->second} << 8) + extra;
    if (!arena_.device_range_ok(address, bytes ? bytes : 1)) {
      violation(what + " outside device memory");
      return nullptr;
    }
    return reinterpret_cast<uint8_t*>(address);
  }

  void method(uint32_t ch, uint32_t cls, uint32_t offset, uint32_t value) {
    if (cls != class_) return;
    Channel& c = channels_[ch];
    if (offset == 0x10) {
      c.pending = value << 2;
    } else if (offset == 0x11) {
      if (c.pending == ~0u) {
        violation("METHOD_DATA without METHOD_OFFSET");
        return;
      }
      c.methods[c.pending] = value;
      if (c.pending == 0x300) {
        if (!(value & (1u << 8))) violation("EXECUTE without AWAKEN");
        ++executes;
        last_methods = c.methods;
        execute(c);
        c.methods.clear();
      }
    }
  }

  // --- the bitstream (stuffed bytes removed; a marker ends the data until a restart is taken)
  struct Bits {
    const uint8_t* data = nullptr;
    uint64_t size = 0, position = 0;
    uint32_t buffer = 0, count = 0;
    bool hit_marker = false, overrun = false;
    uint32_t bit() {
      if (count == 0) {
        uint8_t byte = 0;
        if (hit_marker || position >= size) {
          overrun = true;
        } else if (data[position] == 0xff) {
          if (position + 1 < size && data[position + 1] == 0x00) {
            byte = 0xff;
            position += 2;
          } else {
            hit_marker = true;
            overrun = true;
          }
        } else {
          byte = data[position++];
        }
        buffer = byte;
        count = 8;
      }
      --count;
      return (buffer >> count) & 1;
    }
    uint32_t take(uint32_t n) {
      uint32_t v = 0;
      for (uint32_t i = 0; i < n; ++i) v = v << 1 | bit();
      return v;
    }
    // A restart: the rest of the byte is dropped, then FF D0+n must follow.
    bool restart(uint32_t n) {
      count = 0;
      hit_marker = false;
      while (position < size && data[position] == 0xff && position + 1 < size && data[position + 1] == 0xff) ++position;
      if (position + 1 >= size || data[position] != 0xff || data[position + 1] != 0xd0 + n) return false;
      position += 2;
      return true;
    }
  };

  struct Table {
    uint32_t mincode[17] = {}, valptr[17] = {};
    std::vector<uint8_t> symbols;   // as the engine reads them for the table (up to the part's size)
  };

  bool decode_symbol(Bits& b, const Table& t, uint32_t* symbol) {
    uint32_t code = 0;
    for (uint32_t length = 1; length <= 16; ++length) {
      code = code << 1 | b.bit();
      const uint32_t end = length < 16 ? (t.mincode[length + 1] >> 1) : 0x10000;   // codes of this length: [mincode(L), mincode(L + 1) / 2)
      if (code >= t.mincode[length] && code < end) {
        const uint32_t index = t.valptr[length] + (code - t.mincode[length]);
        if (index >= t.symbols.size()) return false;
        *symbol = t.symbols[index];
        return true;
      }
    }
    return false;
  }

  static int32_t extend(uint32_t value, uint32_t size) {
    if (size == 0) return 0;
    return value < (1u << (size - 1)) ? int32_t(value) - int32_t((1u << size) - 1) : int32_t(value);
  }

  static void idct(const int32_t in[64], uint8_t out[64]) {
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        double sum = 0;
        for (int v = 0; v < 8; ++v) {
          for (int u = 0; u < 8; ++u) {
            const double cu = u == 0 ? sqrt(0.5) : 1.0, cv = v == 0 ? sqrt(0.5) : 1.0;
            sum += cu * cv * in[v * 8 + u] * cos((2 * x + 1) * u * M_PI / 16) * cos((2 * y + 1) * v * M_PI / 16);
          }
        }
        const double value = sum / 4 + 128;
        out[y * 8 + x] = uint8_t(value < 0 ? 0 : value > 255 ? 255 : lround(value));
      }
    }
  }

  void execute(const Channel& c) {
    auto method_value = [&](uint32_t m, uint32_t* v) {
      auto it = c.methods.find(m);
      if (it == c.methods.end()) return false;
      *v = it->second;
      return true;
    };
    uint32_t v = 0;
    if (!method_value(0x200, &v) || v != 1) violation("SET_APPLICATION_ID is not NVJPG_DECODER");
    if (!method_value(0x700, &v) || v != 1) violation("SET_CONTROL_PARAMS is not GPTIMER_ON");
    const uint8_t* setup_memory = buffer(c, 0x708, 2880, "picture setup");
    uint8_t* status = buffer(c, 0x70c, 32, "status");
    if (!setup_memory || !status) return;
    std::vector<uint8_t> s(setup_memory, setup_memory + 2880);
    last_setup = s;

    const uint32_t info = word(s, 0x000), info1 = word(s, 0x004), luma_stride = word(s, 0x008), chroma_stride = word(s, 0x00c);
    const uint32_t bitstream_offset = word(s, 0x020), bitstream_size = word(s, 0x024);
    const uint32_t frame_size = word(s, 0x040), param = word(s, 0x044), output = word(s, 0xa20);
    const uint32_t component = bits(param, 2, 0), restart = bits(param, 18, 3);
    if (component > 4) {
      violation("component " + std::to_string(component));
      return;
    }
    if (bits(info, 2, 0) != 0 || info1 != 0) violation("not pitch-linear YUV planes");
    if (bits(info, 5, 3) != component || bits(param, 21, 19) != component) violation("the chroma modes disagree");
    if (bits(param, 22, 22) != 0 || bits(param, 25, 23) != 0 || bits(param, 27, 26) != 0 || bits(param, 29, 28) != 0 || bits(info, 31, 30) != 0) {
      violation("motion JPEG type, output type, scaling or chroma subsampling not 0");
    }
    const uint32_t mcu_w = bits(frame_size, 11, 0), mcu_h = bits(frame_size, 27, 16);
    const uint32_t count = component == 0 ? 1 : 3;
    uint32_t hb[3] = {1, 1, 1}, vb[3] = {1, 1, 1}, slot[3] = {}, quant_slot[3] = {};
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t b = word(s, 0x048 + 4 * i);
      if (bits(b, 1, 0) != bits(b, 3, 2)) violation("a component's DC and AC tables in different slots");
      slot[i] = bits(b, 1, 0);
      quant_slot[i] = bits(b, 5, 4);
      hb[i] = bits(b, 11, 8);
      vb[i] = bits(b, 15, 12);
      if (slot[i] > 2 || hb[i] == 0 || vb[i] == 0) violation("block control " + std::to_string(i));
    }
    static const uint32_t kLuma[5][2] = {{1, 1}, {2, 2}, {2, 1}, {1, 2}, {1, 1}};
    if (hb[0] != kLuma[component][0] || vb[0] != kLuma[component][1] || (count == 3 && (hb[1] != 1 || vb[1] != 1 || hb[2] != 1 || vb[2] != 1))) {
      violation("block counts do not match the sampling");
      return;
    }
    if (bits(info, 17, 6) != mcu_w * hb[0] || bits(info, 29, 18) != mcu_h * vb[0]) violation("PDMA size in 8x8 blocks");
    const uint32_t packet = word(s, 0x010);
    if (bits(packet, 3, 0) != 8 * vb[0] - 1 || bits(packet, 10, 8) != hb[0] * vb[0] || bits(packet, 7, 4) != (count == 3 ? 7u : 0u) ||
        bits(packet, 13, 11) != (count == 3 ? 2u : 0u)) {
      violation("packet info");
    }
    if (bits(output, 1, 0) != hb[0] - 1 || bits(output, 3, 2) != vb[0] - 1 || bits(output, 11, 8) != 8 || bits(output, 15, 12) != 8 ||
        bits(output, 31, 24) != 0xff) {
      violation("output info");
    }
    const uint32_t luma_width = mcu_w * 8 * hb[0], luma_rows = mcu_h * 8 * vb[0];
    if (luma_stride < luma_width || (count == 3 && chroma_stride < mcu_w * 8)) violation("a stride is smaller than its plane");
    uint8_t* planes[3] = {buffer(c, 0x714, uint64_t{luma_stride} * luma_rows, "luma plane"), nullptr, nullptr};
    if (count == 3) {
      planes[1] = buffer(c, 0x718, uint64_t{chroma_stride} * mcu_h * 8, "chroma U plane");
      planes[2] = buffer(c, 0x71c, uint64_t{chroma_stride} * mcu_h * 8, "chroma V plane");
    } else if (c.methods.count(0x718) || c.methods.count(0x71c)) {
      violation("chroma planes for a grey picture");
    }
    const uint8_t* data = buffer(c, 0x710, bitstream_size, "bitstream", bitstream_offset);
    if (!planes[0] || (count == 3 && (!planes[1] || !planes[2])) || !data) return;

    // The tables of each slot used.
    Table dc[3], ac[3];
    for (uint32_t t = 0; t < 3; ++t) {
      for (uint32_t a = 0; a < 2; ++a) {
        Table& table = a ? ac[t] : dc[t];
        for (uint32_t l = 0; l < 16; ++l) {
          const uint32_t w = word(s, 0x060 + 4 * ((2 * t + a) * 16 + l));
          const bool used = t < count;
          if (used && (bits(w, 0, 0) != a || bits(w, 2, 1) != t || bits(w, 6, 3) != l)) violation("a MINCODE entry names another position");
          table.valptr[l + 1] = bits(w, 14, 7);
          table.mincode[l + 1] = bits(w, 31, 15);
        }
        const uint32_t first = a ? 12 : 0, size = a ? 162 : 12;
        for (uint32_t i = 0; i < size; ++i) {
          const uint32_t w = word(s, 0x1e0 + 4 * (t * 174 + first + i));
          if (w != 0 && (bits(w, 0, 0) != a || bits(w, 2, 1) != t || bits(w, 10, 3) != i)) violation("a symbol entry names another position");
          table.symbols.push_back(uint8_t(bits(w, 18, 11)));
        }
      }
    }
    static const uint8_t kZigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                        41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                        30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
    Bits b;
    b.data = data;
    b.size = bitstream_size;
    int32_t prediction[3] = {};
    bool bad = false;
    uint32_t mcu = 0, next_restart = 0, x = 0, y = 0;
    const uint32_t total = mcu_w * mcu_h;
    for (; mcu < total && !bad; ++mcu) {
      if (restart != 0 && mcu != 0 && mcu % restart == 0) {
        if (!b.restart(next_restart)) {
          bad = true;
          break;
        }
        next_restart = (next_restart + 1) & 7;
        for (int32_t& p : prediction) p = 0;
      }
      x = mcu % mcu_w;
      y = mcu / mcu_w;
      for (uint32_t i = 0; i < count && !bad; ++i) {
        const uint32_t stride = i == 0 ? luma_stride : chroma_stride;
        for (uint32_t by = 0; by < vb[i] && !bad; ++by) {
          for (uint32_t bx = 0; bx < hb[i] && !bad; ++bx) {
            int32_t coefficients[64] = {};
            uint32_t symbol = 0;
            if (!decode_symbol(b, dc[slot[i]], &symbol) || symbol > 11) {
              bad = true;
              break;
            }
            prediction[i] += extend(b.take(symbol), symbol);
            coefficients[0] = prediction[i] * int32_t(s[0xa40 + 0 * 4 + quant_slot[i]]);
            for (uint32_t k = 1; k < 64;) {
              if (!decode_symbol(b, ac[slot[i]], &symbol)) {
                bad = true;
                break;
              }
              const uint32_t run = symbol >> 4, size = symbol & 15;
              if (size == 0) {
                if (run != 15) break;
                k += 16;
                continue;
              }
              k += run;
              if (k > 63) {
                bad = true;
                break;
              }
              coefficients[kZigzag[k]] = extend(b.take(size), size) * int32_t(s[0xa40 + k * 4 + quant_slot[i]]);
              ++k;
            }
            if (b.overrun) bad = true;
            uint8_t pixels[64];
            idct(coefficients, pixels);
            const uint64_t px = (uint64_t{x} * hb[i] + bx) * 8, py = (uint64_t{y} * vb[i] + by) * 8;
            for (uint32_t r = 0; r < 8; ++r) memcpy(planes[i] + (py + r) * stride + px, pixels + 8 * r, 8);
          }
        }
      }
    }
    const uint32_t result = bad ? kInvalidInput : 0;
    if (!bad) ++decoded_clean;
    auto put = [&](uint32_t offset, uint32_t value) {
      for (uint32_t i = 0; i < 4; ++i) status[offset + i] = uint8_t(value >> (8 * i));
    };
    put(0x00, uint32_t(b.position));
    put(0x04, mcu_w ? mcu % mcu_w : 0);
    put(0x08, mcu_w ? mcu / mcu_w : 0);
    put(0x0c, 1000 + mcu);
    put(0x10, error_status != 0 ? error_status : result);
  }

  DmaArena& arena_;
  uint32_t class_;
  std::map<uint32_t, Channel> channels_;
};

}  // namespace drivertest
