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

// Host tests only: the VCN 1.0 block of a Raven-family GPU on the register BAR at the 4.2 bases (segment 0 at 0x7800, segment 1 at
// 0x7E00), its GTT memory and the APU SMU's VCN power, as Vega.md 13.2 and VideoCodecs.md 4.2, 7.6, 10.8.4, 15.2, 15.4 and 18.6
// describe them:
//
//   - UVD_PGFSM_CONFIG (segment 1, 0xC0): every 2-bit tile field written 1 (on) makes its UVD_PGFSM_STATUS (0xC1) field 0, written 2
//     (off) makes it 2; all tiles start off (0x2AAAAA). With `tiles_answer` false the status never changes.
//   - UVD_STATUS (0x5AF) reads with bit 1 (VCPU running, IDLE) set while `firmware_runs` and the SMU has VCN powered.
//   - UVD_LMI_STATUS (0x567) reads with every clean bit set (the memory interface is idle).
//   - the decode ring: a UVD_RBC_RB_WPTR (0x5A5) write runs the ring from UVD_LMI_RBC_RB_64BIT_BAR: a PACKET0 header naming the MMIO dword
//     of UVD_SCRATCH9 (0x7E00 + 0xDD = 0x7EDD, VideoCodecs.md 10.2) writes the next word to UVD_SCRATCH9.
//   - the encode rings: a UVD_RB_WPTR (0x42A) / UVD_RB_WPTR2 (0x425) write moves UVD_RB_RPTR / RPTR2 to the written pointer when the
//     first dword at the old read pointer is END (1).
//   - the JPEG ring: a UVD_JRBC_RB_WPTR (0x509) write runs the ring from UVD_LMI_JRBC_RB_64BIT_BAR: a PACKETJ type-0 header naming the
//     absolute dword of UVD_JPEG_PITCH (0x7E00 + 0x222 = 0x8022, VideoCodecs.md 10.8.1 / 10.8.4) writes the next word to it.
//   Each `*_runs` flag false makes that ring ignore its work.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Video.hpp"
#include "RegisterModel.hpp"

namespace amdgfx9test {

using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

inline constexpr uint32_t kVcnSeg0 = 0x7800, kVcnSeg1 = 0x7E00;
// 8 MiB apart: a UVD 7 VCPU buffer with 40 sessions is about 2.5 MiB.
inline constexpr uint64_t kVideoGttBase = 0x0000FF0000000000ull, kVideoGttStride = 0x800000;

// GTT buffers and the SMU's VCN power for AmdGfx9Video.
class FakeVideoPlatform final : public hardware::amd_gfx9::IAmdGfx9VideoPlatform {
 public:
  explicit FakeVideoPlatform(drivertest::EventLog* log = nullptr) : log_(log) {}
  uint32_t fail_allocation_at = ~uint32_t{0};   // the allocation (counted from 0) that fails
  bool smu_answers = true;
  bool smu_refuses_power_down = false;
  bool vcn_on = false;
  uint32_t power_ups = 0, power_downs = 0, allocations = 0;

  bool allocate_video(uint64_t bytes, hardware::amd_gfx9::GttBuffer* out) override {
    if (allocations++ == fail_allocation_at || bytes > kVideoGttStride || bytes == 0) return false;
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (!slots_[i].empty()) continue;
      slots_[i].assign((bytes + 4095) / 4096 * 1024, 0xA5A5A5A5u);   // poisoned like fresh memory, then zeroed as the contract says
      for (uint32_t& w : slots_[i]) w = 0;
      out->cpu = ByteView(reinterpret_cast<uint8_t*>(slots_[i].data()), slots_[i].size() * 4);   // test storage: dword-aligned vector data
      out->gpu_address = kVideoGttBase + uint64_t{i} * kVideoGttStride;
      out->bus_address = out->gpu_address;
      out->slot = i + 1;
      if (log_) log_->add("video: allocate");
      return true;
    }
    return false;
  }
  void release_video(hardware::amd_gfx9::GttBuffer& buffer) override {
    if (buffer.slot >= 1 && buffer.slot <= kSlots) slots_[buffer.slot - 1].clear();
    buffer = hardware::amd_gfx9::GttBuffer();
  }
  bool vcn_power(bool up) override {
    if (log_) log_->add(up ? "smu: PowerUpVcn" : "smu: PowerDownVcn");
    up ? ++power_ups : ++power_downs;
    if (!smu_answers || (!up && smu_refuses_power_down)) return false;
    vcn_on = up;
    return true;
  }
  uint32_t live() const {
    uint32_t n = 0;
    for (const auto& s : slots_) n += !s.empty();
    return n;
  }
  // The dwords of the buffer that starts at `gpu` (null when none does).
  std::vector<uint32_t>* words(uint64_t gpu) {
    if (gpu < kVideoGttBase || (gpu - kVideoGttBase) % kVideoGttStride != 0) return nullptr;
    const uint64_t slot = (gpu - kVideoGttBase) / kVideoGttStride;
    if (slot >= kSlots || slots_[slot].empty()) return nullptr;
    return &slots_[slot];
  }

 private:
  static constexpr uint32_t kSlots = 12;   // Vega 20's two UVD instances take 8
  drivertest::EventLog* log_;
  std::vector<uint32_t> slots_[kSlots];
};

class FakeAmdGfx9Vcn {
 public:
  drivertest::EventLog log;
  RegisterModel bar{"bar", 0x80000};
  FakeDriverTime time;
  FakeVideoPlatform platform{&log};
  bool firmware_runs = true, tiles_answer = true, decode_runs = true, encode_runs[2] = {true, true}, jpeg_runs = true;
  uint32_t decode_kicks = 0, encode_kicks[2] = {}, jpeg_kicks = 0;   // non-zero write-pointer writes (submissions)

  static constexpr uint64_t at(uint32_t segment_base, uint32_t dword) { return (uint64_t{segment_base} + dword) * 4; }
  static constexpr uint64_t seg1(uint32_t dword) { return at(kVcnSeg1, dword); }
  uint32_t peek1(uint32_t dword) const { return static_cast<uint32_t>(bar.peek(seg1(dword))); }

  FakeAmdGfx9Vcn() {
    bar.poke(seg1(0xC1), 0x2AAAAA);
    bar.define(seg1(0xC0)).on_write([this](uint64_t value) {
      if (!tiles_answer) return;
      uint32_t status = peek1(0xC1);
      for (uint32_t f = 0; f < 11; ++f) {
        const uint32_t c = (static_cast<uint32_t>(value) >> (2 * f)) & 3;
        if (c == 0) continue;
        status = (status & ~(3u << (2 * f))) | ((c == 1 ? 0u : 2u) << (2 * f));
      }
      bar.poke(seg1(0xC1), status);
    });
    bar.define(seg1(0x5AF)).on_read([this](uint64_t value) {
      return (firmware_runs && platform.vcn_on) ? (value | 2) : (value & ~uint64_t{2});
    });
    bar.poke(seg1(0x567), 0x7FFFFFFF);
    bar.define(seg1(0x5A5)).on_write([this](uint64_t wptr) {
      if (wptr == 0) return;   // the start's ring set-up, not a submission
      ++decode_kicks;
      if (decode_runs) run(0x469, 0x468, static_cast<uint32_t>(wptr), 0x7EDD, 0xDD);
    });
    const uint32_t enc_wptr[2] = {0x42A, 0x425}, enc_rptr[2] = {0x429, 0x424}, enc_base[2] = {0x426, 0x421};
    for (uint32_t i = 0; i < 2; ++i) {
      const uint32_t rptr = enc_rptr[i], base = enc_base[i];
      bar.define(seg1(enc_wptr[i])).on_write([this, i, rptr, base](uint64_t wptr) {
        if (wptr == 0) return;
        ++encode_kicks[i];
        if (!encode_runs[i]) return;
        const uint64_t ring = peek1(base) | (uint64_t{peek1(base + 1)} << 32);
        std::vector<uint32_t>* words = platform.words(ring);
        const uint32_t old = peek1(rptr);
        if (words == nullptr || old >= words->size() || (*words)[old] != 1) return;   // END at the read pointer
        bar.poke(seg1(rptr), wptr);
      });
    }
    bar.define(seg1(0x509)).on_write([this](uint64_t wptr) {
      if (wptr == 0) return;
      ++jpeg_kicks;
      if (jpeg_runs) run(0x503, 0x504, static_cast<uint32_t>(wptr), 0x8022, 0x222);
    });
  }

 private:
  // Runs the ring at the address in (low, high) up to `wptr`: every (header, value) pair with that header writes `target`.
  void run(uint32_t low, uint32_t high, uint32_t wptr, uint32_t header, uint32_t target) {
    const uint64_t ring = peek1(low) | (uint64_t{peek1(high)} << 32);
    std::vector<uint32_t>* words = platform.words(ring);
    if (words == nullptr) return;
    for (uint32_t i = 0; i + 1 < wptr && i + 1 < words->size(); ++i) {
      if ((*words)[i] == header) bar.poke(seg1(target), (*words)[i + 1]);
    }
  }
};

}  // namespace amdgfx9test
