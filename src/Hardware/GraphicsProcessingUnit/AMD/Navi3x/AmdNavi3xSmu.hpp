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

// The SMU of a GC 11 part (Navi3x.md 7.1 step 5, 15.2, 15.4; FirmwarePspSmu.md 6.5 to 6.8, 7.3, 14.2, 15.6, 15.9, 15.10), over
// FirmwarePspSmu's swsmu layer:
//
//   - the back ends of Navi 3x: MP1 13.0.0 / 13.0.10 (Navi 31, 32) and 13.0.7 (Navi 33) on the discrete chips; 13.0.4 / 13.0.11
//     (Phoenix, Hawk Point), 14.0.0 / 14.0.1 / 14.0.4 / 14.0.5 (Strix, Strix Halo, Krackan) and 15.0.0 / 15.0.5 / 15.0.9 (GC 11.7) on the
//     APUs (amd_fw::smu_traits);
//   - the power-play table of the discrete chips: the combined table read from the PMFW (TABLE_COMBO_PPTABLE, 0x4000 bytes, FirmwarePspSmu
//     6.8), its PPTable_t taken out (`parse_powerplay`), the VBIOS board table laid over it when the caller has one, and uploaded by the
//     swsmu start (7.3 step 6); the platform caps (AC/DC by GPIO, BACO, MACO) and the software shutdown temperature from the table's header;
//   - the bring-up of 7.3 (AmdFwSwsmuStart) with the hooks of this family: the APU power-up of VCN, JPEG, UMSCH and the Strix Halo MALL
//     (step 4), the DPM tables of every clock whose DPM feature runs (step 12), the thermal range (0 to the software shutdown temperature,
//     14.2) and the firmware's PCIe table capped to the slot (step 9);
//   - suspend and resume (15.10), the MP1 notices before unload / reset (15.9), GFXOFF (15.6), the MP1 events (14.2);
//   - the whole-chip and GFX-only resets of 15.4 through AmdNavi3xReset over FirmwarePspSmu's AmdFwSmuPower (`reset`).
//
// AmdFwSmuPower.hpp cannot be included beside AmdFwPsp.hpp (integration request R5): only AmdNavi3xSmu.cpp includes it.
//
// Threads: prepare(), start(), resume(), suspend(), stop() and reset() run one at a time (device start, stop, power transitions and
// recovery). The mailbox serialises the messages of the other calls (set_gfxoff, handle_mp1_event) itself.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmuStart.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xReset.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

// --- the combined power-play table of MP1 13.0.0 / 13.0.7 / 13.0.10 ------------------------------------------------------------------
inline constexpr uint32_t kComboPptableBytes = 0x4000;   // MP0_MP1_DATA_REGION_SIZE_COMBOPPTABLE (FirmwarePspSmu 6.8)
inline constexpr uint32_t kComboPptableTable = 1;        // TABLE_COMBO_PPTABLE (FirmwarePspSmu.TablesSmu13.md, 13.0.0 and 13.0.7)
inline constexpr uint8_t kPowerplayFormatRevision = 15;  // SMU_13_0_0_TABLE_FORMAT_REVISION / SMU_13_0_7's
inline constexpr uint32_t kPlatformCapHardwareDc = 0x4, kPlatformCapBaco = 0x8, kPlatformCapMaco = 0x10;
// The header fields of smu_13_0_0_powerplay_table / smu_13_0_7_powerplay_table (packed; looked up, status file "Open gaps").
inline constexpr uint32_t kPowerplayHeaderBytes = 31;
inline constexpr uint32_t kPowerplayTableSizeOffset = 6, kPowerplayCapsOffset = 18, kPowerplayShutdownOffset = 29;
// atom_common_table_header in front of the VBIOS smc_dpm_info table that carries the board table.
inline constexpr uint32_t kAtomTableHeaderBytes = 4;

enum class PowerplayError : uint8_t {
  kNone,
  kTruncated,      // shorter than the header, or the header's structure size runs past the combined table
  kBadRevision,    // not format revision 15
  kBadOffset,      // the table size (the offset of the PPTable_t) leaves no room for a whole PPTable_t
  kBadBoardTable,  // the VBIOS smc_dpm_info table is shorter than its header plus a BoardTable_t
};
const char* powerplay_error_name(PowerplayError error);

struct PowerplayFacts {
  uint16_t structure_size = 0;
  uint8_t format_revision = 0, content_revision = 0, table_revision = 0;
  uint16_t pptable_offset = 0;    // table_size: "the offset to smc_pptable including header size"
  uint32_t platform_caps = 0;
  uint16_t shutdown_c = 0;        // software_shutdown_temp
  bool acdc_by_gpio = false;      // HARDWAREDC
  bool baco = false;              // BACO
  bool bamaco = false;            // MACO with BACO: BACO entry uses the BAMACO sequence
};

// Reads the combined table `combo` and copies its PPTable_t into `pptable` (exactly the back end's PPTable_t size). Nothing is written to
// `pptable` on failure.
[[nodiscard]] PowerplayError parse_powerplay(ConstByteView combo, PowerplayFacts* facts, ByteView pptable);
// Lays the BoardTable_t of the VBIOS smc_dpm_info table `smc_dpm_info` (header included) over the one of `pptable` at `board_offset`
// (`board_bytes` long).
[[nodiscard]] PowerplayError apply_board_table(ConstByteView smc_dpm_info, uint32_t board_offset, uint32_t board_bytes, ByteView pptable);

// --- the SMU --------------------------------------------------------------------------------------------------------------------------
enum class SmuStep : uint8_t {
  kNone,
  kConfig,        // an MP1 version this family does not have, no FirmwarePspSmu traits or tables for it, or no MP1 segment
  kOutOfMemory,   // the driver or tool table, the power-play copy, the objects
  kNotRunning,    // MP1 FIRMWARE_FLAGS.INTERRUPTS_ENABLED is 0: no PMFW
  kTableAddress,  // SetDriverDramAddrHigh / Low refused
  kPowerplay,     // the combined table: the transfer (smu) or its contents (powerplay)
  kStart,         // FirmwarePspSmu 7.3 steps 2 to 12 (smu, start.failed_step)
  kNotReady,      // start while running, resume while not suspended, a call that needs prepare()
};
const char* smu_step_name(SmuStep step);

struct SmuReport {
  SmuStep step = SmuStep::kNone;
  amd_fw::SmuStatus smu = amd_fw::SmuStatus::Ok;
  PowerplayError powerplay = PowerplayError::kNone;
  amd_fw::SwsmuStartReport start;
};

inline constexpr uint32_t kMaxMmInstances = 2;   // VCN / JPEG instances of a GC 11 part (Navi 31 and Strix Halo have two VCNs)

struct SmuConfig {
  bool psp_loaded = true;          // the PSP loaded the firmware (EnableGfxImu waits for its answer)
  bool gfxoff = true;              // EnableGfxImu argument 1 (APUs)
  bool display_driver = true;      // else DALNotPresent
  bool wbrf = false;               // EnableUCLKShadow; refused (kConfig): the WIFIBAND table it needs is not in the companion
  uint64_t allowed_features = ~uint64_t{0};
  // The VBIOS smc_dpm_info data table (its header and BoardTable_t), laid over the power-play table's board table on the discrete chips;
  // empty: the PMFW's own board table is uploaded unchanged.
  ConstByteView smc_dpm_info;
  // The slot's PCIe limit (7.3 step 9) in the encoding of OverridePcieParameters; generation 0xFF: not known (no override is sent).
  amd_fw::PcieLevel pcie_cap{0xFF, 0xFF};
  bool pcie_dpm = true;            // ppfeature PCIe DPM
  // APU power-up (7.3 step 4): the VCN / JPEG instances of the discovery table and their harvest masks.
  uint8_t vcn_instances = 0, vcn_harvest = 0;
  uint8_t jpeg_instances = 0, jpeg_harvest = 0;
  // 15.8 / 15.9: the MMIO dword index of BIOS_SCRATCH_0 (cleared bits 6 and 7 after a BACO exit); 0: not known (BACO refused).
  uint32_t bios_scratch0_dword = 0;
};

inline constexpr uint32_t kDpmClocks = 7;      // GFXCLK, SOCCLK, UCLK, FCLK, VCLK, DCLK, DCEFCLK
inline constexpr uint32_t kMaxDpmLevels = 16;  // NUM_GFXCLK_DPM_LEVELS of the 13.0.0 / 13.0.7 interface, the largest

// The DPM levels of one clock (FirmwarePspSmu 7.3 step 12), in MHz. A fine-grained clock reports its two ends.
struct DpmClockTable {
  amd_fw::swsmu::Clock clock = amd_fw::swsmu::Clock::Count;
  uint32_t count = 0;
  bool fine_grained = false;
  uint32_t mhz[kMaxDpmLevels] = {};
};

class AmdNavi3xSmu final : private amd_fw::ISwsmuStartHooks {
 public:
  static constexpr uint64_t kToolTableBytes = 0x19000;   // SMU13 / SMU14 / SMU15_TOOL_SIZE (FirmwarePspSmu 6.8)

  AmdNavi3xSmu(amd_fw::IAmdFwDevice& device, driver::ITimeSource& time, allocators::IAllocator& allocator)
      : device_(device), time_(time), allocator_(allocator) {}
  ~AmdNavi3xSmu();
  AmdNavi3xSmu(const AmdNavi3xSmu&) = delete;
  AmdNavi3xSmu& operator=(const AmdNavi3xSmu&) = delete;

  // Whether `mp1` is the SMU of a GC 11 part this unit drives.
  static bool supported_mp1(IpVersion mp1);

  // Only what a reset needs before anything else is brought up (7.2 step 6): the traits, the mailbox and the debug mailbox of `mp1`.
  [[nodiscard]] SmuStep prepare(IpVersion mp1, bool apu);
  // 7.3 for this chip. `thm` is the THM version of the discovery table (absent: no thermal interrupts). On failure every buffer is
  // given back and `report` names the step.
  [[nodiscard]] SmuStep start(IpVersion mp1, IpVersion thm, bool apu, const SmuConfig& config, SmuReport* report = nullptr);
  // 15.10 (system suspend): the plan of amd_fw::suspend_plan (the PMFW keeps its features on 13.0.0 / 13.0.7 / 13.0.10; elsewhere
  // DisableAllSmuFeatures where the back end has it), the thermal and MP1 interrupts off. The buffers are kept for resume().
  [[nodiscard]] amd_fw::SmuStatus suspend();
  // 7.3 again with the inputs of start() (MP1 13 to 15 have no quick resume); the power-play table is uploaded from the kept copy.
  [[nodiscard]] SmuStep resume(SmuReport* report = nullptr);
  // The interrupts off, PrepareMp1ForUnload (15.9) where the back end has it, every buffer given back. Safe to call more than once.
  void stop();

  // 15.4 through AmdNavi3xReset over the SMU (no PSP fallback: MP0 13 and 14 have no MODE1_RST). Needs prepare() or start(); after a
  // mode-1 or BACO reset the SMU is no longer running (start() again), and the mailbox is told the firmware was reloaded.
  [[nodiscard]] ResetStatus reset(amd_core::ResetMethod method, bool ras, amd_core::AmdCoreMmio& mmio, IResetHost& host,
                                  uint32_t memsize_word, ResetReport* report = nullptr);
  // 15.9: PrepareMp1ForReset (before a reset the recovery ladder starts). NotSupported where the back end has no such message.
  [[nodiscard]] amd_fw::SmuStatus prepare_for_reset();

  // 15.6: AllowGfxOff / DisallowGfxOff. NotSupported where GFXOFF is not driven by messages on this MP1 version.
  [[nodiscard]] amd_fw::SmuStatus set_gfxoff(bool allow);
  // 14.2: an acknowledged MP1 software interrupt's context (ReenableAcDcInterrupt, the fan-abnormal threshold).
  [[nodiscard]] amd_fw::SmuStatus handle_mp1_event(uint32_t context_id);

  bool prepared() const { return prepared_; }
  bool running() const { return running_; }
  bool apu() const { return apu_; }
  const amd_fw::SmuTraits& traits() const { return traits_; }
  const PowerplayFacts& powerplay() const { return facts_; }
  const amd_fw::SwsmuStartReport& start_report() const { return report_; }
  const amd_fw::GpuBuffer& driver_table() const { return driver_table_; }
  ConstByteView pptable() const { return pptable_ ? pptable_->view() : ConstByteView(); }
  // The DPM table of `clock`, or nullptr when the clock has none (its DPM feature is off, or the back end has no such clock).
  const DpmClockTable* dpm_table(amd_fw::swsmu::Clock clock) const;
  // BACO is usable (15.8): the platform cap and, the back end having FEATURE_BACO, that feature enabled.
  bool baco_usable() const { return baco_usable_; }
  amd_fw::AmdFwSmuControl* control() { return control_ ? control_.get() : nullptr; }
  uint32_t firmware_version() const { return running_ ? report_.smu_version : 0; }
  // The bytes of the back end's metrics table (SMU_METRICS, FirmwarePspSmu 6.8); 0 before prepare() or where the companions give no
  // fixed-size metrics table.
  uint32_t metrics_bytes() const;
  // 6.8 step 4: the metrics table copied into `out` (exactly metrics_bytes()), through the driver table, at most once per millisecond
  // unless `force` (a younger copy is left in `out` as it is: the caller keeps one copy). InvalidArgument while the SMU does not run or for
  // a wrong size; the mailbox's status otherwise.
  [[nodiscard]] amd_fw::SmuStatus read_metrics(ByteView out, bool force = false);

 private:
  // --- ISwsmuStartHooks
  [[nodiscard]] amd_fw::SmuStatus apu_power_up(amd_fw::AmdFwSmuControl& control) override;
  [[nodiscard]] amd_fw::SmuStatus build_dpm_tables(amd_fw::AmdFwSmuControl& control, uint64_t enabled_features) override;
  [[nodiscard]] bool thermal_range(int32_t* minimum_c, int32_t* shutdown_c) override;

  [[nodiscard]] SmuStep fail(SmuStep step, SmuReport& r);
  [[nodiscard]] SmuStep run_start(SmuReport& r);
  [[nodiscard]] SmuStep read_powerplay(SmuReport& r);
  [[nodiscard]] amd_fw::SmuStatus send_if_present(amd_fw::swsmu::Message message, uint32_t argument);
  bool has(amd_fw::swsmu::Message message) const;
  void interrupts_off();
  void release_run();   // the run's buffers and objects; the mailbox and control stay
  void release();

  amd_fw::IAmdFwDevice& device_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  amd_fw::SmuTraits traits_;
  amd_fw::ResolvedMailbox mailbox_layout_, debug_layout_;
  bool has_debug_ = false;
  UniquePointer<amd_fw::SwsmuMailbox> mailbox_;
  UniquePointer<amd_fw::AmdFwSmuControl> control_;
  UniquePointer<amd_fw::AmdFwThermal> thermal_;
  UniquePointer<amd_fw::AmdFwMp1Interrupt> mp1_interrupt_;
  UniquePointer<amd_fw::AmdFwSwsmuStart> starter_;
  amd_fw::GpuBuffer driver_table_, tool_table_;
  UniquePointer<ByteBuffer> pptable_;
  amd_fw::PcieLevel pcie_levels_[3] = {};   // NUM_LINK_LEVELS of the 13.0.0 / 13.0.7 interface
  uint32_t pcie_level_count_ = 0;
  PowerplayFacts facts_;
  amd_fw::SwsmuStartReport report_;
  DpmClockTable dpm_[kDpmClocks];
  IpVersion mp1_, thm_;
  SmuConfig config_;
  amd_fw::SmuMetricsCache metrics_cache_{time_};
  bool apu_ = false, prepared_ = false, running_ = false, suspended_ = false, thermal_on_ = false, baco_usable_ = false;
};

}  // namespace hardware::amd_navi3x
