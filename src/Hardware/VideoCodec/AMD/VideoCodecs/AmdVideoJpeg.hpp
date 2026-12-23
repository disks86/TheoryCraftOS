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

// Start and stop of the single-ring JPEG decode blocks (docs/Hardware/AMD/VideoCodecs.md section 7.9, VideoCodecs.Sequences.md sections
// 4.1 and 6): JPEG 2.0, 2.5/2.6, 3.0, 4.0 (static), JPEG 4.0.5, 5.0.0 and 5.3 (static, and DPG with the records through the LMA window or
// the PSP-loaded SRAM image), and the ring registers of JPEG 1.0 (Raven), whose block is powered and gated with VCN 1.0. The UVDJ tile of
// the PGFSM or the ONO1 island of the IPX DLDO, the anti-hang bit, clock gating, the address configuration, the JMI channel, the ring
// interrupt, the doorbell and the JRBC ring. One AmdVideoJpeg drives one JPEG instance: for JPEG 2.5/2.6 and 4.0.5 the family unit builds
// one per non-harvested VCN instance over that instance's register bases. The multi-ring blocks of JPEG 4.0.3 and 5.0.1/5.0.2 are
// AmdVideoJpegCores (AmdVideoJpegCores.hpp); the JPEG 1.0 ring packets and its patch area are in AmdVideoJpeg10Ring.hpp.
//
// The SMU's enable_jpeg / disable (JPEG 2.0, 3.0, 4.0, 4.0.5, 5.0.0, 5.3) is the family unit's, sent before start() and after stop(), as
// is the NBIO doorbell range of JPEG 4.0.5 (base + 8 x instance). Ring reset on these versions is stop() then start() of the whole block
// (7.9, 15.5).
//
// Not thread-safe: one AmdVideoJpeg per instance, driven under the family unit's per-instance lock.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoCatalog.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"

namespace hardware::amd_video {

struct AmdVideoJpegConfig {
  // Jpeg10 (ring registers only), Jpeg20, Jpeg25 (2.5 and 2.6), Jpeg30 (3.0 and 3.1), Jpeg40 (4.0, 4.0.2, 4.0.4), Jpeg405 (4.0.5, 4.0.6),
  // Jpeg50 (5.0.0), Jpeg53 (5.3)
  JpegModel model = JpegModel::None;
  bool power_gating = true;            // AMD_PG_SUPPORT_JPEG: the UVDJ tile (2.0, 3.0, 4.0) or the ONO1 island (4.0.5, 5.0.0, 5.3)
  bool mgcg = false;                   // AMD_CG_SUPPORT_JPEG_MGCG
  uint32_t gb_addr_config = 0;         // GB_ADDR_CONFIG
  uint64_t ring = 0;                   // the decode ring: 64-byte aligned
  uint32_t ring_bytes = 0;             // a non-zero multiple of 64 bytes, at most UVD_JRBC_RB_SIZE's 20-bit dword count
  // VCN_JPEG_DB_CTRL = doorbell << OFFSET | EN (4.0.5, 5.0.0, 5.3; written only when `doorbell` is set).
  bool doorbell = false;
  uint32_t doorbell_index = 0;         // fits OFFSET's 26 bits
  // Dynamic power gating (AMD_PG_SUPPORT_JPEG_DPG, 4.0.5, 5.0.0 and 5.3 only). With `sram` the records go into that buffer and `psp`
  // loads them from `sram_address`; without, they go through the LMA window at once.
  bool dpg = false;
  DpgSramRecorder* sram = nullptr;
  AmdVideoPsp* psp = nullptr;
  uint64_t sram_address = 0;
  uint32_t instance = 0;               // the JPEG instance the PSP load names
  // JPEG 5.3 with PSP-loaded firmware: the static start asks `psp` for the MMHUB security level first (Sequences 6.6).
  bool psp_firmware = false;
};

// The number of DPG records the JPEG 4.0.5 / 5.0.0 / 5.3 start writes (CGC_CTRL, CGC_GATE, DEC_GFX10_ADDR_CONFIG, SYS_INT_EN, UVD_NO_OP).
inline constexpr uint32_t kJpegDpgRecords = 5;

// JPEG 1.0: where the 64-dword patch area starts, in ring dwords: wptr + max_dw x hw_submission (Sequences 7). The ring is allocated
// with 256 bytes beyond its size for it.
constexpr uint64_t jpeg10_patch_position(uint32_t wptr, uint32_t max_dw, uint32_t hw_submission) {
  return uint64_t{wptr} + uint64_t{max_dw} * hw_submission;
}

class AmdVideoJpeg {
 public:
  AmdVideoJpeg(AmdVideoRegisters& regs, driver::ITimeSource& time) : regs_(regs), time_(time) {}

  [[nodiscard]] EngineStatus check(const AmdVideoJpegConfig& config) const;
  // Static start: the tile or island on (with power gating; 5.0.0 and 5.3 always power ONO1 on; PowerTimeout when it never reports on,
  // nothing else written), anti-hang off (3.0, 4.0, 4.0.5: and static PG mode), (5.3: the MMHUB security level, LoadFailed when refused),
  // clock gating off, address configuration, JMI out of reset, the ring interrupt, the doorbell, ring.
  // DPG start (config.dpg): anti-hang on, ONO1 off (with power gating), JPEG_PG_MODE, the five records, the PSP load (LoadFailed: PG mode
  // cleared again, nothing else written), the doorbell, ring.
  // JPEG 1.0: the ring registers alone (the VCN 1.0 start powers and ungates the block); RB_SIZE does not exist there.
  [[nodiscard]] EngineStatus start(const AmdVideoJpegConfig& config);
  // Static: JMI reset, clock gating on, anti-hang on, then (with power gating) the tile or island off and its status polled.
  // DPG: JPEG_PG_MODE cleared. JPEG 1.0: nothing (the VCN 1.0 stop gates the block); Ok.
  [[nodiscard]] EngineStatus stop(const AmdVideoJpegConfig& config);
  // Clock gating of the version: gate = false is the start's "clock gating off", true the stop's "on".
  [[nodiscard]] EngineStatus set_clock_gating(JpegModel model, bool mgcg, bool gate);
  // The hardware write pointer of the ring (UVD_JRBC_RB_WPTR), read after start as the driver does. All-ones when unreadable.
  [[nodiscard]] uint32_t read_wptr(JpegModel model);

 private:
  void clock_gating(JpegModel model, bool mgcg, bool gate);
  [[nodiscard]] EngineStatus start_dpg(const AmdVideoJpegConfig& config);
  void dpg_record(const AmdVideoJpegConfig& config, uint32_t offset, uint32_t value, bool sram_sel);

  AmdVideoRegisters& regs_;
  driver::ITimeSource& time_;
};

}  // namespace hardware::amd_video
