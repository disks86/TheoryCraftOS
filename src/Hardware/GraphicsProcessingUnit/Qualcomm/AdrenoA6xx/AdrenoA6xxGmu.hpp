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

// The power side of the A6xx GMU parts (docs/Hardware/Qualcomm/AdrenoA6xx.md 7.1 steps 3-5, 8.2, 9.6, 15.1, 15.6 step 3; the GMU itself is
// AdrenoGmu.md), put together from the AdrenoGmu library for both kinds of GMU the A6xx has:
//
//   - the A630 family (A615, A618, A619, A630; adreno_gmu::PowerControl::LegacyGmu): a raw ITCM image (a630_gmu.bin, a619_gmu.bin), HFI v1
//     (INIT with the debug buffer, FW_VERSION, PERF_TABLE v1, BW_TABLE, TEST), the GX rail raised through the BOOT_SLUMBER request with the
//     top level's GX vote, host-driven SPTPRAC, DCVS through the DCVS OOB; firmware start leaves BOOT_SLUMBER set until hw_init's step 38;
//   - the later parts (A621, A623, A640, A650, A660, A663, A680, A690, Adreno 7c3; PowerControl::Gmu): a block image, HFI v2.
//
//   prepare()     once (7.1 steps 3-5): the GPU table from the GPU node's operating points (speed-bin filtered, at most the 16 levels of
//                 PERF_TABLE), the GMU table (at most 4), ACD kept only when the AOSS took "ACD on", the GX and CX ARC votes and the bandwidth table
//                 from the RPMh command database (generated when the chip lists BCMs and has more than one bandwidth level, else the chip's
//                 fixed table), the GMU buffers in the GMU's own address space, the image read (qcom/<name>, then <name>) and validated
//                 (8.2), its memory requests backed, the HFI queue table in the chip's HFI version, the RSCC / PDC programmed. On failure
//                 nothing stays mapped and prepare() may run again.
//   power_up()    AdrenoGmu.md 7.2 through adreno_gmu::AdrenoGmuPowerCycle: CX, GX, the GMU clocks, secure init once per boot, the boot bandwidth
//                 vote, the AO interrupts, the firmware start, the HFI start, the GMU-to-host interrupts, the remembered frequency, the host
//                 vote dropped where the GMU scales bandwidth, and the system cache slices last (9.6 steps 1-4). A failure is undone by the
//                 library.
//   power_down()  AdrenoGmu.md 15.5: slumber (forced off when the GMU is hung or a handshake fails), the LLC slices deactivated first (9.6
//                 step 5), then the power-down.
//   force_off()   15.6 step 3: AdrenoGmuPowerCycle::recover (SQE halt while GX is on, the stop with the GX bus halt, CX forced off and its
//                 collapse awaited through IAdrenoGmuDomains; Unsupported without one, never faked).
//   poll_fault()  the GMU watchdog bite and the CM3 fault (AdrenoGmu.md 14) found by the line routines or, with the lines not attached, read
//                 here: the GMU is hung, the device recovers.
//
// The two GMU lines are the GMU node's `hfi` and `gmu` interrupts. The library's sequences switch them through IAdrenoGmuLines: enabling attaches
// the routine to the platform's line, disabling detaches it (both masks are all-ones then, so the hardware raises nothing). A node without the
// lines, or a platform that refuses them, is polled.
//
// Not locked: the device core calls prepare, power_up, power_down, force_off, poll_fault and set_frequency under its own lock; the line routines
// only touch GMU interrupt registers and atomics (adreno_gmu::AdrenoGmuInterrupts) and call the fault notification.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a6xx {

// The GMU node's interrupt names (AdrenoGmu.md 4.1) and the GPU node's interconnect path.
inline constexpr StringView kGmuHfiLine = "hfi";
inline constexpr StringView kGmuAoLine = "gmu";
inline constexpr StringView kGpuInterconnect = "gfx-mem";
// The PERF_TABLE message carries 16 GX and 4 CX levels (AdrenoGmu.md 10.5, forms V1 and V2): the tables are built no larger.
inline constexpr uint32_t kGmuPerfGpuLevels = 16;
inline constexpr uint32_t kGmuPerfGmuLevels = 4;

// What the SoC gives the GMU. The required services have no provider in DriverServices yet (status file, R5 and R6): until they exist the
// instance stops before prepare() (registration "GMU parts").
struct GmuPowerConfig {
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;     // bound to the GPU block, the `gmu` window, the RSCC and PDC, and `cx_mem` when mapped
  ChipInfo chip;                                       // a GMU part (chip.gmu->power LegacyGmu or Gmu)
  driver::ITimeSource* time = nullptr;
  adreno_gmu::GmuPlatform platform;                    // resources, the GMU node (clocks, `cx`, `gx`), the GPU node, the interconnect, domains
  ArrayView<const adreno_gmu::OperatingPoint> gpu_points;   // the GPU node's OPP table
  ArrayView<const adreno_gmu::OperatingPoint> gmu_points;   // the GMU node's OPP table
  uint32_t supported_hw = 0;                           // the speed bin's opp-supported-hw mask; 0: no filtering
  bool mmu500 = true;                                  // the GPU's SMMU is an MMU-500 (9.6 steps 2 and 4)
  driver::IFirmwareSource* firmware = nullptr;         // required: the GMU image
  allocators::IAllocator* allocator = nullptr;         // required: holds the image file
  adreno_gmu::IAdrenoGmuMemory* gmu_memory = nullptr;  // required: the GMU's IOMMU stream
  adreno_gmu::IAdrenoGmuCommandDb* command_db = nullptr;   // required: ARC and BCM votes, RSC addresses
  adreno_gmu::IAdrenoGmuAoss* aoss = nullptr;          // optional: without it ACD stays off
  adreno_gmu::IAdrenoGmuLlcc* llcc = nullptr;          // optional: without it no system cache slice is used (9.6)
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr; // optional: the secure init of AdrenoGmu.md 7.2 step 3
  driver::IInterruptLines* interrupts = nullptr;       // optional: the GMU lines are then polled
  bool complete() const {
    return map && chip.entry && chip.gmu && time && platform.complete() && firmware && allocator && gmu_memory && command_db &&
           (chip.gmu->power == adreno_gmu::PowerControl::LegacyGmu || chip.gmu->power == adreno_gmu::PowerControl::Gmu);
  }
};

enum class GmuPrepareError : uint8_t {
  None,
  Config,           // a required part of the configuration is missing, the part has no GMU firmware, or prepare() already succeeded
  GpuTable,         // the GPU operating points left fewer than one usable level after the speed-bin filter
  GmuTable,         // the GMU operating points left no usable level
  Votes,            // a rail the chip needs is missing from cmd-db, or a level is above its highest corner (`votes`)
  BandwidthTable,   // the BCMs or the fixed table's resources are missing from cmd-db, or the chip has no fixed table (`votes`)
  Buffers,          // the GMU buffers could not be mapped (`buffers`)
  NoFirmware,       // the GMU image is not installed
  BadFirmware,      // the GMU image did not validate (`image`)
  FirmwareMemory,   // the memory the image asks for could not be backed (`buffers`)
  HfiQueues,        // the HFI buffer is too small for the queue table
  Rpmh,             // the RSCC / PDC programming failed (`rpmh`)
};
const char* gmu_prepare_error_name(GmuPrepareError error);

struct GmuPrepareReport {
  GmuPrepareError error = GmuPrepareError::Config;
  adreno_gmu::VoteStatus votes = adreno_gmu::VoteStatus::Ok;
  adreno_gmu::AdrenoGmuBuffers::Status buffers = adreno_gmu::AdrenoGmuBuffers::Status::Ok;
  adreno_gmu::GmuImageStatus image = adreno_gmu::GmuImageStatus::Ok;
  adreno_gmu::RpmhStatus rpmh = adreno_gmu::RpmhStatus::Ok;
  adreno_gmu::AossAcdStatus acd = adreno_gmu::AossAcdStatus::Ok;
  bool acd_enabled = false;           // a level has an ACD level and the AOSS was told
  bool acd_dropped = false;           // a level has an ACD level but the AOSS was not told: ACD stays off
  bool generated_bandwidth = false;   // the GMU scales bandwidth with the generated table
  bool ok() const { return error == GmuPrepareError::None; }
};

enum class GmuPowerFailure : uint8_t {
  None,
  NotPrepared,   // power_up() before a successful prepare()
  Resume,        // AdrenoGmu.md 7.2 failed and was undone (last_resume() says where)
};
const char* gmu_power_failure_name(GmuPowerFailure failure);

class AdrenoA6xxGmuPower final : public IAdrenoA6xxPower, private adreno_gmu::IAdrenoGmuLines {
 public:
  explicit AdrenoA6xxGmuPower(const GmuPowerConfig& config);
  AdrenoA6xxGmuPower(const AdrenoA6xxGmuPower&) = delete;
  AdrenoA6xxGmuPower& operator=(const AdrenoA6xxGmuPower&) = delete;
  ~AdrenoA6xxGmuPower();

  [[nodiscard]] GmuPrepareReport prepare();
  bool prepared() const { return prepared_; }
  // Undoes prepare() while powered down: the GMU buffers unmapped, the image and the tables dropped. False while powered.
  [[nodiscard]] bool unprepare();

  // Set before the first power_up(): called from the line routines when the GMU faulted (any context).
  void set_fault_notify(void (*notify)(void*), void* context) {
    notify_ = notify;
    notify_context_ = context;
  }

  // IAdrenoA6xxPower. power_up() on a powered GPU changes nothing and succeeds.
  [[nodiscard]] bool power_up() override;
  void power_down() override;
  void force_off() override;
  [[nodiscard]] bool poll_fault() override;
  bool boot_slumber_held() const override { return boot_slumber_held_; }
  void gpu_initialized() override;

  // Section 15.3 / AdrenoGmu.md 15.3: the GPU level for `hz` (a frequency the table does not have selects the top level). While powered down
  // the level is only remembered and sent at the next power-up.
  [[nodiscard]] adreno_gmu::DcvsStatus set_frequency(uint64_t hz);
  uint64_t current_hz() const { return dcvs_.current_hz(); }

  // The OOB requests of the GMU (hw_init's GPU_SET vote, 15.1).
  adreno_gmu::AdrenoGmuOob& oob() { return oob_; }

  // The two line routines (context: this object).
  static bool hfi_routine(void* context);
  static bool ao_routine(void* context);

  bool powered() const { return powered_; }
  bool gmu_hung() const { return gmu_hung_; }
  GmuPowerFailure last_failure() const { return failure_; }
  const adreno_gmu::ResumeReport& last_resume() const { return resume_; }
  const adreno_gmu::SlumberReport& last_slumber() const { return slumber_; }
  const adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport& last_recovery() const { return recovery_; }
  // The CX collapse of the last force_off(): Ok, Timeout, or Unsupported without a domain provider.
  driver::ResourceStatus last_collapse() const { return collapse_; }
  uint32_t power_ups() const { return ups_; }
  uint32_t faults() const { return faults_; }
  uint32_t suspends() const { return cycle_.suspends(); }
  bool hfi_line_attached() const { return hfi_attached_; }
  bool ao_line_attached() const { return ao_attached_; }

  const adreno_gmu::FrequencyTable& gpu_table() const { return gpu_table_; }
  const adreno_gmu::FrequencyTable& gmu_table() const { return gmu_table_; }
  const adreno_gmu::BandwidthLevels& bandwidth_levels() const { return levels_; }
  const adreno_gmu::BandwidthTable& bandwidth_table() const { return bandwidth_; }
  ArrayView<const uint32_t> gx_votes() const { return ArrayView<const uint32_t>(gx_votes_, gpu_table_.count); }
  ArrayView<const uint32_t> cx_votes() const { return ArrayView<const uint32_t>(cx_votes_, gmu_table_.count); }
  const adreno_gmu::AdrenoGmuBuffers& buffers() const { return buffers_; }
  const adreno_gmu::AdrenoGmuHfiQueues& queues() const { return queues_; }
  const adreno_gmu::AdrenoGmuImage& image() const { return image_; }
  const adreno_gmu::AdrenoGmuInterrupts& interrupts() const { return interrupts_; }
  const adreno_gmu::AdrenoGmuLlc& llc() const { return llc_; }
  bool legacy() const { return power_ == adreno_gmu::PowerControl::LegacyGmu; }

 private:
  // adreno_gmu::IAdrenoGmuLines: attaches (enable) or detaches (disable) the line's routine.
  void set_enabled(adreno_gmu::GmuLine line, bool enabled) override;
  const driver::PlatformInterrupt* line_named(StringView name) const;
  [[nodiscard]] GmuPrepareError prepare_tables(GmuPrepareReport& report);
  [[nodiscard]] GmuPrepareError prepare_memory(GmuPrepareReport& report);
  uint32_t current_peak_kbps() const;
  void reset_prepare();
  void take_line_faults();

  GmuPowerConfig config_;
  adreno_gmu::PowerControl power_;
  adreno_gmu::IdleLevel idle_ = adreno_gmu::IdleLevel::Active;

  adreno_gmu::FrequencyTable gpu_table_{}, gmu_table_{};
  adreno_gmu::BandwidthLevels levels_{};
  adreno_gmu::BandwidthTable bandwidth_{};
  uint32_t gx_votes_[kGmuPerfGpuLevels] = {};
  uint32_t cx_votes_[kGmuPerfGmuLevels] = {};
  bool gmu_scales_bandwidth_ = false;

  ByteBuffer file_;
  adreno_gmu::AdrenoGmuImage image_;
  adreno_gmu::AdrenoGmuBuffers buffers_;
  adreno_gmu::AdrenoGmuHfiQueues queues_;
  adreno_gmu::AdrenoGmuHfiChannel channel_;
  adreno_gmu::AdrenoGmuOob oob_;
  adreno_gmu::AdrenoGmuRpmh rpmh_;
  adreno_gmu::AdrenoGmuInterrupts interrupts_;
  adreno_gmu::AdrenoGmuLlc llc_;
  adreno_gmu::AdrenoGmuDcvs dcvs_;
  adreno_gmu::AdrenoGmuPowerCycle cycle_;

  void (*notify_)(void*) = nullptr;
  void* notify_context_ = nullptr;
  GmuPowerFailure failure_ = GmuPowerFailure::None;
  adreno_gmu::ResumeReport resume_{};
  adreno_gmu::SlumberReport slumber_{};
  adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport recovery_{};
  driver::ResourceStatus collapse_ = driver::ResourceStatus::Ok;
  uint32_t ups_ = 0, faults_ = 0;
  bool prepared_ = false, powered_ = false, gmu_hung_ = false, hung_reported_ = false;
  bool boot_slumber_held_ = false, initialized_ = false;
  bool hfi_attached_ = false, ao_attached_ = false;
};

}  // namespace hardware::adreno_a6xx
