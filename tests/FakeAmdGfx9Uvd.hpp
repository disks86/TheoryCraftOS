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

// Host tests only: the UVD 7 instances of Vega 10/12 (one, segment 1 at 0x7E00) and Vega 20 (a second one, segment 1 at 0x9000) on the
// register BAR, as Vega.md 13.2 and VideoCodecs.md 4.2, 7.4, 9.2, 18.6 and VideoCodecs.Sequences.md 3 describe them. Per instance, with
// every register at segment 1 + its dword:
//
//   - UVD_PG0_CC_UVD_HARVESTING (0xC7): `harvested[i]` sets UVD_DISABLE (bit 1).
//   - UVD_STATUS (0x5AF) reads with bit 1 (the firmware reports it runs) while `firmware_runs[i]`, UVD_VCPU_CNTL.CLK_EN (bit 9) is set
//     and UVD_SOFT_RESET.VCPU_SOFT_RESET (bit 3) is clear: the VCPU runs only with its clock on and out of reset.
//   - the decode ring: a non-zero UVD_RBC_RB_WPTR (0x5A5) write runs the ring from UVD_LMI_RBC_RB_64BIT_BAR (0x469 low, 0x468 high): a
//     PACKET0 header naming the MMIO dword of this instance's UVD_CONTEXT_ID (segment 1 + 0x5BD, VideoCodecs.md 10.2) writes the next
//     word to UVD_CONTEXT_ID.
//   - the encode rings: a UVD_RB_WPTR (0x42A) / UVD_RB_WPTR2 (0x425) write moves UVD_RB_RPTR / RPTR2 to the written pointer when the
//     dword at the old read pointer of the ring at UVD_RB_BASE_LO/HI (0x426 / 0x421) is END (1).
//   Each `*_runs` flag false makes that ring ignore its work.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeAmdGfx9Vcn.hpp"

namespace amdgfx9test {

inline constexpr uint32_t kUvdSeg1[2] = {0x7E00, 0x9000};

class FakeAmdGfx9Uvd {
 public:
  drivertest::EventLog log;
  RegisterModel bar{"bar", 0x80000};
  FakeDriverTime time;
  FakeVideoPlatform platform{&log};
  bool firmware_runs[2] = {true, true}, decode_runs[2] = {true, true};
  bool encode_runs[2][2] = {{true, true}, {true, true}};
  uint32_t decode_kicks[2] = {}, encode_kicks[2][2] = {};

  static constexpr uint64_t reg(uint32_t instance, uint32_t dword) { return (uint64_t{kUvdSeg1[instance]} + dword) * 4; }
  uint32_t peek(uint32_t instance, uint32_t dword) const { return static_cast<uint32_t>(bar.peek(reg(instance, dword))); }
  void set_harvested(uint32_t instance, bool harvested) { bar.poke(reg(instance, 0xC7), harvested ? 2u : 0u); }

  FakeAmdGfx9Uvd() {
    for (uint32_t i = 0; i < 2; ++i) {
      bar.define(reg(i, 0x5AF)).on_read([this, i](uint64_t value) {
        const bool clock = (peek(i, 0x598) & (1u << 9)) != 0, reset = (peek(i, 0x5A0) & (1u << 3)) != 0;
        return (firmware_runs[i] && clock && !reset) ? (value | 2) : (value & ~uint64_t{2});
      });
      bar.define(reg(i, 0x5A5)).on_write([this, i](uint64_t wptr) {
        if (wptr == 0) return;   // the start's ring set-up, not a submission
        ++decode_kicks[i];
        if (!decode_runs[i]) return;
        const uint64_t ring = peek(i, 0x469) | (uint64_t{peek(i, 0x468)} << 32);
        std::vector<uint32_t>* words = platform.words(ring);
        if (words == nullptr) return;
        const uint32_t header = kUvdSeg1[i] + 0x5BD;
        for (uint32_t w = 0; w + 1 < wptr && w + 1 < words->size(); ++w) {
          if ((*words)[w] == header) bar.poke(reg(i, 0x5BD), (*words)[w + 1]);
        }
      });
      const uint32_t enc_wptr[2] = {0x42A, 0x425}, enc_rptr[2] = {0x429, 0x424}, enc_base[2] = {0x426, 0x421};
      for (uint32_t e = 0; e < 2; ++e) {
        const uint32_t rptr = enc_rptr[e], base = enc_base[e];
        bar.define(reg(i, enc_wptr[e])).on_write([this, i, e, rptr, base](uint64_t wptr) {
          if (wptr == 0) return;
          ++encode_kicks[i][e];
          if (!encode_runs[i][e]) return;
          const uint64_t ring = peek(i, base) | (uint64_t{peek(i, base + 1)} << 32);
          std::vector<uint32_t>* words = platform.words(ring);
          const uint32_t old = peek(i, rptr);
          if (words == nullptr || old >= words->size() || (*words)[old] != 1) return;   // END at the read pointer
          bar.poke(reg(i, rptr), wptr);
        });
      }
    }
  }
};

}  // namespace amdgfx9test
