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

// The SMU 11 bring-up and the power run time of docs/Hardware/AMD/Navi1x.md 15.6 (7.1 step 7 and the late steps 11 and 12), over the
// firmware unit's swsmu layer (FirmwarePspSmu.md 6.5, 6.8, 7.3: AmdFwSwsmuStart, AmdFwSmuControl, AmdFwThermal, AmdFwMetricsReader):
//
//   - the driver table, tool table and metrics copy (6.8), allocated through the firmware device;
//   - the bring-up in the document's order: display count 0, the table addresses, the power-play table built by AmdNavi1xPowerTable,
//     RunBtc, the allowed-feature mask, the PCIe levels (each of the two link levels clamped to the platform), EnableAllSmuFeatures, the
//     enabled mask, the DPM tables (GetDpmFreqByIndex, GetMaxDpmFreq), the thermal range and alert (THM_THERMAL_INT_CTRL/ENA), the
//     minimum DCEF deep-sleep clock; then the MP1 software interrupt (ID 0xFE, INT_MASK cleared) and the UMC hybrid-CDR workaround;
//   - the run time: GFXOFF allowed once the graphics core is up, and every later graphics MMIO bracketed by a disallow/allow pair
//     (GfxAccess, counted so that nested and concurrent brackets send one pair); the temperatures from the metrics table; the THM,
//     ROM_SMUIO (CTF) and MP1 interrupts with the MP1 acknowledge; BACO capability for the reset of 15.1;
//   - Cyan Skillfish (SMU 11.8): the version query and the clock and voltage requests only.
//
// Threads: start() and stop() run in the device's bring-up. The GFXOFF counter, the metrics cache and the clock requests are under one
// kernel::Mutex (the SMU mailbox has its own); handle_interrupt() runs on the interrupt thread and only touches the MP1 acknowledge
// register and atomics.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIh.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPowerTable.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kVcnPowerUpArgument = 1;   // PowerUpVcn's argument on SMU 11 (status file, open gaps)

enum class VideoBlock : uint8_t { kVcn, kJpeg };

// The SMU side of 13 "Power" (AmdNavi1xPower implements it): PowerUpVcn/PowerDownVcn, PowerUpJpeg/PowerDownJpeg, each sent only when the
// block's power-gating feature (VCN_PG, JPEG_PG) is enabled; without it the block is never gated and Ok is the true answer.
class IAmdNavi1xVideoPower {
 public:
  [[nodiscard]] virtual amd_fw::SmuStatus video_power(VideoBlock block, bool up) = 0;

 protected:
  constexpr IAmdNavi1xVideoPower() = default;
  ~IAmdNavi1xVideoPower() = default;
};

// 15.6 "UMC hybrid-CDR workaround".
inline constexpr uint32_t kUmcWaNavi10Firmware = 0x002A3500, kUmcWaNavi14Firmware = 0x00351D00;
inline constexpr uint32_t kUmcWaNewMcFirmware = 1u << 0, kUmcWaHybridCdrDisabled = 1u << 1;
inline constexpr uint64_t kUmcDummyBytes = 0x40000, kUmcPatternBytes = 0x1000;
inline constexpr uint32_t kUmcDummyPstateMaxMhz = 750;

// The interrupts of 15.6 (client, source).
inline constexpr uint8_t kThmSourceHigh = 0, kThmSourceLow = 1, kSmuioSourceCtf = 83, kMp1SourceMessage = 0xFE;
// MP1 context ids.
inline constexpr uint32_t kMp1ContextAc = 3, kMp1ContextDc = 4, kMp1ContextThrottling = 7;

enum class PowerEvent : uint8_t { kNone, kOverTemperature, kUnderTemperature, kCriticalTemperature, kAcPower, kDcPower, kThrottling, kSmuOther };
const char* power_event_name(PowerEvent event);
// The event of an interrupt-vector entry (kNone: not a power source).
PowerEvent classify_power_interrupt(const amd_core::IvEntry& iv);

// The DPM clocks the driver keeps a table for.
enum class DpmClock : uint8_t { kGfx, kSoc, kMem, kVclk, kDclk, kDcef, kCount };
inline constexpr uint32_t kDpmClockCount = static_cast<uint32_t>(DpmClock::kCount);
inline constexpr uint32_t kMaxDpmLevels = 16;   // NUM_GFXCLK_DPM_LEVELS, the largest
struct DpmTable {
  uint32_t levels = 0;
  bool fine_grained = false;
  bool from_firmware = false;    // false: the DPM feature is off, the single level is the boot clock
  uint32_t mhz[kMaxDpmLevels] = {};
  uint32_t max_mhz = 0;          // GetMaxDpmFreq (the boot clock when the feature is off)
  uint32_t lowest() const { return levels == 0 ? 0 : mhz[0]; }
  uint32_t highest() const { return levels == 0 ? 0 : mhz[levels - 1]; }
};

// The boot clocks (10 kHz units) a DPM table falls back to when its feature is off, and the DCEF clock of SetMinDeepSleepDcefclk.
struct BootClocks {
  uint32_t gfx_10khz = 0, soc_10khz = 0, mem_10khz = 0, vclk_10khz = 0, dclk_10khz = 0, dcef_10khz = 0;
};

struct PowerSetup {
  uint16_t pci_device = 0;
  uint8_t pci_revision = 0;
  uint8_t strap_revision = 0;               // 1.2
  amd_fw::PpFeatureMask user;               // the user's power-feature mask
  bool uclk_dpm = true;
  VbiosPowerTables tables;                  // from find_power_tables() (unused on Cyan Skillfish)
  amd_fw::PcieLevel pcie_cap{4, 6};         // the platform's PCIe generation and width indices (Gen5, x16 when unknown: no clamp)
  bool display_driver = true;
  BootClocks boot;
};

enum class PowerStep : uint8_t {
  kNone, kSetup, kPowerTable, kMemory, kSmu, kMp1Interrupt, kUmcWorkaround, kMetrics,
};
const char* power_step_name(PowerStep step);

struct PowerReport {
  PowerStep failed_step = PowerStep::kNone;
  amd_fw::SmuStatus status = amd_fw::SmuStatus::Ok;
  PowerTableError table_error = PowerTableError::kNone;
  amd_fw::SwsmuStartReport smu;
  bool if_version_expected = false;      // GetDriverIfVersion equals the version of 15.6 (logged only, never refused)
  uint64_t allowed_features = 0;
  bool secure = false;
  bool baco = false;                     // 15.6: BACO usable for the reset of 15.1
  bool umc_dummy_table = false;          // step 2 of the workaround ran (the dummy-read buffer is given to the firmware)
  bool umc_dummy_pstate = false;         // step 3 ran
  uint32_t umc_reply = 0;                // GetUMCFWWA's answer (when sent)
};

class AmdNavi1xPower final : public IAmdNavi1xVideoPower, public IAmdNavi1xDisplaySmu, private amd_fw::ISwsmuStartHooks {
 public:
  // `smu` is the mailbox, control and power layer of AmdNavi1xFwDevice.hpp over `device`; `registers` the register BAR (MP1 interrupt
  // registers, RCC_BIF_STRAP0).
  AmdNavi1xPower(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, AmdNavi1xSmu& smu, const SmuSetup& setup, const ChipInfo& chip);
  ~AmdNavi1xPower() { stop(); }
  AmdNavi1xPower(const AmdNavi1xPower&) = delete;
  AmdNavi1xPower& operator=(const AmdNavi1xPower&) = delete;

  // 7.1 step 7 / 15.6. On failure the interrupts are masked again and every buffer given back.
  [[nodiscard]] amd_fw::SmuStatus start(const PowerSetup& setup, PowerReport* report);
  // GFXOFF disallowed, the thermal alert and the MP1 interrupt masked, the buffers released. Safe when not started.
  void stop();
  bool running() const { return running_; }

  // --- GFXOFF (15.4 "Graphics power-off", 7.1 step 12)
  // Allows GFXOFF when the GFXOFF feature came up enabled; NotSupported otherwise (the chip, the user or the firmware said no).
  [[nodiscard]] amd_fw::SmuStatus allow_gfxoff();
  // Stops GFXOFF for good (before a stop, suspend or reset).
  [[nodiscard]] amd_fw::SmuStatus disallow_gfxoff();
  bool gfxoff_allowed() const;
  // The bracket around graphics MMIO while GFXOFF may be active: the first begin sends DisallowGfxOff, the last end AllowGfxOff.
  [[nodiscard]] amd_fw::SmuStatus begin_gfx_access();
  [[nodiscard]] amd_fw::SmuStatus end_gfx_access();

  // --- telemetry and interrupts
  // A reading of the metrics table (millidegrees for temperatures); the table is fetched at most once per millisecond.
  [[nodiscard]] amd_fw::SmuStatus read_sensor(amd_fw::MetricsSensor sensor, uint32_t* value);
  // The edge temperature in millidegrees, -1 when unknown.
  int32_t temperature_millicelsius();
  // Classifies a THM, ROM_SMUIO or MP1 entry, acknowledges an MP1 message, re-enables the AC/DC interrupt after an AC/DC event, and
  // counts the event.
  PowerEvent handle_interrupt(const amd_core::IvEntry& iv);
  uint64_t event_count(PowerEvent event) const;

  // --- state
  const DpmTable& dpm(DpmClock clock) const { return dpm_[static_cast<uint32_t>(clock)]; }
  uint64_t enabled_features() const { return enabled_features_; }
  bool feature_enabled(uint8_t bit) const { return bit < 64 && ((enabled_features_ >> bit) & 1) != 0; }
  bool baco_usable() const { return baco_; }
  const PowerTableInfo& table_info() const { return info_; }
  uint32_t smu_version() const { return smu_version_; }

  // --- 12 step 1, the display's questions (discrete chips with the SMU running; NotSupported otherwise):
  // the memory-clock levels of the UCLK DPM table (MHz x 1000) and the maximum sustainable clocks: the boot UCLK, SOCCLK and DCEFCLK; for
  // each clock whose DPM feature runs (UCLK, SOCCLK; DCEFCLK together with DISPCLK, PHYCLK and PIXCLK) GetDcModeMaxDpmFreq, and
  // GetMaxDpmFreq when that answers 0 (FirmwarePspSmu.md 7.3, step 11 of the SMU 11 sequence); UCLK capped at SOCCLK. A clock without an
  // answer of its own (DISPCLK, PHYCLK, PIXCLK with DCEF DPM off) is unlimited (0xFFFFFFFF kHz); DPP, DSC and fabric are not reported (0).
  [[nodiscard]] amd_fw::SmuStatus display_clocks(DisplaySmuClocks* out) override;
  // 7.2 step 14: the watermark-range table (Watermarks_t, smu::watermarks::kBytes) to the SMU through the driver table.
  [[nodiscard]] amd_fw::SmuStatus write_watermarks(ConstByteView table) override;
  // A lit display's clock minimum: SetHardMinByFreq on DCEFCLK, DISPCLK, PIXCLK or PHYCLK, whose DPM runs with the DCEFCLK DPM feature
  // (NotSupported without it, the clocks then stay at their boot values).
  [[nodiscard]] amd_fw::SmuStatus display_hard_min(DisplaySmuClock clock, uint32_t mhz) override;
  // NumOfDisplays.
  [[nodiscard]] amd_fw::SmuStatus display_count(uint32_t displays) override;

  // --- Cyan Skillfish (SMU 11.8): graphics clock 1000..2000 MHz, voltage 700..1129 mV or amd_fw::kNoVoltageOverride (UnforceGfxVid).
  [[nodiscard]] amd_fw::SmuStatus request_gfxclk(uint32_t mhz);
  [[nodiscard]] amd_fw::SmuStatus set_gfx_voltage(uint32_t millivolts);

  // --- 13 "Power": PowerUpVcn (argument 1) / PowerDownVcn, PowerUpJpeg / PowerDownJpeg (argument 0), sent only while VCN_PG / JPEG_PG
  // is enabled (Ok without: the block is never gated). NotSupported before start() or on a back end without the message.
  [[nodiscard]] amd_fw::SmuStatus video_power(VideoBlock block, bool up) override;

  // The MP1 software interrupt of 15.6 on the register BAR (exposed for the tests).
  void mp1_interrupt(bool enable);
  void mp1_acknowledge();

 private:
  // ISwsmuStartHooks
  amd_fw::SmuStatus apu_power_up(amd_fw::AmdFwSmuControl& control) override;
  amd_fw::SmuStatus build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) override;
  bool thermal_range(int32_t* minimum_c, int32_t* shutdown_c) override;

  [[nodiscard]] amd_fw::SmuStatus start_discrete(const PowerSetup& setup, PowerReport* report);
  [[nodiscard]] amd_fw::SmuStatus start_cyan_skillfish(PowerReport* report);
  [[nodiscard]] amd_fw::SmuStatus umc_workaround(PowerReport* report);
  [[nodiscard]] bool allocate_tables();
  void release_tables();
  [[nodiscard]] amd_fw::SmuStatus fail(PowerReport* report, PowerStep step, amd_fw::SmuStatus status);

  amd_fw::IAmdFwDevice& device_;
  AmdNavi1xSmu& smu_;
  const SmuSetup& setup_;
  const ChipInfo& chip_;
  Optional<amd_fw::AmdFwThermal> thermal_;   // empty without a THM layout (Cyan Skillfish)
  amd_fw::SmuMetricsCache metrics_cache_;
  amd_fw::AmdFwMetricsReader metrics_reader_;
  amd_fw::GpuBuffer driver_table_, tool_table_, umc_buffer_;
  uint8_t metrics_copy_[smu::kMetricsUnionBytes] = {};
  uint8_t pptable_[smu::pptable::kBytes] = {};
  PowerTableInfo info_;
  BootClocks boot_;
  DpmTable dpm_[kDpmClockCount];
  uint64_t enabled_features_ = 0;
  uint32_t smu_version_ = 0;
  uint64_t events_[8] = {};          // per PowerEvent, atomics
  mutable kernel::Mutex lock_;       // GFXOFF state and count, the metrics copy
  uint32_t gfx_access_ = 0;
  bool gfxoff_on_ = false;           // AllowGfxOff is in force (or would be without the brackets)
  bool thermal_on_ = false, mp1_on_ = false;
  bool baco_ = false;
  bool running_ = false;
};

}  // namespace hardware::amd_navi1x
