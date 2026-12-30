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

// Host tests only: a Navi 1x VCN 2.0 / JPEG 2.0 block on the register BAR at the 5.1 bases (segment 0 at 0x7800, segment 1 at 0x7E00),
// the doorbell BAR, and GTT memory, as Navi1x.md 13 and VideoCodecs.md 5, 7.6, 7.7, 7.9, 15.2, 15.3 describe them:
//
//   - UVD_PGFSM_CONFIG: every 2-bit tile field written 1 (on) makes its UVD_PGFSM_STATUS field 0, written 2 (off) makes it 2 (all tiles
//     start off); with `tiles_answer` false the status never changes.
//   - UVD_STATUS reads with bit 1 (firmware running) set while `firmware_runs`.
//   - UVD_POWER_STATUS in DPG mode (UVD_PG_MODE set) reads state 1, or 2 while a DPG pause is acknowledged; UVD_DPG_PAUSE acknowledges
//     NJ_PAUSE_DPG_REQ (unless `pause_acknowledged` is false). UVD_DPG_LMA_CTL writes are counted.
//   - the decode ring: a UVD_RBC_RB_WPTR write runs the ring from the start; a PACKET0 of the internal UVD_SCRATCH9 (0xc01d) writes it.
//   - the encode rings: a doorbell write at D + 2 + i moves UVD_RB_RPTR(2) to the written pointer; the JPEG ring: a doorbell write at
//     D + 1 runs the ring, a PACKETJ of JPEG_PITCH writes UVD_JPEG_PITCH. Each `*_runs` flag false makes that ring ignore its work.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xVideo.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoPackets.hpp"
#include "RegisterModel.hpp"

namespace navi1xtest {

using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

inline constexpr uint32_t kVcnBase0 = 0x7800, kVcnBase1 = 0x7E00;
inline constexpr uint64_t kGttBase = 0x0000000040000000ull, kGttStride = 0x100000;

class FakeVideoMemory final : public hardware::amd_navi1x::IAmdNavi1xGpuMemory {
 public:
  uint32_t fail_at = ~uint32_t{0};   // the allocation (counted from 0) that fails

  bool allocate(uint64_t bytes, uint64_t, hardware::amd_fw::Placement, hardware::amd_fw::GpuBuffer* out) override {
    if (count_++ == fail_at || bytes > kGttStride) return false;
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (!slots_[i].empty()) continue;
      slots_[i].assign((bytes + 3) / 4, 0);
      out->cpu = ByteView(reinterpret_cast<uint8_t*>(slots_[i].data()), bytes);   // test storage: dword-aligned vector data
      out->gpu_address = kGttBase + i * kGttStride;
      out->cookie = i;
      out->in_vram = false;
      return true;
    }
    return false;
  }
  void release(hardware::amd_fw::GpuBuffer& buffer) override {
    if (buffer.cookie < kSlots) slots_[buffer.cookie].clear();
    buffer = hardware::amd_fw::GpuBuffer{};
  }
  uint32_t live() const {
    uint32_t n = 0;
    for (const auto& s : slots_) n += !s.empty();
    return n;
  }
  // The dwords at a GPU address (empty when no buffer holds it).
  const uint32_t* words(uint64_t gpu, uint32_t* count) const {
    if (gpu < kGttBase) return nullptr;
    const uint64_t slot = (gpu - kGttBase) / kGttStride;
    if (slot >= kSlots || slots_[slot].empty() || (gpu - kGttBase) % kGttStride != 0) return nullptr;
    *count = static_cast<uint32_t>(slots_[slot].size());
    return slots_[slot].data();
  }

 private:
  static constexpr uint32_t kSlots = 16;
  std::vector<uint32_t> slots_[kSlots];
  uint32_t count_ = 0;
};

class FakeAmdNavi1xVcn {
 public:
  RegisterModel bar{"bar", 0x80000};
  RegisterModel doorbells{"doorbell", 0x2000};
  FakeDriverTime time;
  FakeVideoMemory memory;
  bool firmware_runs = true, tiles_answer = true, decode_runs = true, encode_runs[2] = {true, true}, jpeg_runs = true;
  bool pause_acknowledged = true;
  uint32_t encode_kicks[2] = {}, jpeg_kicks = 0, pauses = 0, lma_writes = 0;
  bool paused = false;

  static uint64_t offset(hardware::amd_video::reg::Reg r) { return (uint64_t{r.segment != 0 ? kVcnBase1 : kVcnBase0} + r.dword) * 4; }
  uint32_t read(hardware::amd_video::reg::Reg r) const { return static_cast<uint32_t>(bar.peek(offset(r))); }

  FakeAmdNavi1xVcn() {
    namespace v = hardware::amd_video::reg::vcn20;
    bar.poke(offset(v::kUvdPgfsmStatus), 0x00AAAAAA);
    bar.define(offset(v::kUvdPgfsmConfig)).on_write([this](uint64_t value) {
      if (!tiles_answer) return;
      uint32_t status = read(hardware::amd_video::reg::vcn20::kUvdPgfsmStatus);
      for (uint32_t f = 0; f < 12; ++f) {
        const uint32_t c = (static_cast<uint32_t>(value) >> (2 * f)) & 3;
        if (c == 0) continue;
        status = (status & ~(3u << (2 * f))) | ((c == 1 ? 0u : 2u) << (2 * f));
      }
      bar.poke(offset(hardware::amd_video::reg::vcn20::kUvdPgfsmStatus), status);
    });
    bar.define(offset(v::kUvdStatus)).on_read([this](uint64_t value) { return firmware_runs ? (value | 2) : (value & ~uint64_t{2}); });
    bar.define(offset(v::kUvdPowerStatus)).on_read([this](uint64_t value) {
      if ((value & 4) == 0) return value;
      return (value & ~uint64_t{3}) | (paused ? 2 : 1);
    });
    bar.define(offset(v::kUvdDpgPause)).on_write([this](uint64_t value) {
      const bool request = (value & 4) != 0;
      const bool now = request && pause_acknowledged;
      if (now && !paused) ++pauses;
      paused = now;
      bar.poke(offset(hardware::amd_video::reg::vcn20::kUvdDpgPause), now ? (value | 8) : (value & ~uint64_t{8}));
    });
    bar.define(offset(v::kUvdDpgLmaCtl)).on_write([this](uint64_t) { ++lma_writes; });
    bar.define(offset(v::kUvdRbcRbWptr)).on_write([this](uint64_t wptr) {
      if (!decode_runs) return;
      run_ring(v::kUvdLmiRbcRb64bitBarLow, v::kUvdLmiRbcRb64bitBarHigh, static_cast<uint32_t>(wptr), 0xC01D, v::kUvdScratch9);
    });
    for (uint32_t i = 0; i < 2; ++i) {
      doorbells.define(uint64_t{hardware::amd_navi1x::kVcnDoorbell + 2 + i} * 4).on_write([this, i](uint64_t wptr) {
        ++encode_kicks[i];
        if (encode_runs[i]) bar.poke(offset(i == 0 ? v::kUvdRbRptr : v::kUvdRbRptr2), wptr);
      });
    }
    doorbells.define(uint64_t{hardware::amd_navi1x::kVcnDoorbell + 1} * 4).on_write([this](uint64_t wptr) {
      ++jpeg_kicks;
      hardware::amd_video::JpegRingRegs r;
      if (!jpeg_runs || !hardware::amd_video::jpeg_ring_regs(hardware::amd_video::JpegModel::Jpeg20, &r)) return;
      run_ring(v::kUvdLmiJrbcRb64bitBarLow, v::kUvdLmiJrbcRb64bitBarHigh, static_cast<uint32_t>(wptr), r.jpeg_pitch & 0x3FFFF, v::kUvdJpegPitch);
    });
  }

 private:
  // Runs the ring up to `wptr`: every (header, value) pair whose header is `header` writes `target`.
  void run_ring(hardware::amd_video::reg::Reg low, hardware::amd_video::reg::Reg high, uint32_t wptr, uint32_t header,
                hardware::amd_video::reg::Reg target) {
    const uint64_t base = read(low) | (uint64_t{read(high)} << 32);
    uint32_t count = 0;
    const uint32_t* words = memory.words(base, &count);
    if (words == nullptr) return;
    for (uint32_t i = 0; i + 1 < wptr && i + 1 < count; ++i) {
      if (words[i] == header) bar.poke(offset(target), words[i + 1]);
    }
  }
};

}  // namespace navi1xtest
