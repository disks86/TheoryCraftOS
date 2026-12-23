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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Asic.hpp"

namespace hardware::amd_r300 {

using namespace asic_reg;

bool AmdR300Asic::allocate_scratch(uint32_t* reg) {
  const uint32_t free = ~scratch_used_ & ((1u << kScratchCount) - 1);
  if (free == 0) [[unlikely]] return false;
  const uint32_t index = static_cast<uint32_t>(__builtin_ctz(free));
  scratch_used_ |= 1u << index;
  *reg = kScratchReg0 + 4 * index;
  return true;
}

void AmdR300Asic::free_scratch(uint32_t reg) {
  const uint32_t index = (reg - kScratchReg0) / 4;
  if (reg < kScratchReg0 || index >= kScratchCount || (reg & 3u) != 0) [[unlikely]] return;
  scratch_used_ &= ~(1u << index);
}

void AmdR300Asic::disable_vga_render() {
  if (!access_.chip().avivo()) return;
  (void)access_.update(kVgaRenderControl, kVstatusCntlMask, 0);
}

void AmdR300Asic::clear_surfaces() {
  // 9.7: SURFACE_CNTL = 0 and each surface's info, lower and upper bound 0.
  access_.write(kSurfaceCntl, 0);
  for (uint32_t i = 0; i < kSurfaceCount; ++i) {
    const uint32_t base = i * kSurfaceStride;
    access_.write(kSurface0Info + base, 0);
    access_.write(kSurface0LowerBound + base, 0);
    access_.write(kSurface0UpperBound + base, 0);
  }
}

void AmdR300Asic::cp_sanity() {
  static constexpr uint32_t kRegs[] = {kCpCsqCntl, kCpRbCntl, kScratchUmsk};
  for (uint32_t reg : kRegs) {
    if (access_.read(reg) != 0) access_.write(reg, 0);
  }
}

void AmdR300Asic::cold_start() {
  reset_scratch();
  disable_vga_render();
  clear_surfaces();
  cp_sanity();
}

void AmdR300Asic::common_register_clear() {
  if (!access_.chip().needs_common_register_clear()) return;
  static constexpr uint32_t kRegs[] = {kOv0ScaleCntl, kSubpicCntl, kViphControl, kI2cCntl1, kDviI2cCntl1, kCap0TrigCntl, kCap1TrigCntl};
  for (uint32_t reg : kRegs) access_.write(reg, 0);
  (void)access_.pll_update(kPllPwrmgtCntl, kPmModeSel, 0);
}

void AmdR300Asic::clock_start() {
  const AmdR300Chip& chip = access_.chip();
  if (chip.uses_dyn_cntl_clock_force()) {
    static constexpr uint32_t kRegs[] = {kPllCpDynCntl, kPllE2DynCntl, kPllIdctDynCntl};
    for (uint32_t reg : kRegs) (void)access_.pll_update(reg, kDynForceOn, kDynForceOn);
    return;
  }
  const uint32_t bits = chip.sclk_force_bits();
  (void)access_.pll_update(kPllSclkCntl, bits, bits);
}

GpuInitResult AmdR300Asic::gpu_init() {
  switch (access_.chip().gpu_init_variant()) {
    case GpuInitVariant::R300: {
      GpuInitResult result = gpu_init_r300();
      // 7.2 step 4, RS400/RS480: the R300 variant, then MC idle (bit 2) once more.
      if (access_.chip().group() == Group::Rs400) count(access_.wait_mc_idle(), result);
      return result;
    }
    case GpuInitVariant::R420Pipes: return gpu_init_r420_pipes();
    case GpuInitVariant::Rv515: return gpu_init_rv515();
    case GpuInitVariant::R520: return gpu_init_r520();
    case GpuInitVariant::IgpR420: return gpu_init_igp();
  }
  return gpu_init_r300();
}

GpuInitResult AmdR300Asic::gpu_init_r300() {
  GpuInitResult result;
  result.pipes = access_.chip().pipes_from_device_id();
  result.z_pipes = 1;
  result.tile_config = tile_config(result.pipes);
  access_.write(kGbTileConfig, result.tile_config);
  count(access_.wait_gui_idle(), result);
  access_.set_bits(kDstPipeConfig, kPipeAutoConfig);
  access_.write(kRb2dDstcacheMode, kDcAutoflushEnable | kDcDcDisableIgnorePe);
  count(access_.wait_gui_idle(), result);
  count(access_.wait_mc_idle(), result);
  return result;
}

GpuInitResult AmdR300Asic::gpu_init_r420_pipes() {
  GpuInitResult result;
  access_.write(kGaEnhance, 0xFu);   // DEADLOCK_CNTL | FASTSYNC_CNTL | bits 2 and 3
  count(access_.wait_gui_idle(), result);
  result.pipes = access_.chip().pipes_from_pipe_select(access_.read(kGbPipeSelect));
  access_.write(kSuRegDest, (1u << result.pipes) - 1);
  result.tile_config = tile_config(result.pipes);
  access_.write(kGbTileConfig, result.tile_config);
  count(access_.wait_gui_idle(), result);
  access_.set_bits(kDstPipeConfig, kPipeAutoConfig);
  access_.set_bits(kRb2dDstcacheMode, kDcAutoflushEnable | kDcDcDisableIgnorePe);
  count(access_.wait_gui_idle(), result);
  result.z_pipes = access_.chip().is(Family::RV530) ? access_.chip().z_pipes_from_pipe_select2(access_.read(kRv530GbPipeSelect2)) : 1u;
  return result;
}

void AmdR300Asic::write_pipe_pll() {
  const uint32_t dst = access_.read(kDstPipeConfig);
  const uint32_t select = access_.read(kGbPipeSelect);
  access_.pll_write(kPllR500DynSclkPwmemPipe, (1u << ((dst >> 2) & 3u)) | (((select >> 8) & 0xFu) << 4));
}

GpuInitResult AmdR300Asic::gpu_init_rv515() {
  uint32_t early_timeouts = access_.wait_gui_idle() != Wait::Ok;
  (void)access_.update(kVgaRenderControl, kVstatusCntlMask, 0);
  GpuInitResult result = gpu_init_r420_pipes();
  result.timeouts += early_timeouts;
  write_pipe_pll();
  count(access_.wait_gui_idle(), result);
  count(access_.wait_mc_idle(), result);
  return result;
}

GpuInitResult AmdR300Asic::gpu_init_r520() {
  (void)access_.update(kVgaRenderControl, kVstatusCntlMask, 0);
  if (access_.chip().is(Family::RV530)) access_.write(kGbFifoSize2, 0xFFu);
  GpuInitResult result = gpu_init_r420_pipes();
  write_pipe_pll();
  count(access_.wait_mc_idle(), result);
  return result;
}

GpuInitResult AmdR300Asic::gpu_init_igp() {
  GpuInitResult result = gpu_init_r420_pipes();
  count(access_.wait_mc_idle(), result);
  return result;
}

}  // namespace hardware::amd_r300
