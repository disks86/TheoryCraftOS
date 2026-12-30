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

// Host tests only: the EVO1 display engine of an NV50-family board (docs/Hardware/Nvidia/DisplayEvo.md 5 to 7, NV50Tesla.md 12) installed on
// a FakeNv50Board's BAR0 model, for the device tests that start the whole GPU with its display. Written from the documents, not from the
// driver: the capability source 0x614004, the interrupt status registers 0x610020 / 0x610024 (write one to clear), CHAN_CTRL of the core
// channel at 0x610200 (a start runs at once, state 2), the push address at 0x610204 (VRAM target: (address >> 8) | 1), the core user area
// at 0x640000 where a PUT write makes GET equal PUT and the methods from the old PUT are decoded from the push buffer in VRAM, and the core
// notifier: GET_CAPABILITIES (0x8c) sets the DONE bit of CAPABILITIES_1, an UPDATE (0x80) with NOTIFY sets word 0. The sync buffer is found
// the way the engine finds it: INST (0x610010) gives the instance block, the RAMHT entry of 0xf0000000 for user 0 the ctxdma (NV50 context:
// object offset in bits 27:10), word 2 of the NV50 ctxdma its start (6.5).
//
// `light_head0()` arms SOR 0 for head 0 with a 1080p raster, as a VBIOS would leave it.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeNv50Board.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"

namespace nv50test {

struct FakeNv50DisplayEngine {
  static constexpr uint32_t kCtrl = 0x610200, kPush = 0x610204, kUser = 0x640000;
  static constexpr uint32_t kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u, kBlankEnd = 40u << 16 | 191u,
                            kBlankStart = 1120u << 16 | 2111u;

  explicit FakeNv50DisplayEngine(FakeNv50Board& board) : b(board), evo(*hardware::nv_evo::nv_evo_identify_chipset(board.chipset)) {
    b.bar0.poke(0x614004, (0x7u << 20) | (0x3u << 24) | (0x1u << 28));   // three DACs, two SORs, a PIOR
    b.bar0.define(0x610020).write_one_to_clear();
    b.bar0.define(0x610024).write_one_to_clear();
    b.bar0.define(kCtrl).on_write([this](uint64_t written) {
      uint32_t v = static_cast<uint32_t>(written);
      if ((v & 3u) == 3u) {
        v = (v & ~0x80000000u & ~0x001f0000u) | 0x00020000u;
      } else if ((v & 3u) == 0) {
        v &= ~0x001f0000u;
        last_put = 0;
      }
      b.bar0.poke(kCtrl, v);
    });
    b.bar0.define(kPush).on_write([this](uint64_t v) { push = (uint64_t{static_cast<uint32_t>(v)} & ~uint64_t{0xf}) << 8; });
    b.bar0.define(kUser).on_write([this](uint64_t put) {
      if (push + 0x1000 <= b.vram.size()) {
        const ArrayView<const uint32_t> ring(reinterpret_cast<const uint32_t*>(b.vram.data() + push), 1024);
        if (hardware::nv_evo::nv_evo_decode_push(evo.push_format, ring, last_put, static_cast<uint32_t>(put),
                                                 [this](uint32_t m, uint32_t d) { method(m, d); }) != hardware::nv_evo::NvEvoStatus::Ok) {
          ++decode_errors;
        }
      }
      last_put = static_cast<uint32_t>(put);
      b.bar0.poke(kUser + 4, put);
    });
  }

  void light_head0() {
    b.bar0.poke((hardware::nv_evo::nv_evo_evo1_sors(evo) == 4 ? 0x610794u : 0x610b70u) + 4u, 0x1u | 0x1u << 8 | 0x5u << 16);
    b.bar0.poke(0x610aec + 0x00, kBlankEnd);
    b.bar0.poke(0x610aec + 0x08, kBlankStart);
    b.bar0.poke(0x610aec + 0x10, kTotal);
    b.bar0.poke(0x610aec + 0x18, kSyncEnd);
    b.bar0.poke(0x610ad4, 148500);
  }

  // The RAMHT walk of DisplayEvo.md 6.5 (512 entries, 9-bit fold, user << 5).
  uint64_t sync_buffer() const {
    const uint64_t block = (b.bar0.peek(0x610010) & ~uint64_t{0xff}) << 8;
    constexpr uint32_t kEntries = 512;
    uint32_t hash = 0;
    for (uint32_t rest = 0xf0000000u; rest != 0; rest >>= 9) hash ^= rest & (kEntries - 1);
    for (uint32_t i = 0; i < kEntries; ++i) {
      const uint64_t at = block + ((hash + i) & (kEntries - 1)) * 8;
      const uint32_t context = b.vram.read32(at + 4);
      if (context == 0) return ~uint64_t{0};
      if (b.vram.read32(at) == 0xf0000000u && (context >> 28) == 0) {
        const uint32_t object = (context >> 10) & 0x3ffffu;
        return b.vram.read32(block + object + 8) | (uint64_t{b.vram.read32(block + object + 12) & 0xffu} << 32);
      }
    }
    return ~uint64_t{0};
  }

  void method(uint32_t m, uint32_t d) {
    if (m == 0x84) {
      notify = (d >> 31) != 0;
      offset = d & 0xffcu;
      return;
    }
    if (m != 0x8c && m != 0x80) return;
    const uint64_t sync = sync_buffer();
    if (sync == ~uint64_t{0}) {
      ++lost_notifier;
      return;
    }
    m == 0x8c ? ++caps : ++updates;
    if (!notify) return;
    const uint64_t word = sync + offset + (m == 0x8c ? 4u : 0u);   // CAPABILITIES_1 (NOTIFIER_1) or the notifier status
    b.vram.write32(word, b.vram.read32(word) | 1u);
  }

  FakeNv50Board& b;
  hardware::nv_evo::NvEvoChip evo;
  uint64_t push = 0;
  uint32_t last_put = 0, offset = 0, caps = 0, updates = 0, decode_errors = 0, lost_notifier = 0;
  bool notify = false;
};

}  // namespace nv50test
