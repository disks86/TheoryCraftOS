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

// GPU frequency changes through the GMU (docs/Hardware/Qualcomm/AdrenoGmu.md section 15.3):
//
// - HFI v2: GX_BW_PERF_VOTE with the performance index and the bandwidth word (index, plus the 25 % AB vote on the A750 family);
// - legacy (A630 family): DCVS_ACK_OPTION / DCVS_PERF_SETTING / DCVS_BW_SETTING, the DCVS OOB handshake and DCVS_RETURN;
// - the host's own interconnect vote where the GMU does not scale bandwidth (always on legacy chips).
//
// GMU-wrapper and RGMU chips set operating points directly (section 15.12): AdrenoGmuResume's wrapper path does that, not this class.
// Not locked: the GMU instance serializes frequency changes with its power steps (the HFI channel and OOB are single-user).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuHfiChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace hardware::adreno_gmu {

// Legacy DCVS_PERF_SETTING = 3 << 28 | index; DCVS_BW_SETTING = 0xff lets the firmware pick the bandwidth.
inline constexpr uint32_t kLegacyPerfSettingBase = 3u << 28;
inline constexpr uint32_t kLegacyBandwidthAuto = 0xff;

enum class DcvsStatus : uint8_t {
  Ok,
  Unchanged,      // the frequency is the current one (step 1)
  Deferred,       // the GPU is suspended: the index is remembered and applied at the next resume (step 4)
  NotReady,       // bind() was not called, the tables are empty, or the chip has no GMU firmware
  HfiFailed,      // GX_BW_PERF_VOTE was not acknowledged
  OobFailed,      // legacy: the DCVS OOB handshake failed
  Refused,        // legacy: DCVS_RETURN was non-zero
  BandwidthFailed,  // the host interconnect vote failed (the GMU part had succeeded)
};
const char* dcvs_status_name(DcvsStatus status);

class AdrenoGmuDcvs {
 public:
  // The tables are built at probe (section 7.1) and outlive this object. `resources`/`gpu`/`path` give the host's interconnect vote ("interconnects"
  // name of the GPU node); `resources` may be null on a platform where the host cannot vote (then the GMU must scale bandwidth itself, or the
  // vote is reported as BandwidthFailed).
  struct Setup {
    const ChipInfo* chip = nullptr;
    PowerControl power = PowerControl::Gmu;
    const FrequencyTable* gpu = nullptr;
    const BandwidthLevels* bandwidth = nullptr;
    AdrenoGmuRegisterMap* map = nullptr;
    AdrenoGmuHfiChannel* hfi = nullptr;   // HFI v2
    AdrenoGmuOob* oob = nullptr;          // legacy
    driver::IResourceControl* resources = nullptr;
    const driver::PlatformDevice* gpu_device = nullptr;
    StringView path;
  };
  void bind(const Setup& setup);

  // Section 15.3 for the operating point at `hz` (the last level when no entry matches). `suspended`: remember only.
  [[nodiscard]] DcvsStatus set_frequency(uint64_t hz, bool suspended);
  // Section 7.2 step 11: forget the last frequency and send the remembered index again, so the GMU gets it after every boot.
  [[nodiscard]] DcvsStatus restore_after_resume();

  uint32_t perf_index() const { return perf_index_; }
  uint32_t bandwidth_word() const { return bandwidth_word_; }
  uint64_t current_hz() const { return current_hz_; }
  bool gmu_scales_bandwidth() const { return gmu_scales_bandwidth_; }

 private:
  [[nodiscard]] DcvsStatus apply();
  [[nodiscard]] DcvsStatus host_bandwidth(uint32_t kbps);
  Setup setup_{};
  bool gmu_scales_bandwidth_ = false;
  uint32_t perf_index_ = 0, bandwidth_word_ = 0;
  uint64_t current_hz_ = 0;
  bool known_ = false;   // current_hz_ is what the GMU last got (false after resume)
};

}  // namespace hardware::adreno_gmu
