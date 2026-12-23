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

// A register model of the display interrupt hierarchy (docs/Hardware/Intel/DisplaySkylakeAndLater.md 14.1-14.3) for the host tests:
//   - every leaf IIR is write-one-to-clear; raise() sets bits in one behind the driver's back
//   - the level registers compute their pending bits from the IIRs on every read: GEN8_MASTER_IRQ / GEN11_DISPLAY_INT_CTL (pipes
//     16 + pipe, DE_PORT 20, DE_HPD 21, DE_MISC 22, DE_PCH 23 for the south display or PICA), GEN11_GFX_MSTR_IRQ (display 16, GU_MISC
//     29, plus `gt_level` for the GT units), DG1_MSTR_TILE_INTR (tile 0 bit 0); the enable bit 31 is what was last written
//   - the hot-plug control registers keep their enables and have write-one-to-clear status bits (SPT layout or the nibble layout)
//   - PIPEDMC_INTERRUPT, DSI_INTR_IDENT, UNDERRUN_DBG1 and GEN12_DCPR_STATUS_1 bit 21 are write-one-to-clear; UNDERRUN_DBG2 clears when
//     bit 31 is written
//   - everything else is plain storage
#pragma once
#include <stdint.h>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelDisplaySklIrq {
 public:
  static constexpr uint32_t kMaster = 0x44200, kGfxMstr = 0x190010, kTile = 0x190008;
  static constexpr uint32_t kPortIir = 0x44448, kMiscIir = 0x44468, kHpdIir = 0x44478, kPicaIir = 0x16FE58, kSdeIir = 0xC4008;
  static constexpr uint32_t kGuMiscIir = 0x444F8;
  static constexpr uint32_t pipe_iir(uint32_t pipe) { return 0x44408 + 0x10 * pipe; }
  static constexpr uint32_t pipe_imr(uint32_t pipe) { return 0x44404 + 0x10 * pipe; }
  static constexpr uint32_t pipe_ier(uint32_t pipe) { return 0x4440C + 0x10 * pipe; }

  RegisterModel r{"skl-irq", 0x200000};
  uint32_t gt_level = 0;

  // `spt_layout`: PCH_PORT_HOTPLUG at 0xC4030 (SPT/CNP/Broxton) rather than SHOTPLUG_CTL_DDI.
  FakeIntelDisplaySklIrq(uint8_t version, bool discrete, bool spt_layout) {
    for (uint32_t pipe = 0; pipe < 4; ++pipe) r.define(pipe_iir(pipe)).write_one_to_clear();
    for (uint32_t iir : {kPortIir, kMiscIir, kHpdIir, kPicaIir, kSdeIir, kGuMiscIir}) r.define(iir).write_one_to_clear();
    if (version <= 10) {
      r.define(kMaster).on_read([this](uint64_t v) { return (v & 0x80000000u) | display_level(); });
    } else {
      r.define(kMaster).on_read([this](uint64_t v) { return (v & 0x80000000u) | display_level(); });
      r.define(kGfxMstr).on_read([this](uint64_t v) { return (v & 0x80000000u) | gfx_level(); });
      if (discrete) r.define(kTile).on_read([this](uint64_t v) { return (v & 0x80000000u) | (gfx_level() ? 1u : 0u); });
    }
    r.define(0xC4030).write_one_to_clear(spt_layout ? 0x03030303u : 0x33333333u);
    r.define(0xC403C).write_one_to_clear(spt_layout ? 0x3u : 0u);
    r.define(0xC4034).write_one_to_clear(0x33333333u);
    r.define(0x44030).write_one_to_clear(0x33333333u);
    r.define(0x44038).write_one_to_clear(0x33333333u);
    for (uint32_t tc = 0; tc < 4; ++tc) r.define(0x16F270 + 0x200 * tc).write_one_to_clear(0x33u);
    for (uint32_t pipe = 0; pipe < 4; ++pipe) {
      r.define(0x5F190 + 0x400 * pipe).write_one_to_clear();
      r.define(0x70064 + 0x1000 * pipe).write_one_to_clear();
      r.define(0x70068 + 0x1000 * pipe).on_write([this, pipe](uint64_t v) {
        if (v & 0x80000000u) r.poke(0x70068 + 0x1000 * pipe, 0);
      });
    }
    r.define(0x46440).write_one_to_clear(1u << 21);
    r.define(0x6B074).write_one_to_clear(0x80000000u);
    r.define(0x6B874).write_one_to_clear(0x80000000u);
  }

  void raise(uint32_t iir, uint32_t bits) { r.poke_bits(iir, bits); }

  uint32_t display_level() const {
    uint32_t level = 0;
    for (uint32_t pipe = 0; pipe < 4; ++pipe) level |= r.peek(pipe_iir(pipe)) ? 1u << (16 + pipe) : 0u;
    level |= r.peek(kPortIir) ? 1u << 20 : 0u;
    level |= r.peek(kHpdIir) ? 1u << 21 : 0u;
    level |= r.peek(kMiscIir) ? 1u << 22 : 0u;
    level |= (r.peek(kSdeIir) | r.peek(kPicaIir)) ? 1u << 23 : 0u;
    return level;
  }
  uint32_t gfx_level() const {
    return (display_level() ? 1u << 16 : 0u) | (r.peek(kGuMiscIir) ? 1u << 29 : 0u) | gt_level;
  }
};

}  // namespace drivertest
