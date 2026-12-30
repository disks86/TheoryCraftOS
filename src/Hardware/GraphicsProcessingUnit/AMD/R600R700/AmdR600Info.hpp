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

// The information queries of an R600/R700 (docs/Hardware/AMD/R600R700.md section 17 and 6.6; RadeonKmsCore.md section 17): the facts
// RadeonKmsCore's AmdRadeonInfo answers from (the tiling word written to GB_TILING_CONFIG at bring-up, unchanged; the backend count,
// tile pipes and quad pipes of 3.4; the backend map of 7.5/7.6; the active SIMDs; the crystal and the maximum engine clock of the
// video BIOS) and the live state over the sequence driver (acceleration, ring readiness, the GPU clock counter of 8.3, the temperature
// of 15.6, the clocks DPM runs, the memory in use, the reset counter, the 6.6 register reads, the CRTC of a KMS object id).
//
// Threads: the queries may come from several threads at once while the sequence driver runs, not during its init(), suspend(),
// resume(), recover() or fini() (the driver instance holds its queries off around those, as it does every other client call). The
// counters are atomics or taken under the sequence driver's own locks; the GPU clock read has its own lock; the register reads are
// single MMIO reads.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Asic.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600PmBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"

namespace hardware::amd_r600 {

// What the video BIOS gives (AtomBios firmware-info table): the reference clock (the crystal) and the default engine and memory
// clocks, all in 10 kHz units, and the DPM maximum engine clock on AC (0: none, the default engine clock is the maximum then).
struct AmdR600BiosClocks {
  uint32_t crystal_10khz = 0;
  uint32_t default_sclk_10khz = 0;
  uint32_t default_mclk_10khz = 0;
  uint32_t max_sclk_10khz = 0;
};

// Section 17: the facts of a running chip. `engine` is what program_engine_defaults() returned at bring-up.
amd_radeon::AmdRadeonInfoFacts info_facts(const AmdR600Chip& chip, const AmdR600EngineConfig& engine, const AmdR600BiosClocks& clocks);

// The KMS CRTC objects (section 17 CRTC_FROM_ID), answered by the mode-setting layer that created them.
class IAmdR600CrtcObjects {
 public:
  // The hardware CRTC index of KMS object `object_id`; false when no CRTC has that id.
  [[nodiscard]] virtual bool crtc_from_object(uint32_t object_id, uint32_t* index) = 0;

 protected:
  IAmdR600CrtcObjects() = default;
  ~IAmdR600CrtcObjects() = default;
};

class AmdR600InfoState final : public amd_radeon::IAmdRadeonInfoState {
 public:
  // `clocks`: DPM's current clocks (AmdR600PowerManager), or null; without DPM (or while it does not run) the answer is the
  // firmware's default clocks, which the chip then runs. `crtcs`: null until mode setting exists (no CRTC object id is known).
  AmdR600InfoState(AmdR600Asic& asic, AmdR600Mmio& mmio, const AmdR600BiosClocks& bios, IAmdR600ClockReadout* clocks,
                   IAmdR600CrtcObjects* crtcs)
      : asic_(asic), mmio_(mmio), gpu_clock_(mmio), bios_(bios), clocks_(clocks), crtcs_(crtcs) {}
  AmdR600InfoState(const AmdR600InfoState&) = delete;
  AmdR600InfoState& operator=(const AmdR600InfoState&) = delete;

  void set_crtc_objects(IAmdR600CrtcObjects* crtcs) { __atomic_store_n(&crtcs_, crtcs, __ATOMIC_RELEASE); }
  // A buffer move finished (the graphics device's evictions and migrations), for NUM_BYTES_MOVED.
  void note_bytes_moved(uint64_t bytes) { __atomic_fetch_add(&bytes_moved_, bytes, __ATOMIC_RELAXED); }

  // --- amd_radeon::IAmdRadeonInfoState
  bool accel_working() override;
  uint64_t gpu_clock_counter() override;
  uint64_t bytes_moved() override { return __atomic_load_n(&bytes_moved_, __ATOMIC_RELAXED); }
  uint64_t vram_usage() override { return asic_.vram_usage(); }
  uint64_t gtt_usage() override { return asic_.gtt_usage(); }
  bool temperature(int32_t* millicelsius) override;
  uint32_t current_sclk_10khz() override;
  uint32_t current_mclk_10khz() override;
  uint32_t reset_counter() override { return asic_.reset_count(); }
  bool ring_ready(amd_radeon::RingIndex ring) override;
  bool crtc_from_object(uint32_t object_id, uint32_t* index) override;
  // 6.6: only GRBM_STATUS, GRBM_STATUS2, SRBM_STATUS, DMA_STATUS_REG and UVD_STATUS (AmdRadeonInfo checks first; any other offset reads
  // as 0 here, never touching the chip).
  uint32_t read_register(uint32_t offset) override;

 private:
  [[nodiscard]] bool live() const { return asic_.running() && !asic_.suspended(); }

  AmdR600Asic& asic_;
  AmdR600Mmio& mmio_;
  AmdR600GpuClock gpu_clock_;
  AmdR600BiosClocks bios_;
  IAmdR600ClockReadout* clocks_;
  IAmdR600CrtcObjects* crtcs_;   // atomic
  uint64_t bytes_moved_ = 0;     // atomic
};

}  // namespace hardware::amd_r600
