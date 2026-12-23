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

// The multi-ring JPEG blocks of JPEG 4.0.3 (eight JRBC rings per instance) and JPEG 5.0.1 / 5.0.2 (ten), docs/Hardware/AMD/VideoCodecs.md
// sections 7.9 and 15.5 and VideoCodecs.Sequences.md sections 6.7, 6.8 and 5.3:
//
// - the instance start (4.0.3: the UVDJ tile on, anti-hang off, clock gating off for every ring's decoder, the GFX8 and GFX10 address
//   configuration, JMI out of reset; 5.0.x: anti-hang off, static PG mode, GFX10 through JPEG instance 0's registers, JMI out of reset);
// - each ring's interrupt bit (DJRBC0 << pipe; on 5.0.x pipes 8 and 9 at DJRBC0 << (pipe + 12)) and its JRBC registers, ring k's copies at
//   JRBC0 + delta(k): 0 for ring 0, 0x40 x k - 0xc80 for rings 1-8, 0x40 x k - 0x440 for ring 9 (5.0.x);
// - the stop (JMI reset, 4.0.3: clock gating on, anti-hang on; no tile gating);
// - the doorbell of each ring (VCN_JPEG_DB_CTRL; ring k's copy at (k ? k - 0x15 : 0) on 4.0.3 and at k on 5.0.x), written by hardware
//   init and again after an SMU reset of the VCN instance;
// - the single-core reset of a hung ring (JMI client stall, drain, LMI drop, JPEG_CORE_RST_CTRL, release) followed by that ring's
//   registers again.
//
// The NBIO doorbell range (base + 9 x instance on 4.0.3, 11 x instance on 5.0.x) and the SMU's power of the block are the family unit's.
// Not thread-safe: the family unit drives one instance under the VCN instance's reset lock (a VCN engine reset resets JPEG too, 7.9).
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"

namespace hardware::amd_video {

inline constexpr uint32_t kJpegCoresMaxRings = 10;

struct AmdVideoJpegCoresConfig {
  JpegModel model = JpegModel::None;   // Jpeg403 or Jpeg501 (5.0.1 and 5.0.2)
  bool mgcg = false;                   // AMD_CG_SUPPORT_JPEG_MGCG (4.0.3)
  uint32_t gb_addr_config = 0;
  uint32_t rings = 0;                  // JRBC rings of the instance: 1-8 on 4.0.3, 1-10 on 5.0.x
  struct Ring {
    uint64_t address = 0;              // 64-byte aligned
    uint32_t bytes = 0;                // a non-zero multiple of 64, at most the 20-bit RB_SIZE in dwords
    bool doorbell = false;
    uint32_t doorbell_index = 0;       // fits VCN_JPEG_DB_CTRL.OFFSET (26 bits)
  } ring[kJpegCoresMaxRings];
  // 5.0.x: JPEG instance 0's registers, where JPEG_DEC_GFX10_ADDR_CONFIG is written whatever the instance (null: this is instance 0).
  AmdVideoRegisters* instance0 = nullptr;
};

// delta(k) of 7.9 in dwords; false for a ring the version does not have.
[[nodiscard]] bool jpeg_core_delta(JpegModel model, uint32_t ring, int32_t* delta);

class AmdVideoJpegCores {
 public:
  AmdVideoJpegCores(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  [[nodiscard]] EngineStatus check(const AmdVideoJpegCoresConfig& config) const;
  // The instance, then every ring 0..rings-1. PowerTimeout (4.0.3) when UVDJ never reports on: nothing else written.
  [[nodiscard]] EngineStatus start(const AmdVideoJpegCoresConfig& config);
  // One ring's interrupt bit and registers (also the last step of core_reset()).
  [[nodiscard]] EngineStatus start_ring(const AmdVideoJpegCoresConfig& config, uint32_t ring);
  [[nodiscard]] EngineStatus stop(const AmdVideoJpegCoresConfig& config);
  // VCN_JPEG_DB_CTRL = doorbell << OFFSET | EN for every ring that has a doorbell.
  [[nodiscard]] EngineStatus program_doorbells(const AmdVideoJpegCoresConfig& config);
  // Resets the core of `ring` and programs its registers again. Busy when the JMI client never reports clean within the SOC15 poll: the
  // stall is released again and nothing is reset (the caller escalates to the SMU reset of the VCN instance, Sequences 5.3).
  [[nodiscard]] EngineStatus core_reset(const AmdVideoJpegCoresConfig& config, uint32_t ring);
  // UVD_JRBC_RB_WPTR of `ring` (all-ones when unreachable), read back after start as the driver does.
  [[nodiscard]] uint32_t read_wptr(JpegModel model, uint32_t ring);

 private:
  void clock_gating(const AmdVideoJpegCoresConfig& config, bool gate);

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::amd_video
