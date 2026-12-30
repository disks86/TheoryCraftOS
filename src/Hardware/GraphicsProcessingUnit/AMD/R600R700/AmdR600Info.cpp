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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Info.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"

namespace hardware::amd_r600 {

amd_radeon::AmdRadeonInfoFacts info_facts(const AmdR600Chip& chip, const AmdR600EngineConfig& engine, const AmdR600BiosClocks& clocks) {
  const AmdR600Capacity capacity = chip.capacity();
  amd_radeon::AmdRadeonInfoFacts facts;
  facts.tile_config = engine.tiling_config;          // 17: the GB_TILING_CONFIG word, unchanged
  facts.max_backends = capacity.backends;            // 3.4
  facts.max_tile_pipes = capacity.tile_pipes;        // 3.4
  facts.backend_map = engine.backend_map;            // 7.5 / 7.6
  facts.max_pipes = capacity.quad_pipes;             // 3.4: the quad pipes (pipes per SIMD)
  facts.active_cus = engine.active_simds != 0 ? engine.active_simds : capacity.simds;
  facts.reference_clock_10khz = clocks.crystal_10khz;
  facts.max_sclk_10khz = clocks.max_sclk_10khz != 0 ? clocks.max_sclk_10khz : clocks.default_sclk_10khz;
  return facts;
}

bool AmdR600InfoState::accel_working() { return live() && asic_.accelerated(); }

uint64_t AmdR600InfoState::gpu_clock_counter() {
  if (!live()) [[unlikely]] return 0;   // the RLC counter does not run while the chip is suspended or torn down
  return gpu_clock_.read();
}

bool AmdR600InfoState::temperature(int32_t* millicelsius) {
  if (!live()) [[unlikely]] return false;
  return read_temperature(mmio_, millicelsius);
}

uint32_t AmdR600InfoState::current_sclk_10khz() {
  uint32_t sclk = 0, mclk = 0;
  if (clocks_ && live() && clocks_->current_clocks(&sclk, &mclk)) return sclk;
  return bios_.default_sclk_10khz;
}

uint32_t AmdR600InfoState::current_mclk_10khz() {
  uint32_t sclk = 0, mclk = 0;
  // RS780/RS880 report memory 0 (the IGP's memory clock is the system's): the answer is then 0 too, as the readout says.
  if (clocks_ && live() && clocks_->current_clocks(&sclk, &mclk)) return mclk;
  return mmio_.chip().igp() ? 0u : bios_.default_mclk_10khz;
}

bool AmdR600InfoState::ring_ready(amd_radeon::RingIndex ring) {
  if (!live()) return false;
  switch (ring) {
    case amd_radeon::RingIndex::Gfx: return asic_.accelerated() && asic_.gfx_ring().started();
    case amd_radeon::RingIndex::Dma0: return asic_.accelerated() && asic_.uses_dma_ring() && asic_.dma_ring().started();
    case amd_radeon::RingIndex::Uvd: return asic_.uvd_running();
    default: return false;   // no second DMA engine, compute rings or VCE on these chips (13.3)
  }
}

bool AmdR600InfoState::crtc_from_object(uint32_t object_id, uint32_t* index) {
  IAmdR600CrtcObjects* crtcs = __atomic_load_n(&crtcs_, __ATOMIC_ACQUIRE);
  if (!crtcs) [[unlikely]] return false;
  return crtcs->crtc_from_object(object_id, index);
}

uint32_t AmdR600InfoState::read_register(uint32_t offset) {
  if (!amd_radeon::read_reg_allowed(mmio_.chip().radeon(), offset)) [[unlikely]] return 0;
  return mmio_.read(offset);
}

}  // namespace hardware::amd_r600
