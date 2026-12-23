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

// Bring-up of the VCE engines of SI, CIK and VI (docs/Hardware/AMD/VideoCodecs.md sections 6, 7.5, 8.2; VideoCodecs.Legacy.md 1.5, 1.6):
// mc_resume, the VCE 1.0 signature validation, start and stop of VCE 1.0, 2.0 and 3.x, the VCE 3 pipes selected through GRBM_GFX_INDEX.
//
// The firmware is in the buffer before start: VCE 1.0 through write_vce1_buffer() (nonce, length, firmware, sigval), VCE 2.0/3.x the image
// at offset 0. VCE 3 on Stoney, Polaris and VegaM programs three 40-bit BARs whose VCE 3.0 offsets the document does not give (only the
// single VCE_LMI_VCPU_CACHE_40BIT_BAR of the earlier parts): start() answers Unsupported there (status file, open gaps). VCE 4 is SOC15
// and needs the VCE 4 window layout (checklist M2b).
//
// Not thread-safe: one AmdVideoVce per engine, driven by one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoEngine.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoMemory.hpp"

namespace hardware::amd_video {

// Stoney and the later VCE 3 parts (Polaris 10/11/12, VegaM): three BARs and the VCE_VCPU_CNTL bit 21 handling.
constexpr bool vce_three_bars(Chip chip) {
  return chip == Chip::Stoney || chip == Chip::Polaris10 || chip == Chip::Polaris11 || chip == Chip::Polaris12 || chip == Chip::VegaM;
}

struct AmdVideoVceConfig {
  VceModel model = VceModel::None;   // Vce10, Vce20 or Vce30
  Chip chip = Chip::Count;            // the chip (VCE 1.0 signature entry, VCE 3 BAR form)
  uint64_t buffer = 0;               // MC address of the VCPU buffer
  VceLayout layout;                  // vce_layout(model, pipes, buffer): VCE 3 needs 2 pipes when pipe 1 runs
  uint32_t harvest = 0;              // VCE 3: vce_harvest() (kVceHarvestPipe0 / kVceHarvestPipe1)
  uint32_t rings = 2;                // vce_features().rings: 2, or 3 on VCE 3 with firmware >= 52.8.3
  struct Ring {
    uint64_t address = 0;            // 64-byte aligned
    uint32_t bytes = 0;              // a multiple of 64 bytes
    uint32_t wptr = 0;               // dwords; RPTR and WPTR start there
  } ring[3];
  uint32_t keyselect = 0;            // VCE 1.0: the signature entry's key select
};

class AmdVideoVce {
 public:
  AmdVideoVce(AmdVideoRegisters& regs, AmdVideoPlatform& platform, driver::ITimeSource& time) : regs_(regs), platform_(platform), time_(time) {}

  [[nodiscard]] EngineStatus check(const AmdVideoVceConfig& config) const;
  // 7.5 start: VCE 1.0 (with the signature validation unless VCE_LMI_FW_START_KEYSEL is already non-zero), VCE 2.0, VCE 3.x per pipe that
  // is not harvested. A pipe whose firmware never reports loaded is stopped again and the start fails with BootTimeout.
  [[nodiscard]] EngineStatus start(const AmdVideoVceConfig& config);
  // 7.5 stop. VCE 1.0/2.0 leave the engine running and answer Busy when the memory interface or the block does not go idle in time.
  [[nodiscard]] EngineStatus stop(const AmdVideoVceConfig& config);

 private:
  void program_rings(const AmdVideoVceConfig& c);
  void clock_gating_and_lmi(const AmdVideoVceConfig& c, uint32_t clock_gating_b);
  void program_windows(const AmdVideoVceConfig& c, uint32_t pipe);
  [[nodiscard]] EngineStatus validate_signature(uint32_t keyselect);
  [[nodiscard]] bool firmware_loaded();
  [[nodiscard]] EngineStatus start_10(const AmdVideoVceConfig& c);
  [[nodiscard]] EngineStatus start_20(const AmdVideoVceConfig& c);
  [[nodiscard]] EngineStatus start_30(const AmdVideoVceConfig& c);
  [[nodiscard]] EngineStatus stop_10_20(VceModel model);
  void stop_30_pipe(Chip chip);
  [[nodiscard]] EngineStatus finish();

  AmdVideoRegisters& regs_;
  AmdVideoPlatform& platform_;
  driver::ITimeSource& time_;
};

inline constexpr uint32_t kVceLmiCtrl = 0x00398000u;
inline constexpr uint32_t kVceUencGatingValue = 0x1FF000u, kVceUencGatingMask = 0xFF9FF000u;   // WREG32_P(value, ~mask): the mask's bits change
inline constexpr uint32_t kVceStatusJobBusy = 1, kVceStatusFwLoaded = 2;
inline constexpr uint32_t kVceSoftEcpu = 1, kVceSoftFme = 4;

}  // namespace hardware::amd_video
