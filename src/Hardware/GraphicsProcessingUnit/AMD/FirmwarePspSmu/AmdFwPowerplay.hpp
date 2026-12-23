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

// The powerplay managers of docs/Hardware/AMD/FirmwarePspSmu.md section 7.6 (Vega 10, Vega 12, Vega 20 and Raven), over the powerplay
// mailbox of 6.7 (LegacyMailbox, LegacyKind::Powerplay):
//   - the per-table buffers (one page-aligned buffer per table, the tool buffer PMSTATUSLOG) and the transfers of 6.8, which send
//     SetDriverDramAddrHigh/Low with the table's own buffer before every TransferTable* message;
//   - the start checks of all four (PMFW flags, driver-interface version with the 0x687F exception, tool table, Raven version and
//     GFXOFF rule, Vega 20 version gates);
//   - the enable sequences of Vega 10, Vega 12 and Vega 20;
//   - the Raven run time (DPMCLOCKS and the graphics clock range, SetGfxCGPG, the DPM restore on resume, GFXOFF with the
//     PWR_MISC_CNTL_STATUS poll, the workload change with GFXOFF held off, and the other messages);
//   - the PPTable thermal limits (15.7) of Vega 10/12/20.
// What the document leaves to the family unit (the Vega 10 SMC table built from the VBIOS, the OD8 capabilities, the boot clocks, the PCIe
// table and the platform cap) comes in through the configuration structures.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuOverdrive.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// The powerplay manager of a chip (Raven 2 and Picasso use the Raven manager). False: the chip has none.
[[nodiscard]] bool powerplay_chip(Chip chip, PowerplayChip* out);

// The message numbers a manager uses (FirmwarePspSmu.SmuMessages.md); 0 where the interface has no such message.
struct PowerplayMessages {
  uint16_t get_smu_version, get_driver_if_version;
  uint16_t set_driver_dram_high, set_driver_dram_low, set_tools_dram_high, set_tools_dram_low;
  uint16_t smu2dram, dram2smu;
  uint16_t num_displays;                      // NumOfDisplays (Vega), SetDisplayCount (Raven)
  uint16_t set_allowed_high, set_allowed_low, enable_all, get_enabled_high, get_enabled_low;
  uint16_t enable_features, disable_features; // Vega 10: the 32-bit pair; Vega 12/20: the Low pair
  uint16_t min_deep_sleep_dcefclk;
  uint16_t run_btc, run_acg_btc, run_afll_btc;
  uint16_t override_pcie, overdrive_percentage, uclk_fast_switch, fclk_gfxclk_ratio;
  uint16_t get_min_dpm, get_max_dpm, get_dc_mode_max_dpm, get_ppt_limit;
  uint16_t configure_telemetry, set_floor_soc_voltage;
  // Raven
  uint16_t enable_gfxoff, disable_gfxoff, active_process_notify;
  uint16_t get_min_gfxclk, get_max_gfxclk, set_gfx_cgpg, set_hard_min_gfxclk, set_soft_max_gfxclk;
  uint16_t power_up_vcn, power_down_vcn, power_up_sdma, power_down_sdma, power_gate_mmhub;
};
const PowerplayMessages& powerplay_messages(PowerplayChip chip);

// PPCLK_e of the Vega 12 and Vega 20 interface headers (Vega 20 adds FCLK).
namespace ppclk {
inline constexpr uint8_t kGfxclk = 0, kVclk = 1, kDclk = 2, kEclk = 3, kSocclk = 4, kUclk = 5, kDcefclk = 6, kDispclk = 7, kPixclk = 8,
                         kPhyclk = 9, kFclk = 10;
inline constexpr uint8_t kCountVega12 = 10, kCountVega20 = 11;
}
// The feature bits the sequences test (smu9.h for Vega 10/12, smu11_driver_if.h for Vega 20; equal for these three).
inline constexpr uint8_t kPpFeatureDpmUclk = 2, kPpFeatureDpmSocclk = 3, kPpFeatureDpmLink = 8, kPpFeatureDpmDcefclk = 9;
// POWER_SOURCE_AC of smu11_driver_if.h.
inline constexpr uint32_t kPpPowerSourceAc = 0;

struct PowerplayStartReport {
  uint32_t smu_version = 0;          // GetSmuVersion as returned (Raven, Vega 20)
  uint32_t firmware_version = 0;     // Raven: smu_version >> 8
  uint32_t if_version = 0;
  bool if_checked = false;           // the interface version was compared (Vega 10 outside the 0x687F exception, Raven)
  bool gfxoff_allowed = true;        // false on Raven 1 with firmware < 0x1E45
  bool ecc_allowed = true;           // Vega 20: firmware >= 0x282100
  bool df_cstate_control = false;    // Vega 20: firmware >= 0x283200
  bool metrics_socket_power = false; // Vega 20: firmware 0x282E00 only
};

// Vega 10 (7.6 "Vega 10 enable sequence"): the SMC table is built by the family unit from the VBIOS; this sends the messages around it.
struct Vega10EnableConfig {
  uint32_t telemetry = 0;                // ConfigureTelemetry argument (VBIOS telemetry value)
  ConstByteView pptable;                 // the SMC table (PPTable_t of smu9_driver_if.h), uploaded as PPTABLE
  ConstByteView avfs_fuse_override;      // uploaded as AVFS_FUSE_OVERRIDE when not empty
  bool lock_soc_voltage = false;         // the boot state locks the SoC voltage
  uint32_t floor_soc_voltage = 0;        // SetFloorSocVoltage argument while locked
  uint32_t min_deep_sleep_dcefclk = 0;   // SetMinDeepSleepDcefclk argument (MHz)
  uint32_t features = 0;                 // EnableSmuFeatures: every supported feature (smu9.h FEATURE_*_BIT)
  bool pcie_dpm = true;                  // false: DisableSmuFeatures with the link DPM bit afterwards
};

struct Vega12EnableConfig {
  uint64_t allowed_features = 0;
  ConstByteView pptable;                 // PPTable_t of vega12/smu9_driver_if.h
  uint32_t boot_dcefclk_10khz = 0;       // the boot DCEF clock; SetMinDeepSleepDcefclk gets it / 100
  ArrayView<const PcieLevel> pcie_levels;   // the PPTable's link levels (generation 0..3, width 1..6)
  PcieLevel pcie_cap;
  bool pcie_dpm = true;
  bool power_containment = false;
  uint32_t tdp_adjustment = 0;           // OverDriveSetPercentage argument
  uint32_t boot_gfxclk_10khz = 0, boot_uclk_10khz = 0, boot_socclk_10khz = 0;
};

struct Vega20EnableConfig : Vega12EnableConfig {
  uint32_t fclk_gfxclk_ratio = 0;        // SetFclkGfxClkRatio argument (the driver's default is 0)
  ArrayView<const OdLimit> od8;          // the OD8 capabilities of the PPTable: OverDriveTable_t field and range
};

struct PpClockRange {
  uint32_t min_mhz = 0, max_mhz = 0;
};
struct PowerplayEnableReport {
  uint64_t enabled_features = 0;
  PpClockRange ranges[ppclk::kCountVega20] = {};   // Vega 12: GetMinDpmFreq / GetMaxDpmFreq per clock
  uint32_t boot_gfxclk_mhz = 0, boot_uclk_mhz = 0, boot_socclk_mhz = 0, boot_dcefclk_mhz = 0;   // the default DPM tables
  // Vega 20 step 11: the maximum sustainable clocks.
  uint32_t sustainable_uclk_mhz = 0, sustainable_socclk_mhz = 0, sustainable_dcefclk_mhz = 0, sustainable_dispclk_mhz = 0,
           sustainable_phyclk_mhz = 0, sustainable_pixclk_mhz = 0;
  bool uvd_gated = false, vce_gated = false;   // Vega 20 step 9 (driver state, no message)
  uint32_t od_clamped = 0;                     // Vega 20 step 13: bit per OD8 limit whose field was outside it (clamped before upload)
  uint32_t ppt_limit = 0;                      // Vega 20 step 14
};

// Raven's back-end init (7.6 "Raven run time").
struct RavenClocks {
  uint32_t min_gfxclk_mhz = 0, max_gfxclk_mhz = 0;
};

class AmdFwPowerplay {
 public:
  // `mailbox` is the powerplay mailbox (LegacyKind::Powerplay) of this chip's MP1. `time` paces the Raven GFXOFF poll, `gfxoff_polls`
  // bounds it (1 us each).
  AmdFwPowerplay(IAmdFwDevice& device, driver::ITimeSource& time, LegacyMailbox& mailbox, Chip chip, DeviceId id,
                 uint64_t gfxoff_polls = kPowerplayPolls);
  ~AmdFwPowerplay();
  AmdFwPowerplay(const AmdFwPowerplay&) = delete;
  AmdFwPowerplay& operator=(const AmdFwPowerplay&) = delete;

  bool valid() const { return valid_; }
  PowerplayChip chip() const { return pp_; }
  const PowerplayMessages& messages() const { return powerplay_messages(pp_); }

  // One page-aligned buffer per table of 7.6 (VRAM; Raven VRAM or GTT), the tool buffer included. NoMemory -> Failed with every buffer
  // already allocated released.
  [[nodiscard]] SmuStatus allocate_tables();
  void release_tables();
  // The buffer of a table (empty if the chip has none or it is not allocated).
  [[nodiscard]] const GpuBuffer* buffer(swsmu::Table table) const;

  // Start steps 1 to 5. Needs allocate_tables() first on Vega (the tool-table address). NotSupported: the PMFW is not running (Vega) or
  // the interface version does not match; Timeout/Failed: a message failed.
  [[nodiscard]] SmuStatus start(PowerplayStartReport* report);

  // 6.8 for one table: copy, HDP flush, address, TransferTableDram2Smu (`sub` in bits 31:16: the workload bit of the Vega 20 activity
  // monitor table, else 0), or address, TransferTableSmu2Dram, HDP invalidate, copy. The data must be exactly the table's size.
  [[nodiscard]] SmuStatus table_to_smu(swsmu::Table table, uint16_t sub, ConstByteView data);
  [[nodiscard]] SmuStatus table_from_smu(swsmu::Table table, uint16_t sub, ByteView data);

  [[nodiscard]] SmuStatus enable_vega10(const Vega10EnableConfig& config);
  [[nodiscard]] SmuStatus enable_vega12(const Vega12EnableConfig& config, PowerplayEnableReport* report);
  [[nodiscard]] SmuStatus enable_vega20(const Vega20EnableConfig& config, PowerplayEnableReport* report);

  // --- Raven
  // DPMCLOCKS into `dpm_clocks` (its exact size), then GetMinGfxclkFrequency and GetMaxGfxclkFrequency.
  [[nodiscard]] SmuStatus raven_init(ByteView dpm_clocks, RavenClocks* clocks);
  // ASIC setup: SetGfxCGPG 1 when graphics power gating is supported (nothing otherwise).
  [[nodiscard]] SmuStatus raven_setup(bool gfx_power_gating);
  // DPM enable: nothing at first start; on resume SetHardMinGfxClk then SetSoftMaxGfxClk with the saved limits.
  [[nodiscard]] SmuStatus raven_dpm_enable(bool resume, uint32_t hard_min_gfxclk_mhz, uint32_t soft_max_gfxclk_mhz);
  // EnableGfxOff (NotSupported when start() found the Raven 1 rule) or DisableGfxOff and the PWR_MISC_CNTL_STATUS poll until
  // PWR_GFXOFF_STATUS reads 2 (Timeout after `gfxoff_polls` polls of 1 us, by default the powerplay count of 6.1).
  [[nodiscard]] SmuStatus raven_set_gfxoff(bool enable);
  bool raven_gfxoff_enabled() const { return gfxoff_enabled_; }
  // ActiveProcessNotify(1 << workload); for a non-zero workload GFXOFF is held off around the message (15.3.1) when it was on.
  [[nodiscard]] SmuStatus raven_set_workload(uint8_t workload);
  [[nodiscard]] SmuStatus raven_power_vcn(bool up);
  [[nodiscard]] SmuStatus raven_power_sdma(bool up);
  [[nodiscard]] SmuStatus raven_power_gate_mmhub();

  // Common messages.
  [[nodiscard]] SmuStatus set_display_count(uint32_t displays);
  [[nodiscard]] SmuStatus set_min_deep_sleep_dcefclk(uint32_t mhz);
  [[nodiscard]] SmuStatus send(uint16_t message, uint32_t argument, uint32_t* result = nullptr);

  static constexpr uint32_t kPwrMiscCntlStatus = 0x183;   // PWR segment 0
  static constexpr uint32_t kGfxoffStatusShift = 1, kGfxoffStatusMask = 0x3, kGfxoffStatusOff = 2;

 private:
  static constexpr uint32_t kMaxTables = 6;
  [[nodiscard]] int32_t slot(swsmu::Table table) const;
  [[nodiscard]] SmuStatus set_address(uint16_t high, uint16_t low, uint64_t address);
  [[nodiscard]] SmuStatus check_flags();
  [[nodiscard]] SmuStatus upload(swsmu::Table table, ConstByteView data);
  [[nodiscard]] SmuStatus allowed_mask(uint64_t mask);
  [[nodiscard]] SmuStatus enable_all(uint64_t* enabled);
  [[nodiscard]] SmuStatus override_pcie(ArrayView<const PcieLevel> levels, PcieLevel cap, bool pcie_dpm);
  [[nodiscard]] SmuStatus disable_feature_low(uint8_t bit);
  [[nodiscard]] SmuStatus vega20_overdrive(ArrayView<const OdLimit> limits, uint32_t* clamped);
  [[nodiscard]] SmuStatus max_sustainable(uint8_t clock, uint32_t* out);

  IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  LegacyMailbox& mailbox_;
  Chip chip_;
  DeviceId id_;
  uint64_t gfxoff_polls_;
  PowerplayChip pp_ = PowerplayChip::Vega10;
  SmuTraits traits_;
  bool valid_ = false;
  bool gfxoff_allowed_ = true;
  bool gfxoff_enabled_ = false;
  GpuBuffer buffers_[kMaxTables] = {};
};

// 15.7: the PPTable's edge, hotspot and HBM limits (TedgeLimit, ThotspotLimit, ThbmLimit, degrees C) on Vega 10/12/20. NotSupported:
// Raven (no PPTable buffer); InvalidArgument: `pptable` shorter than the fields.
[[nodiscard]] SmuStatus powerplay_thermal_limits(PowerplayChip chip, ConstByteView pptable, PptableThermalLimits* out);

}  // namespace hardware::amd_fw
