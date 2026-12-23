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

// The register steps of start-up (docs/Hardware/AMD/R300.md 7.1 steps 2-4, 7.3, 7.4, 7.5 and the surface clear of 9.7): scratch
// registers, VGA render disable, CP sanity, the common register clear of legacy display parts, the clock force-on and every GPU init
// variant. The BIOS, memory, GART and CP steps that come between them in 7.2 live in their own files; AmdR300Asic only touches the
// registers named here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"

namespace hardware::amd_r300 {

// The registers of these steps (R300.md 5, 7).
namespace asic_reg {
inline constexpr uint32_t kOv0ScaleCntl = 0x0420, kSubpicCntl = 0x0540, kViphControl = 0x0C40, kI2cCntl1 = 0x0094, kDviI2cCntl1 = 0x02E4;
inline constexpr uint32_t kCap0TrigCntl = 0x0950, kCap1TrigCntl = 0x09C0;
inline constexpr uint32_t kVgaRenderControl = 0x0300, kVstatusCntlMask = 3u << 16;
inline constexpr uint32_t kSurfaceCntl = 0x0B00, kSurface0LowerBound = 0x0B04, kSurface0UpperBound = 0x0B08, kSurface0Info = 0x0B0C;
inline constexpr uint32_t kSurfaceStride = 16, kSurfaceCount = 8;
inline constexpr uint32_t kCpRbCntl = 0x0704, kCpCsqCntl = 0x0740, kScratchUmsk = 0x0770;
inline constexpr uint32_t kScratchReg0 = 0x15E0, kScratchCount = 7;
inline constexpr uint32_t kDstPipeConfig = 0x170C, kPipeAutoConfig = 1u << 31;
inline constexpr uint32_t kRb2dDstcacheMode = 0x3428, kDcAutoflushEnable = 1u << 8, kDcDcDisableIgnorePe = 1u << 17;
inline constexpr uint32_t kGbTileConfig = 0x4018, kGbTileEnable = 1u << 0, kGbTileSize16 = 1u << 4;
inline constexpr uint32_t kGbPipeSelect = 0x402C, kRv530GbPipeSelect2 = 0x4124, kGbFifoSize2 = 0x4128;
inline constexpr uint32_t kGaEnhance = 0x4274, kSuRegDest = 0x42C8;
// PLL space.
inline constexpr uint32_t kPllSclkCntl = 0x0D, kPllR500DynSclkPwmemPipe = 0x0D, kPllCpDynCntl = 0x0F, kPllE2DynCntl = 0x11;
inline constexpr uint32_t kPllIdctDynCntl = 0x13, kPllPwrmgtCntl = 0x15, kPmModeSel = 1u << 13, kDynForceOn = 1u << 0;
}  // namespace asic_reg

// What GPU init found.
struct GpuInitResult {
  uint32_t pipes = 1;
  uint32_t z_pipes = 1;
  uint32_t tile_config = 0;   // the GB_TILE_CONFIG value written (the ring start of 7.6 writes it again)
  uint32_t timeouts = 0;      // waits that expired (the sources report them and go on; the caller decides)
};

class AmdR300Asic {
 public:
  explicit AmdR300Asic(AmdR300Access& access) : access_(access) {}

  // 7.1 step 2: all seven scratch registers free. Returns the register offset of a free one, false when all are taken.
  void reset_scratch() { scratch_used_ = 0; }
  [[nodiscard]] bool allocate_scratch(uint32_t* reg);
  void free_scratch(uint32_t reg);
  uint32_t scratch_in_use() const { return scratch_used_; }

  // 7.1 step 3: VGA rendering off on AVIVO parts, the surface registers cleared on every part.
  void disable_vga_render();
  void clear_surfaces();
  // 7.1 step 4: CP_CSQ_CNTL, CP_RB_CNTL and SCRATCH_UMSK written 0 where non-zero.
  void cp_sanity();
  // 7.1 steps 2 to 4 in order (RS600/RS690/RS740 clear VSTATUS_CNTL first, 7.5).
  void cold_start();

  // 7.3, legacy display parts only (no-op otherwise).
  void common_register_clear();
  // 7.4.
  void clock_start();
  // 7.5, the chip's variant.
  [[nodiscard]] GpuInitResult gpu_init();
  // The variants on their own (tests, and the R500 forms use the pipes variant).
  GpuInitResult gpu_init_r300();
  GpuInitResult gpu_init_r420_pipes();
  GpuInitResult gpu_init_rv515();
  GpuInitResult gpu_init_r520();
  GpuInitResult gpu_init_igp();
  // The GB_TILE_CONFIG value for a pipe count (7.5 step 2).
  static uint32_t tile_config(uint32_t pipes) { return asic_reg::kGbTileEnable | asic_reg::kGbTileSize16 | (AmdR300Chip::tile_pipe_code(pipes) << 1); }

 private:
  void count(Wait wait, GpuInitResult& result) { result.timeouts += wait != Wait::Ok; }
  void write_pipe_pll();

  AmdR300Access& access_;
  uint32_t scratch_used_ = 0;
};

}  // namespace hardware::amd_r300
