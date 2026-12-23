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

// The swsmu controls of docs/Hardware/AMD/FirmwarePspSmu.md sections 7.3 (step 9), 15.1 to 15.3.2 and 15.6, over one SwsmuMailbox:
//   - the driver-side power-play feature mask and the clock- and power-gating support flags (15.1);
//   - the PMFW feature mask: read, enable, disable, all, all but one, the allowed mask (15.2, 7.3 step 8);
//   - DPM controls: level count, level frequency, minimum / maximum (AC and DC), soft and hard limits with the SMU 13 rounding, the power limit
//     in the SMU 11 and SMU 13/14 encodings, the power source, XGMI power state and the boot-frequency fallback (15.3);
//   - workload profiles with the per-back-end rules (15.3.1);
//   - the APU clock-limit messages (15.3.2) and the APU overdrive commits (15.3.1, "Overdrive, APUs");
//   - GFXOFF allow / disallow (15.6);
//   - the PCIe parameter override of the bring-up (7.3 step 9).
// Every function returns the SmuStatus of the first message that did not succeed, and NotSupported for an item this back end does not have.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSwsmuMaps.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.1

// The driver-side power-play feature mask (module parameter `ppfeaturemask`): a policy, never sent to the firmware.
namespace ppfeature {
inline constexpr uint32_t kSclkDpm = 0x1, kMclkDpm = 0x2, kPcieDpm = 0x4, kSclkDeepSleep = 0x8, kPowerContainment = 0x10, kUvdHandshake = 0x20,
                          kSmcVoltageControl = 0x40, kVbiTime = 0x80, kUlv = 0x100, kGfxClockGatingBySmu = 0x200, kClockStretch = 0x400,
                          kOverdriveFuzzyFan = 0x800, kSocclkDpm = 0x1000, kDcefclkDpm = 0x2000, kOverdrive = 0x4000, kGfxoff = 0x8000,
                          kAcg = 0x10000, kStutterMode = 0x20000, kAvfs = 0x40000, kGfxDcs = 0x80000;
inline constexpr uint32_t kAll = 0xFFFFF;   // every bit the document defines
}  // namespace ppfeature

struct PpFeatureMask {
  uint32_t bits = ppfeature::kAll;
  constexpr bool has(uint32_t feature) const { return (bits & feature) == feature; }
};

// Clock-gating support flags (bit numbers of a 64-bit per-chip mask).
enum class ClockGating : uint8_t {
  GfxMgcg, GfxMgls, GfxCgcg, GfxCgls, GfxCgts, GfxCgtsLs, GfxCpLs, GfxRlcLs, McLs, McMgcg, SdmaLs, SdmaMgcg, BifLs, UvdMgcg, VceMgcg, HdpLs,
  HdpMgcg, RomMgcg, DrmLs, BifMgcg, Gfx3dCgcg, Gfx3dCgls, DrmMgcg, DfMgcg, VcnMgcg, HdpDs, HdpSd, IhCg, AthubLs, AthubMgcg, JpegMgcg, GfxFgcg,
  RepeaterFgcg, GfxPerfClk, Count,
};
// Power-gating support flags (bit numbers of a 32-bit per-chip mask).
enum class PowerGating : uint8_t {
  GfxPg, GfxSmg, GfxDmg, Uvd, Vce, Cp, Gds, RlcSmuHs, Sdma, Acp, Samu, GfxQuickMg, GfxPipeline, Mmhub, Vcn, VcnDpg, Athub, Jpeg, IhSramPg,
  JpegDpg, Count,
};
static_assert(static_cast<uint32_t>(ClockGating::GfxPerfClk) == 33 && static_cast<uint32_t>(PowerGating::JpegDpg) == 19);
constexpr uint64_t clock_gating_flag(ClockGating g) { return uint64_t{1} << static_cast<uint32_t>(g); }
constexpr uint32_t power_gating_flag(PowerGating g) { return uint32_t{1} << static_cast<uint32_t>(g); }

// ------------------------------------------------------------------------------------------------------------------------------------------ 15.3.2

// The clocks an APU back end limits with its own messages.
enum class ApuClock : uint8_t { Gfxclk, Fclk, Mclk, Uclk, Socclk, Vclk, Dclk, Ispiclk, Ispxclk };

// One generic-profile bit per swsmu::Workload, for set_workloads().
constexpr uint32_t workload_bit(swsmu::Workload w) { return uint32_t{1} << static_cast<uint32_t>(w); }

// 7.3 step 9: a link DPM level. `generation` is the index 0 = Gen1 .. 4 = Gen5, `width` the index 1 = x1, 2 = x2, 3 = x4, 4 = x8, 5 = x12,
// 6 = x16, 7 = x32.
struct PcieLevel {
  uint8_t generation = 0;
  uint8_t width = 0;
};
inline constexpr uint8_t kPcieMaxGeneration = 4, kPcieMaxWidth = 7;

// The APU overdrive commit of the 13.0.6 class and 15.0.8 (graphics minimum and maximum, plus the maximum UCLK and FCLK, 0 = unchanged).
struct ApuOverdrive {
  uint32_t gfx_min_mhz = 0, gfx_max_mhz = 0;
  uint32_t uclk_max_mhz = 0, fclk_max_mhz = 0;
};

class AmdFwSmuControl {
 public:
  // `mp1` is the MP1 version the back end of `mailbox` serves (smu_traits()). The SMU firmware version (GetSmuVersion) gates some rules:
  // set it with set_smu_version() after reading it.
  AmdFwSmuControl(SwsmuMailbox& mailbox, IpVersion mp1, swsmu::Backend backend);
  AmdFwSmuControl(const AmdFwSmuControl&) = delete;
  AmdFwSmuControl& operator=(const AmdFwSmuControl&) = delete;

  void set_smu_version(uint32_t version) { smu_version_ = version; }
  uint32_t smu_version() const { return smu_version_; }
  // SCPM enabled: the PSP delivered the power-play table; the allowed mask and the all-features messages are not permitted (7.3, 15.2).
  void set_scpm(bool scpm) { scpm_ = scpm; }
  IpVersion mp1() const { return mp1_; }
  swsmu::Backend backend() const { return backend_; }

  // --- 15.2 features
  // The bit of a generic feature on this back end. False: the back end has no such feature.
  [[nodiscard]] bool feature_bit(swsmu::Feature feature, uint8_t* bit) const;
  // GetEnabledSmuFeatures with 0 and 1 where the chip has it, else GetEnabledSmuFeaturesHigh and Low.
  [[nodiscard]] SmuStatus enabled_features(uint64_t* mask);
  [[nodiscard]] SmuStatus feature_enabled(swsmu::Feature feature, bool* enabled);
  // EnableSmuFeaturesLow (31:0) then High (63:32); likewise Disable.
  [[nodiscard]] SmuStatus set_features(uint64_t mask, bool enable);
  [[nodiscard]] SmuStatus set_feature(swsmu::Feature feature, bool enable);
  // 7.3 step 8: SetAllowedFeaturesMaskHigh then Low (not with SCPM).
  [[nodiscard]] SmuStatus set_allowed_features(uint64_t mask);
  uint64_t allowed_features() const { return allowed_; }
  [[nodiscard]] SmuStatus enable_all_features();    // not with SCPM
  [[nodiscard]] SmuStatus disable_all_features();   // not with SCPM
  // Disable mask = all ones without the bit of `keep` (BACO kept for BACO-based resets).
  [[nodiscard]] SmuStatus disable_all_features_but(swsmu::Feature keep);

  // --- 15.3 DPM controls
  // The back end's clock ID. NotSupported: absent, or listed with an unknown number.
  [[nodiscard]] SmuStatus clock_id(swsmu::Clock clock, uint32_t* id) const;
  [[nodiscard]] SmuStatus dpm_level_count(swsmu::Clock clock, uint32_t* count, bool* fine_grained);
  [[nodiscard]] SmuStatus dpm_frequency(swsmu::Clock clock, uint32_t level, uint32_t* mhz);   // level < 0xFF
  [[nodiscard]] SmuStatus dpm_max(swsmu::Clock clock, bool on_dc, uint32_t* mhz);   // GetDcModeMaxDpmFreq on DC
  [[nodiscard]] SmuStatus dpm_min(swsmu::Clock clock, uint32_t* mhz);
  // The clock's range, or when its DPM feature is off the VBIOS boot frequency (10 kHz units) / 100 for both ends.
  [[nodiscard]] SmuStatus clock_range(swsmu::Clock clock, swsmu::Feature dpm_feature, uint32_t boot_10khz, bool on_dc, uint32_t* min_mhz,
                                      uint32_t* max_mhz);
  // Soft maximum: MHz + 1 on MP1 13 (rounding); automatic sends 0xFFFF. Soft minimum: automatic sends 0. MHz is at most 0xFFFE (soft max
  // after rounding included), else InvalidArgument.
  [[nodiscard]] SmuStatus set_soft_max(swsmu::Clock clock, uint32_t mhz);
  [[nodiscard]] SmuStatus set_soft_min(swsmu::Clock clock, uint32_t mhz);
  [[nodiscard]] SmuStatus set_soft_max_automatic(swsmu::Clock clock);
  [[nodiscard]] SmuStatus set_soft_min_automatic(swsmu::Clock clock);
  // The soft range: maximum first, then minimum; 0 leaves that end alone.
  [[nodiscard]] SmuStatus set_soft_range(swsmu::Clock clock, uint32_t min_mhz, uint32_t max_mhz);
  [[nodiscard]] SmuStatus set_hard_min(swsmu::Clock clock, uint32_t mhz);
  [[nodiscard]] SmuStatus set_hard_max(swsmu::Clock clock, uint32_t mhz);
  // The hard range: maximum first, then minimum.
  [[nodiscard]] SmuStatus set_hard_range(swsmu::Clock clock, uint32_t min_mhz, uint32_t max_mhz);
  // Power limit. MP1 11: (controller 0 << 24) | (source << 16) | watts, get with (source << 16). MP1 13/14: set with watts, get with
  // source << 16. Other MP1 versions: NotSupported (open gap).
  [[nodiscard]] SmuStatus set_power_limit(swsmu::PowerSource source, uint32_t watts);
  [[nodiscard]] SmuStatus power_limit(swsmu::PowerSource source, uint32_t* watts);
  [[nodiscard]] SmuStatus notify_power_source(swsmu::PowerSource source);
  // XGMI power state: 1 = D0, 0 = D3.
  [[nodiscard]] SmuStatus set_xgmi_d0(bool d0);

  // --- 15.3.1 workload profiles
  // `profiles` is an OR of workload_bit(); the back-end mask is the OR of 1 << bit of each. dGPUs send SetWorkloadMask, Renoir and Van Gogh
  // ActiveProcessNotify. Arcturus refuses the custom profile on firmware < 0x360D00 (NotSupported); 13.0.0 / 13.0.10 add the power-saving bit
  // to a compute request on the firmware the document names; 14.0.2 turns deep sleep off with the compute profile and on otherwise.
  [[nodiscard]] SmuStatus set_workloads(uint32_t profiles);
  // The back-end mask set_workloads() would send (before the 13.0.0 compute rule), or NotSupported for a profile the back end lacks.
  [[nodiscard]] SmuStatus backend_workload_mask(uint32_t profiles, uint32_t* mask) const;

  // --- 15.3.2 APU clock limits; `instance` selects the VCN of 14.0.0 (0 or 1). 14.0.0 skips a message whose value is 0; ISPICLK and
  // ISPXCLK have a minimum only (max_mhz must be 0).
  [[nodiscard]] SmuStatus set_apu_clock_limits(ApuClock clock, uint32_t min_mhz, uint32_t max_mhz, uint8_t instance = 0);

  // --- 15.3.1 APU overdrive commits
  // Renoir, Van Gogh, Yellow Carp, 13.0.4, 13.0.5, 14.0.0: SetHardMinGfxClk, then SetSoftMaxGfxClk; 15.0.0: SetSoftMinGfxclk, then
  // SetSoftMaxGfxClk; Aldebaran: the common soft range of GFXCLK.
  [[nodiscard]] SmuStatus commit_apu_gfx_limits(uint32_t min_mhz, uint32_t max_mhz);
  // 13.0.6 class and 15.0.8.
  [[nodiscard]] SmuStatus commit_apu_overdrive(const ApuOverdrive& od);
  // Van Gogh per-core CPU limits: SetSoftMinCclk / SetSoftMaxCclk with (core << 20) | MHz, on firmware >= 0x43F1B00 and only in the manual
  // performance level (else NotSupported).
  [[nodiscard]] SmuStatus set_cclk_limits(uint32_t core, uint32_t min_mhz, uint32_t max_mhz, bool manual_level);
  // Cyan Skillfish: RequestGfxclk with 1000 to 2000 MHz.
  [[nodiscard]] SmuStatus request_gfxclk(uint32_t mhz);
  // Cyan Skillfish: ForceGfxVid with VID = (1550 - mV) * 160 / 1000 for 700 to 1129 mV; kNoVoltageOverride sends UnforceGfxVid.
  [[nodiscard]] SmuStatus set_gfx_voltage(uint32_t millivolts);
  static constexpr uint32_t kNoVoltageOverride = 5118;

  // --- 15.6 GFXOFF (AllowGfxOff / DisallowGfxOff on the MP1 versions that use them; NotSupported elsewhere).
  static bool gfxoff_by_message(IpVersion mp1);
  [[nodiscard]] SmuStatus set_gfxoff(bool allow);

  // --- 7.3 step 9: OverridePcieParameters per level, argument (level << 16) | (generation << 8) | width, after capping each level to `cap`.
  // Without PCIe DPM every level gets the capped maximum; with it only the levels the cap changed are sent. `levels` is the firmware's
  // table (at most 255 levels); an index above the defined range is InvalidArgument.
  [[nodiscard]] SmuStatus override_pcie(ArrayView<const PcieLevel> levels, PcieLevel cap, bool pcie_dpm);

  SwsmuMailbox& mailbox() { return mailbox_; }

 private:
  [[nodiscard]] SmuStatus send(swsmu::Message message, uint32_t argument, uint32_t* output = nullptr) {
    return mailbox_.send(message, argument, output);
  }
  [[nodiscard]] SmuStatus clock_message(swsmu::Message message, swsmu::Clock clock, uint32_t low16, uint32_t* output = nullptr);
  [[nodiscard]] SmuStatus deep_sleep(bool enable);
  bool has_message(swsmu::Message message) const;

  SwsmuMailbox& mailbox_;
  const swsmu::BackendMap& map_;
  IpVersion mp1_;
  swsmu::Backend backend_;
  uint32_t smu_version_ = 0;
  uint64_t allowed_ = ~uint64_t{0};
  bool scpm_ = false;
};

}  // namespace hardware::amd_fw
