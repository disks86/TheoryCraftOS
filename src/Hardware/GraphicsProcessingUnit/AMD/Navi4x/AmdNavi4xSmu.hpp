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

// Power management of a Navi 4x (MP1 14.0.2 / 14.0.3): docs/Hardware/AMD/Navi4x.md 7.2 step 5, 15.2, 15.4 (mode 1), 15.5, 15.7, on top of
// FirmwarePspSmu's swsmu layer (FirmwarePspSmu.md 6.5, 6.6, 6.8, 7.3, 14.2, 15.9, 15.10):
//
//   - AmdNavi4xSmuDevice: the amd_fw::IAmdFwDevice the SMU code uses. Everything is the unit's firmware device except video memory: the SMU
//     tables accept only VRAM (6.8), and the unit reaches video memory only through the frame-buffer BAR (a register space, not a CPU
//     pointer). A VRAM buffer therefore has a CPU copy in system memory: hdp_flush() writes every copy out through the BAR before the HDP
//     flush (the SMU reads what the CPU wrote), hdp_invalidate() reads them back (the CPU reads what the SMU wrote).
//   - the combined power-play table of 15.7 (`parse_powerplay`): the embedded PPTable_t at 0x540, the platform caps (HARDWAREDC: AC/DC by
//     GPIO; BACO; MACO only with BACO), the software shutdown temperature, overdrive off when either basic limit's FeatureCtrlMask is 0,
//     no fan control when FEATURE_FAN_CONTROL is clear in PFE_Settings.FeaturesToRun[0].
//   - AmdNavi4xSmu: the bring-up of 7.3 for this chip (the driver table and the 0x19000-byte tool table in VRAM, the combined table read
//     from the SMU, the PPTable_t sent back unless SCPM, the DPM tables of every clock whose DPM feature is on, the THM thresholds from
//     the shutdown temperature), metrics (15.7: SMU_METRICS re-read at most once per millisecond), suspend (15.10: 14.0.2 and 14.0.3 keep
//     their features; PMFW handles it), stop (PrepareMp1ForUnload) and the mode-1 reset of 15.4 through the debug mailbox (15.9: message 2,
//     1000 ms on MP1 14). FirmwarePspSmu's AmdFwSmuPower does the same, but its header cannot be included beside AmdFwPsp.hpp (both
//     define amd_fw::kMode1WaitUs; status file, integration request R4), so the two steps are written here on amd_fw::send_debug_message.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuMetrics.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfxOff.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xSmuTables.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// --- the SMU's firmware device ------------------------------------------------------------------------------------------------------------
class AmdNavi4xSmuDevice final : public amd_fw::IAmdFwDevice {
 public:
  static constexpr uint32_t kMaxVramBuffers = 4;

  // `base` serves registers, segments, SMN, GTT buffers and the HDP flush; `vram` and `aperture` (the frame-buffer BAR, VRAM offset 0 at
  // aperture offset 0) the VRAM buffers, whose GPU address is plan.mc_address(offset).
  AmdNavi4xSmuDevice(AmdNavi4xFwDevice& base, AmdNavi4xVram& vram, driver::IRegisterSpace& aperture, const MemoryPlan& plan,
                     allocators::IAllocator& allocator)
      : base_(base), vram_(vram), aperture_(aperture), plan_(plan), allocator_(allocator) {}
  ~AmdNavi4xSmuDevice();
  AmdNavi4xSmuDevice(const AmdNavi4xSmuDevice&) = delete;
  AmdNavi4xSmuDevice& operator=(const AmdNavi4xSmuDevice&) = delete;

  driver::IRegisterSpace& registers() override { return base_.registers(); }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override {
    return base_.segment_base(ip, instance, segment, dword_base);
  }
  uint32_t smn_read32(uint32_t address) override { return base_.smn_read32(address); }
  void smn_write32(uint32_t address, uint32_t value) override { base_.smn_write32(address, value); }
  // The CPU copies of the VRAM buffers written through the BAR, then the base device's flush (CPU caches and the 6.5 HDP flush).
  void hdp_flush() override;
  // The base device's invalidate, then the VRAM buffers read back into their CPU copies.
  void hdp_invalidate() override;
  // Vram (and VramOrGtt): a page-rounded VRAM range at `alignment` (a power of two of at least 4 KiB) inside the CPU-visible window,
  // zeroed in VRAM and in its copy. Gtt: the base device. False, with nothing kept: no room, no slot, out of memory, a bad size.
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return base_.vram_bytes(); }

  // Reads `out.size()` bytes of a VRAM buffer from `offset` straight through the BAR into `out` (no copy of the whole buffer), for the
  // tables the CPU reads often. False: not a live VRAM buffer of this device, or a range outside it.
  [[nodiscard]] bool read_vram(const amd_fw::GpuBuffer& buffer, uint64_t offset, ByteView out);
  uint32_t live_vram_buffers() const;

  // A VRAM range only the SMU touches (the tool table): no CPU copy and not cleared. False: no room. `address` is its GPU address.
  [[nodiscard]] bool allocate_device_only(uint64_t bytes, uint64_t alignment, uint64_t* offset, uint64_t* address);
  void release_device_only(uint64_t offset) { (void)vram_.release(offset); }

 private:
  struct Slot {
    UniquePointer<ByteBuffer> copy;
    uint64_t offset = 0, bytes = 0;
    bool live = false;
  };
  static constexpr uint64_t kVramCookie = 1ull << 63;   // VRAM cookies; the base device's GTT cookies are small slot numbers
  void write_out(const Slot& slot);
  void read_back(Slot& slot);

  AmdNavi4xFwDevice& base_;
  AmdNavi4xVram& vram_;
  driver::IRegisterSpace& aperture_;
  const MemoryPlan& plan_;
  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  Slot slots_[kMaxVramBuffers];
};

// --- 15.7 the combined power-play table ---------------------------------------------------------------------------------------------------
enum class PowerplayError : uint8_t {
  kNone,
  kTruncated,     // shorter than the header's structure size, or a structure size below the 5812-byte table
  kBadPptable,    // the embedded PPTable_t lacks a field the unit reads (a companion that no longer matches the back end)
};
const char* powerplay_error_name(PowerplayError error);

struct PowerplayFacts {
  uint32_t platform_caps = 0;
  uint16_t structure_size = 0;       // atom_common_table_header.structuresize
  uint8_t table_revision = 0;        // SMU_14_0_2_TABLE_FORMAT_REVISION (23) on the tables the document was written from
  bool acdc_by_gpio = false;         // HARDWAREDC
  bool baco = false;                 // BACO
  bool bamaco = false;               // MACO, only with BACO: the BACO sequence becomes BAMACO
  bool overdrive = false;            // both basic overdrive limits have a non-zero FeatureCtrlMask
  bool fan_control = false;          // FEATURE_FAN_CONTROL set in PFE_Settings.FeaturesToRun[0]
  uint16_t shutdown_c = 0;           // software_shutdown_temp
};

// Reads the packed table `combo` (as the SMU wrote it to the driver table: 0x4000 bytes, the table in front) and copies its smc_pptable
// into `pptable` (exactly kPptableBytes). Nothing is written to `pptable` on failure.
[[nodiscard]] PowerplayError parse_powerplay(ConstByteView combo, PowerplayFacts* facts, ByteView pptable);

// --- the SMU ------------------------------------------------------------------------------------------------------------------------------
enum class SmuStep : uint8_t {
  kNone,
  kConfig,        // an MP1 version this unit does not drive, or no FirmwarePspSmu traits / mailbox for it
  kOutOfMemory,   // the driver or tool table (VRAM), a CPU copy, the objects
  kNotRunning,    // MP1 FIRMWARE_FLAGS.INTERRUPTS_ENABLED is 0: no PMFW (status: report.smu)
  kTableAddress,  // SetDriverDramAddrHigh/Low refused (report.smu)
  kPowerplay,     // the combined table: the transfer (report.smu) or its contents (report.powerplay)
  kStart,         // FirmwarePspSmu 7.3 steps 2-12 (report.smu, report.start.failed_step)
  kNotReady,      // already started / not started
};
const char* smu_step_name(SmuStep step);

struct SmuStartReport {
  SmuStep step = SmuStep::kNone;
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
  PowerplayError powerplay = PowerplayError::kNone;
  amd_fw::SwsmuStartReport start;
};

inline constexpr uint32_t kDpmClocks = 7;   // GFXCLK, SOCCLK, UCLK, FCLK, VCLK, DCLK, DCEFCLK

struct SmuConfig {
  bool psp_loaded = true;            // the PSP loaded the SMU image (7.2 step 4)
  bool scpm = false;                 // the PSP delivered the power-play table: the PPTable_t is not sent back (FirmwarePspSmu 7.3 step 6)
  bool display_driver = true;
  uint64_t allowed_features = ~uint64_t{0};
  // The video BIOS boot frequencies in MHz by kDpmClocks order (GFXCLK, SOCCLK, UCLK, FCLK, VCLK, DCLK, DCEFCLK; 0: not known). A clock
  // whose DPM feature is off runs at this value, and its table becomes that one level (FirmwarePspSmu 15.3).
  uint32_t boot_mhz[kDpmClocks] = {};
};

// The DPM levels of one clock (FirmwarePspSmu 7.3 step 12), in MHz.
struct DpmClockTable {
  amd_fw::swsmu::Clock clock = amd_fw::swsmu::Clock::Count;
  uint32_t count = 0;
  bool fine_grained = false;
  uint32_t mhz[smu14::kNumGfxclkDpmLevels] = {};
};

// Readings of SmuMetrics_t beyond the temperatures and fan of amd_fw::MetricsSensor (section 17 INFO SENSOR).
enum class SmuMetric : uint8_t {
  kGfxclkMhz,      // AverageGfxclkFrequencyPostDs while AverageGfxActivity <= kGfxBusyThreshold (deep sleep counts), else PreDs
  kUclkMhz,        // CurrClock[PPCLK_UCLK]
  kGfxActivity,    // AverageGfxActivity, percent
  kSocketPowerMw,  // AverageSocketPower (watts) x 1000
  kVddgfxMv,       // AvgVoltage[SVI_PLANE_VDD_GFX], millivolts
};
// The activity (percent) at or below which the post-deep-sleep graphics clock is the one reported (status file: a fact of the
// reference's smu_v14_0_2 back end, not of the document).
inline constexpr uint32_t kGfxBusyThreshold = 5;

// Section 17 stable / peak performance states: the graphics clock's peak is DriverReportedClocks.GameClockAc and its standard
// (stable) clock BaseClockAc when they are non-zero and below the GFXCLK table's highest level, else that highest level; the
// memory clock's standard and peak are the UCLK table's highest level.
struct PstateClocks {
  uint32_t gfx_standard_mhz = 0, gfx_peak_mhz = 0, uclk_standard_mhz = 0, uclk_peak_mhz = 0;
};

class AmdNavi4xSmu final : private amd_fw::ISwsmuStartHooks, public IGfxOffSmu {
 public:
  static constexpr uint64_t kMetricsIntervalUs = 1000;   // 6.8 step 4
  static constexpr uint64_t kMode1WaitUs = 1'000'000;    // FirmwarePspSmu 15.9: 1000 ms on MP1 14.0.2
  static constexpr uint64_t kBacoEnterWaitUs = 10'000;   // FirmwarePspSmu 15.8: after EnterBaco, and before ArmD3 ULPS on exit
  static constexpr uint32_t kBacoSequence = 0, kBamacoSequence = 2, kUlpsSequence = 3;   // D3HOTSequence_e (Navi4x.SmuInterface.md)

  AmdNavi4xSmu(AmdNavi4xSmuDevice& device, allocators::IAllocator& allocator, driver::ITimeSource& time)
      : device_(device), allocator_(allocator), time_(time) {}
  ~AmdNavi4xSmu() { release(); }
  AmdNavi4xSmu(const AmdNavi4xSmu&) = delete;
  AmdNavi4xSmu& operator=(const AmdNavi4xSmu&) = delete;

  // Only what the mode-1 reset needs, before anything else is brought up (7.1): the traits and the debug mailbox of `mp1`.
  [[nodiscard]] SmuStep prepare(IpVersion mp1);
  // 7.2 step 5. `thm` is the THM version from the discovery table (THM 14.0.2 has the interrupt thresholds; any other version, or none,
  // leaves them alone). On failure every buffer is given back and `report` names the step.
  [[nodiscard]] SmuStep start(IpVersion mp1, IpVersion thm, const SmuConfig& config, SmuStartReport* report = nullptr);
  // The thermal interrupts off, PrepareMp1ForUnload (FirmwarePspSmu 15.9), the buffers given back.
  void stop();
  // 15.10 on MP1 14.0.2 / 14.0.3: the PMFW keeps its features (nothing sent); the thermal interrupts off; the VRAM buffers are given back
  // (video memory does not survive S3). resume() is start() again with the same inputs (MP1 14 has no quick resume).
  [[nodiscard]] amd_fw::SmuStatus suspend();
  [[nodiscard]] SmuStep resume(SmuStartReport* report = nullptr);

  // 15.4 / 15.9: mode 1 through the debug mailbox (message 2, then 1000 ms during which MMIO is not touched). Needs prepare() or start().
  // `ras_fatal` is ignored on MP1 14 (the RAS bit is defined only for 13.0.0 and 13.0.10).
  [[nodiscard]] amd_fw::SmuStatus mode1_reset(bool ras_fatal);

  // --- 15.4 / FirmwarePspSmu 15.8: BACO for runtime power management
  // Decided by start(): the power-play table's platform cap BACO and, when the back end has FEATURE_BACO, that feature enabled.
  bool baco_usable() const { return baco_usable_; }
  // The sequence entry sends: BAMACO (2) when the table has MACO as well, else BACO (0).
  uint32_t baco_sequence() const { return bamaco_ ? kBamacoSequence : kBacoSequence; }
  // After suspend() (the PMFW keeps its features on MP1 14.0.2 / 14.0.3, 15.10): the mailbox again, then EnterBaco with the sequence and
  // 10 ms, or, with `audio` (the HD-audio function is in use and must see the transition), ArmD3 with the sequence: the PMFW then enters
  // BACO when the PCI device goes to D3. InvalidArgument: running, or already in BACO; NotSupported: BACO not usable.
  [[nodiscard]] amd_fw::SmuStatus enter_baco(bool audio);
  // ExitBaco, then BIOS_SCRATCH_6 and _7 cleared (`bios_scratch0` is the dword index of BIOS_SCRATCH_0); after ArmD3: 10 ms, then ArmD3
  // with ULPS (3). resume() follows. InvalidArgument: not in BACO, or the scratch registers outside the register BAR.
  [[nodiscard]] amd_fw::SmuStatus exit_baco(uint32_t bios_scratch0);
  bool in_baco() const { return baco_ != BacoState::kNone; }

  // --- 15.2 GFXOFF: usable when running with FEATURE_GFXOFF enabled (decided by start()).
  bool gfxoff_supported() const { return running_ && gfxoff_feature_; }
  // IGfxOffSmu: AllowGfxOff (0x28) / DisallowGfxOff (0x29) with argument 0. InvalidArgument when not running, NotSupported without the
  // feature.
  [[nodiscard]] amd_fw::SmuStatus set_gfxoff(bool allow) override;

  bool running() const { return running_; }
  const PowerplayFacts& powerplay() const { return facts_; }
  const amd_fw::SwsmuStartReport& start_report() const { return report_; }
  // The DPM table of `clock`, or nullptr when the clock has no DPM table (its DPM feature is off, or the back end has no such clock).
  const DpmClockTable* dpm_table(amd_fw::swsmu::Clock clock) const;
  amd_fw::AmdFwSmuControl* control() const { return control_ ? control_.get() : nullptr; }

  // 15.7 metrics: a sensor reading (millidegrees C for temperatures, RPM, PWM 0-255) from SMU_METRICS, transferred again when the copy is
  // older than 1 ms or `force`. NotSupported: the sensor is not reported; InvalidArgument: not running.
  [[nodiscard]] amd_fw::SmuStatus sensor(amd_fw::MetricsSensor which, uint32_t* value, bool force = false);
  // The same table read for the readings of the INFO SENSOR query (section 17) that AmdFwMetricsReader does not decode, from the
  // SmuMetrics_t fields of Navi4x.SmuInterface.md (offsets generated into AmdNavi4xSmuTables.hpp). Same refresh and errors as sensor().
  [[nodiscard]] amd_fw::SmuStatus metric(SmuMetric which, uint32_t* value, bool force = false);
  // The stable and peak performance-state clocks (MHz) from the GFXCLK and UCLK DPM tables and the power-play table's
  // DriverReportedClocks (see PstateClocks). NotSupported without both DPM tables; InvalidArgument when not running.
  [[nodiscard]] amd_fw::SmuStatus pstate_clocks(PstateClocks* out) const;
  // GetSmuVersion as the start read it (0 when not running).
  uint32_t firmware_version() const { return running_ ? report_.smu_version : 0; }
  // The edge temperature in millidegrees C, or -1 when there is no reading.
  int32_t temperature_millicelsius();

 private:
  // --- ISwsmuStartHooks
  [[nodiscard]] amd_fw::SmuStatus apu_power_up(amd_fw::AmdFwSmuControl& control) override;
  [[nodiscard]] amd_fw::SmuStatus build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) override;
  [[nodiscard]] bool thermal_range(int32_t* minimum_c, int32_t* shutdown_c) override;

  [[nodiscard]] SmuStep fail(SmuStep step, SmuStartReport& r);
  // SMU_METRICS transferred again when the copy is older than kMetricsIntervalUs or `force`; metrics_lock_ held.
  [[nodiscard]] amd_fw::SmuStatus refresh_metrics(bool force);
  [[nodiscard]] SmuStep build(IpVersion mp1);
  [[nodiscard]] SmuStep read_powerplay(SmuStartReport& r);
  void release();

  AmdNavi4xSmuDevice& device_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  amd_fw::SmuTraits traits_;
  amd_fw::ResolvedMailbox mailbox_layout_, debug_layout_;
  UniquePointer<amd_fw::SwsmuMailbox> mailbox_;
  UniquePointer<amd_fw::AmdFwSmuControl> control_;
  UniquePointer<amd_fw::AmdFwThermal> thermal_;
  UniquePointer<amd_fw::AmdFwSwsmuStart> starter_;
  amd_fw::GpuBuffer driver_table_;
  uint64_t tool_offset_ = 0, tool_address_ = 0;
  bool tool_placed_ = false;
  UniquePointer<ByteBuffer> pptable_;
  UniquePointer<ByteBuffer> metrics_;
  amd_fw::AmdFwMetricsReader metrics_reader_;
  uint64_t metrics_at_us_ = 0;
  bool metrics_valid_ = false;
  kernel::Mutex metrics_lock_;
  PowerplayFacts facts_;
  amd_fw::SwsmuStartReport report_;
  DpmClockTable dpm_[kDpmClocks];
  IpVersion mp1_, thm_;   // as the discovery table gives them (amd_core form)
  SmuConfig config_;
  bool prepared_ = false, running_ = false, thermal_on_ = false;
  enum class BacoState : uint8_t { kNone, kEntered, kArmed };
  BacoState baco_ = BacoState::kNone;
  bool baco_usable_ = false, bamaco_ = false;   // kept across suspend() for enter_baco()
  bool gfxoff_feature_ = false;
};

}  // namespace hardware::amd_navi4x
