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

// The pushbuffer headers of docs/Hardware/Nvidia/NV50Tesla.md 10.4 and the copy engine's method stream of 13.6. A model of the class
// written from 13.6 (the method table, the field masks that answer INVALID_BITFIELD, EXEC with the linear flags, FORMAT's component
// selectors and the two query forms) decodes the pushbuffer as PFIFO would and runs each copy on a byte array, so the test checks what
// the stream does, not only its words.
#include <stdint.h>
#include <string.h>
#include <map>
#include <vector>
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50CopyEngine.hpp"

using namespace hardware::nv_nv50;

namespace {

// ---- A model of class 85b5 (13.6) on a flat memory ----
struct CeModel {
  std::vector<uint8_t> memory = std::vector<uint8_t>(1 << 20, 0);
  std::map<uint32_t, uint32_t> state;
  int invalid_bitfield = 0, illegal_method = 0, copies = 0;
  uint32_t last_subchannel = 99;

  static uint32_t mask_of(uint32_t method) {
    switch (method) {
      case 0x200: case 0x220: return 0xfff;
      case 0x204: case 0x214: case 0x224: case 0x234: return 0x7ffff;
      case 0x208: case 0x218: case 0x228: case 0x238: return 0x1fff;
      case 0x20c: case 0x22c: return 0x7ff;
      case 0x210: case 0x230: return 0xfff;
      case 0x30c: case 0x314: case 0x338: return 0xff;
      case 0x31c: case 0x320: return 0x7ffff;
      case 0x324: return 0xffff;
      case 0x328: return 0x1fff;
      case 0x32c: return 0x0333ffff;
      case 0x300: return 0x3111;
      case 0x000: case 0x100: case 0x140: case 0x180: case 0x184: case 0x188: case 0x304: case 0x310: case 0x318: case 0x330: case 0x334:
      case 0x33c: case 0x340: return 0xffffffffu;
      default: return 0;
    }
  }
  uint64_t address(uint32_t high, uint32_t low) { return (uint64_t{state[high]} << 32) | state[low]; }
  void method(uint32_t subchannel, uint32_t m, uint32_t data) {
    last_subchannel = subchannel;
    const uint32_t mask = mask_of(m);
    if (mask == 0) {
      ++illegal_method;
      return;
    }
    if (data & ~mask) {
      ++invalid_bitfield;
      return;
    }
    state[m] = data;
    if (m == 0x300) exec(data);
  }
  void exec(uint32_t e) {
    ++copies;
    const bool src_linear = e & 0x10, dst_linear = e & 0x100;
    // The model runs linear copies only (the tiled offsets are 9.6's, tested in Nv50TilingTest).
    if (!src_linear || !dst_linear) return;
    const uint64_t src = address(0x30c, 0x310), dst = address(0x314, 0x318);
    const uint32_t src_pitch = state[0x31c], dst_pitch = state[0x320], xcnt = state[0x324], ycnt = state[0x328];
    if (e & 0x1) {
      const uint32_t format = state[0x32c];
      const uint32_t csize = ((format >> 16) & 3) + 1, scomp = ((format >> 20) & 3) + 1, dcomp = ((format >> 24) & 3) + 1;
      for (uint32_t y = 0; y < ycnt; ++y) {
        for (uint32_t x = 0; x < xcnt; ++x) {
          for (uint32_t c = 0; c < dcomp; ++c) {
            const uint32_t sel = (format >> (4 * c)) & 0xf;
            uint32_t value = 0;
            if (sel < 4 && sel < scomp) memcpy(&value, &memory[src + y * src_pitch + (x * scomp + sel) * csize], csize);
            if (sel == 4) value = state[0x330];
            if (sel == 5) value = state[0x334];
            memcpy(&memory[dst + y * dst_pitch + (x * dcomp + c) * csize], &value, csize);
          }
        }
      }
    } else {
      for (uint32_t y = 0; y < ycnt; ++y) memmove(&memory[dst + y * dst_pitch], &memory[src + y * src_pitch], xcnt);
    }
    if (e & 0x1000) {
      const uint64_t q = address(0x338, 0x33c);
      const uint32_t counter = state[0x340];
      memcpy(&memory[q], &counter, 4);
      if (!(e & 0x2000)) {
        const uint32_t zero = 0;
        const uint64_t time = 0x1122334455667788ull;
        memcpy(&memory[q + 4], &zero, 4);
        memcpy(&memory[q + 8], &time, 8);
      }
    }
  }
  // PFIFO's decode of the headers of 10.4.
  bool run(ArrayView<const uint32_t> words) {
    for (uint64_t i = 0; i < words.size();) {
      const uint32_t h = words[i++];
      const uint32_t subc = (h >> 13) & 7, m = h & 0x1ffc;
      if ((h & 0xffff0003u) == 0x00030000u) {
        if (i >= words.size()) return false;
        const uint32_t count = words[i++] & 0xffffff;
        for (uint32_t k = 0; k < count && i < words.size(); ++k) method(subc, m, words[i++]);
        continue;
      }
      const uint32_t count = (h >> 18) & 0x7ff;
      const bool ni = (h >> 29) == 2;
      if ((h >> 29) != 0 && !ni) return false;
      for (uint32_t k = 0; k < count; ++k) {
        if (i >= words.size()) return false;
        method(subc, ni ? m : m + 4 * k, words[i++]);
      }
    }
    return true;
  }
};

void headers() {
  uint32_t storage[16] = {};
  Nv50PushBuffer push(ArrayView<uint32_t>(storage, 16));
  const uint32_t two[2] = {7, 8};
  CHECK(push.increasing(3, 0x200, ArrayView<const uint32_t>(two, 2)));
  CHECK(storage[0] == ((2u << 18) | (3u << 13) | 0x200) && storage[1] == 7 && storage[2] == 8);
  CHECK(push.non_increasing(5, 0x1988, ArrayView<const uint32_t>(two, 2)));
  CHECK(storage[3] == (0x40000000u | (2u << 18) | (5u << 13) | 0x1988));
  CHECK(push.long_non_increasing(1, 0x15e8, ArrayView<const uint32_t>(two, 2)));
  CHECK(storage[6] == (0x00030000u | (1u << 13) | 0x15e8) && storage[7] == 2 && storage[8] == 7);
  CHECK(push.size() == 10 && !push.overflowed());
  // Refusals: subchannel 8, misaligned, beyond 0x1ffc, a run that walks past 0x1ffc, an empty run.
  CHECK(!push.single(8, 0x100, 0));
  push.truncate(push.size());
  CHECK(!push.single(0, 0x102, 0));
  push.truncate(push.size());
  CHECK(!push.single(0, 0x2000, 0));
  push.truncate(push.size());
  CHECK(!push.increasing(0, 0x1ffc, ArrayView<const uint32_t>(two, 2)));
  push.truncate(push.size());
  CHECK(!push.increasing(0, 0x100, ArrayView<const uint32_t>()));
  push.truncate(push.size());
  CHECK(push.size() == 10);
  // Too many words for the short count.
  static uint32_t many[2048];
  static uint32_t big[4096];
  Nv50PushBuffer large(ArrayView<uint32_t>(big, 4096));
  CHECK(!large.non_increasing(0, 0x100, ArrayView<const uint32_t>(many, 2048)));
  large.clear();
  CHECK(large.long_non_increasing(0, 0x100, ArrayView<const uint32_t>(many, 2048)) && large.size() == 2050 && big[1] == 2048);
  // Full: refused, overflowed until cleared, nothing partial written.
  CHECK(push.increasing(0, 0x100, ArrayView<const uint32_t>(two, 2)));
  uint32_t five[5] = {};
  CHECK(!push.increasing(0, 0x100, ArrayView<const uint32_t>(five, 5)) && push.overflowed() && push.size() == 13);
  CHECK(!push.single(0, 0x100, 1));   // stays refused
  push.clear();
  CHECK(push.size() == 0 && !push.overflowed() && push.single(0, 0x100, 1));
}

void tile_shifts() {
  Nv50CeTileShifts s = nv50_ce_tile_shifts(0x000);
  CHECK(s.x == 6 && s.y == 2 && s.z == 0);
  s = nv50_ce_tile_shifts(0x240);   // bits 7:4 = 4 (2 + 4 = 6), bits 11:8 = 2
  CHECK(s.x == 6 && s.y == 6 && s.z == 2);
  s = nv50_ce_tile_shifts(0x00e);
  CHECK(s.x == 4 && s.y == 2);
  s = nv50_ce_tile_shifts(0x020, true);
  CHECK(s.y == 5);
}

Nv50CeCopy linear_copy(uint64_t src, uint64_t dst, uint32_t pitch, uint32_t xcnt, uint32_t ycnt) {
  Nv50CeCopy c;
  c.src.address = src;
  c.dst.address = dst;
  c.src.pitch = c.dst.pitch = pitch;
  c.xcnt = xcnt;
  c.ycnt = ycnt;
  return c;
}

void copies() {
  static uint32_t storage[256];
  Nv50PushBuffer push(ArrayView<uint32_t>(storage, 256));
  CeModel ce;
  for (uint32_t i = 0; i < 0x1000; ++i) ce.memory[0x10000 + i] = static_cast<uint8_t>(i * 13 + 5);
  // A linear 64 x 16 copy with pitch 256, then a short query.
  Nv50CeCopy c = linear_copy(0x10000, 0x40000, 256, 64, 16);
  c.query = true;
  c.short_query = true;
  c.query_address = 0x80000;
  c.query_counter = 0xabc;
  CHECK(nv50_ce_copy(push, 4, c) == Nv50CeStatus::Ok);
  CHECK(nv50_ce_exec(c) == (0x10 | 0x100 | 0x1000 | 0x2000));
  CHECK(ce.run(push.words()) && ce.copies == 1 && ce.invalid_bitfield == 0 && ce.illegal_method == 0 && ce.last_subchannel == 4);
  for (uint32_t y = 0; y < 16; ++y) CHECK(memcmp(&ce.memory[0x40000 + y * 256], &ce.memory[0x10000 + y * 256], 64) == 0);
  CHECK(ce.memory[0x40000 + 64] == 0);   // only xcnt bytes per line
  uint32_t q = 0;
  memcpy(&q, &ce.memory[0x80000], 4);
  CHECK(q == 0xabc && ce.memory[0x80004] == 0);
  // The same with the long query (16 bytes).
  push.clear();
  c.short_query = false;
  CHECK(nv50_ce_copy(push, 4, c) == Nv50CeStatus::Ok && ce.run(push.words()));
  uint64_t t = 0;
  memcpy(&t, &ce.memory[0x80008], 8);
  CHECK(t == 0x1122334455667788ull);

  // Remap: 4-byte RGBA (4 components of 1 byte) to BGR with the constant in A (selectors 2, 1, 0, 4).
  push.clear();
  Nv50CeCopy r = linear_copy(0x10000, 0x50000, 64, 16, 2);
  r.remap = true;
  r.format = (0u << 16) | (3u << 20) | (3u << 24) | (4u << 12) | (0u << 8) | (1u << 4) | 2u;
  r.const0 = 0x7f;
  CHECK(nv50_ce_copy(push, 0, r) == Nv50CeStatus::Ok && ce.run(push.words()) && ce.invalid_bitfield == 0);
  for (uint32_t x = 0; x < 16; ++x) {
    const uint8_t* s = &ce.memory[0x10000 + x * 4];
    const uint8_t* d = &ce.memory[0x50000 + x * 4];
    CHECK(d[0] == s[2] && d[1] == s[1] && d[2] == s[0] && d[3] == 0x7f);
  }

  // A tiled source: the tile block goes first, the source pitch word is 0 and EXEC has no source-linear bit.
  push.clear();
  Nv50CeCopy tiled = linear_copy(0x100000, 0x60000, 512, 128, 8);
  tiled.src.linear = false;
  tiled.src.tile_mode = 0x20;
  tiled.src.xsize = 512;
  tiled.src.ysize = 64;
  tiled.src.zsize = 1;
  tiled.src.xoff = 64;
  tiled.src.yoff = 8;
  CHECK(nv50_ce_copy(push, 2, tiled) == Nv50CeStatus::Ok);
  const ArrayView<const uint32_t> w = push.words();
  CHECK(w[0] == nv50_method_header(7, 2, ce::SRC_TILE_MODE) && w[1] == 0x20 && w[2] == 512 && w[3] == 64 && w[4] == 1 && w[5] == 0 &&
        w[6] == 64 && w[7] == 8);
  CHECK(w[8] == nv50_method_header(6, 2, ce::SRC_ADDRESS_HIGH) && w[9] == 0 && w[10] == 0x100000 && w[13] == 0 && w[14] == 512);
  CHECK(w[w.size() - 1] == 0x100 && w[w.size() - 2] == nv50_method_header(1, 2, ce::EXEC));
  CeModel ce2;
  CHECK(ce2.run(w) && ce2.invalid_bitfield == 0 && ce2.illegal_method == 0 && ce2.copies == 1);
}

void refusals() {
  static uint32_t storage[64];
  Nv50PushBuffer push(ArrayView<uint32_t>(storage, 64));
  const Nv50CeCopy good = linear_copy(0, 0x1000, 64, 64, 1);
  // Each field one bit too wide: what the microcode would answer with INVALID_BITFIELD.
  Nv50CeCopy c = good;
  c.xcnt = 0x10000;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.ycnt = 0x2000;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.src.pitch = 0x80000;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.dst.address = uint64_t{1} << 40;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.src.linear = false;
  c.src.tile_mode = 0x1000;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c.src.tile_mode = 0;
  c.src.zsize = 0x800;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c.src.zsize = 1;
  c.src.yoff = 0x2000;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.remap = true;
  c.format = 0x00040000;   // bit 18 is not part of FORMAT
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::InvalidBitfield);
  c = good;
  c.query = true;
  c.query_address = 0x1002;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::BadArgument);
  c = good;
  c.xcnt = 0;
  CHECK(nv50_ce_copy(push, 0, c) == Nv50CeStatus::BadArgument);
  CHECK(nv50_ce_copy(push, 8, good) == Nv50CeStatus::BadArgument);
  CHECK(push.size() == 0);   // nothing written by any refusal
  // A copy that does not fit leaves what was there before it.
  uint32_t small[12] = {};
  Nv50PushBuffer tight(ArrayView<uint32_t>(small, 12));
  CHECK(tight.single(0, 0x100, 0));
  CHECK(nv50_ce_copy(tight, 0, good) == Nv50CeStatus::Overflow && tight.size() == 2 && !tight.overflowed());
  CHECK(nv50_ce_status_name(Nv50CeStatus::InvalidBitfield)[0] == 'I');
}

}  // namespace

int main() {
  headers();
  tile_shifts();
  copies();
  refusals();
  return nv50test::report("Nv50CopyEngineTest");
}
