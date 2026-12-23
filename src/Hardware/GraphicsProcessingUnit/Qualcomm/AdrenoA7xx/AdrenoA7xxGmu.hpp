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

// The GMU side of an Adreno A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 7.1, 7.2, 8.2, 14.4, 15.2, 15.4, 15.7, 15.9 and 15.11), put
// together from the AdrenoGmu library:
//
//   probe()        once (7.1 steps 3-6): the GPU and GMU frequency tables from the operating points (speed-bin filtered), the bandwidth
//                  levels, the GX and CX ARC votes and the bandwidth table from the RPMh command database (generated when the chip has BCMs and
//                  more than one bandwidth level, else the chip's fixed table), the ACD levels (kept only when the AOSS took the "ACD on"
//                  message), the GMU buffers in the GMU's own address space, the GMU image read, validated and its memory requests backed (8.2),
//                  the HFI queue table, and the RSCC / PDC programming (15.11). The current performance level starts at the top entry.
//                  The A702 (GMU wrapper) only builds its GPU table: it has no GMU firmware.
//   power_up()     section 7.2 through adreno_gmu::AdrenoGmuPowerCycle (A750 secure init and the software fuse included); the A702 through
//                  AdrenoGmuWrapperPower (the OPP, GX, the clocks).
//   power_down()   section 15.7 steps 1-9 (slumber, forced off when the GMU is hung or a step fails, then the power-down); the A702's power-down.
//   recover()      the GMU half of section 15.9 (SQE halt, forced off, CX collapse); the A702's bus halt and reset pulse.
//   set_frequency  section 15.4 (GX_BW_PERF_VOTE, the A750 AB vote, the host vote where the GMU does not scale bandwidth); while powered down the
//                  level is only remembered. The A702 sets the OPP directly.
//   hold_gx()      section 15.2: OOB GPU_SET around host GX access, release_gx() clears it.
//   on_gmu_line(), on_hfi_line()   section 14.4: the fast routines of the two GMU interrupt lines (only while the sequences have the line enabled).
//
// Not locked: the device instance serializes every call except the two fast routines, which only touch GMU registers and atomics. The objects
// handed to probe() (map, memory, command database, ...) must outlive this one; the GMU buffers are unmapped from `gmu_memory` by its destructor.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuMessages.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuSecureWorld.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::adreno_a7xx {

// The two GMU lines as the library's sequences switch them. The line stays attached; while "disabled" its fast routine answers false (the
// sources are masked in the GMU at the same time, so the line is quiet).
class AdrenoA7xxGmuLines final : public adreno_gmu::IAdrenoGmuLines {
 public:
  void set_enabled(adreno_gmu::GmuLine line, bool enabled) override {
    __atomic_store_n(&enabled_[index(line)], enabled, __ATOMIC_RELEASE);
  }
  bool enabled(adreno_gmu::GmuLine line) const { return __atomic_load_n(&enabled_[index(line)], __ATOMIC_ACQUIRE); }

 private:
  static uint32_t index(adreno_gmu::GmuLine line) { return line == adreno_gmu::GmuLine::Gmu ? 0u : 1u; }
  bool enabled_[2] = {false, false};
};

// The GMU log buffer size (Linux's 16 KiB, section 9.3).
inline constexpr uint32_t kGmuLogBytes = adreno_gmu::AdrenoGmuBuffers::kLinuxLogBytes;
// The DTCM byte offset of the HFI version word (CM3_DTCM_START + 0xffc dwords, AdrenoGmu.md section 7.4 step 12).
inline constexpr uint32_t kDtcmHfiVersionOffset = 0xffc * 4;

struct GmuProbeInput {
  const ChipConfig* chip = nullptr;
  const adreno_gmu::ChipInfo* gmu_chip = nullptr;
  const BoardResources* board = nullptr;
  uint32_t supported_hw = 0;                         // the speed bin's OPP mask (SpeedBinResult::supported_hw); 0: no filtering
  adreno_gmu::AdrenoGmuRegisterMap* map = nullptr;   // bound to the windows of section 4.1
  driver::ITimeSource* time = nullptr;
  driver::IResourceControl* resources = nullptr;
  const driver::PlatformDevice* gpu_device = nullptr;
  // GMU chips (every chip but the A702).
  driver::IFirmwareSource* firmware = nullptr;
  adreno_gmu::IAdrenoGmuMemory* gmu_memory = nullptr;
  adreno_gmu::IAdrenoGmuCommandDb* command_db = nullptr;
  // Optional: without them ACD stays off, no LLC slice is used, the secure init writes the software fuse itself (section 7.2), and the CX
  // collapse of a recovery is reported as Unsupported.
  adreno_gmu::IAdrenoGmuAoss* aoss = nullptr;
  adreno_gmu::IAdrenoGmuLlcc* llcc = nullptr;
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;
  adreno_gmu::IAdrenoGmuDomains* domains = nullptr;
};

enum class GmuProbeError : uint8_t {
  None,
  Input,            // a required pointer is missing, the chip and its AdrenoGmu entry disagree, or probe() ran before
  NoInterconnect,   // a GMU chip whose GPU node names no `interconnects` path (the boot needs a DDR vote, 7.2 step 3)
  NoCommandDb,      // a GMU chip without the RPMh command database (the votes cannot be built)
  GpuTable,         // the GPU OPPs left no usable level after the speed-bin filter
  GmuTable,         // the GMU OPPs left no usable level
  Votes,            // a rail the chip needs is missing from cmd-db, or a level is above its highest corner (`votes`)
  BandwidthTable,   // the BCMs or CN0 are missing from cmd-db, too many levels (`votes`), or the chip has no fixed table
  A722Bandwidth,    // A722 with one bandwidth level: its only fallback uses sdm845 cmd-db addresses that are wrong on that SoC (15.4)
  Buffers,          // the GMU buffers could not be mapped (`buffers`)
  NoFirmware,       // the GMU image is not installed
  BadFirmware,      // the GMU image did not validate (`image`)
  FirmwareMemory,   // the memory the image asks for could not be backed (`buffers`)
  HfiQueues,        // the HFI buffer is too small for the queue table
  Rpmh,             // the RSCC / PDC programming failed (`rpmh`)
};
const char* gmu_probe_error_name(GmuProbeError error);

struct GmuProbeReport {
  GmuProbeError error = GmuProbeError::Input;
  adreno_gmu::VoteStatus votes = adreno_gmu::VoteStatus::Ok;
  adreno_gmu::AdrenoGmuBuffers::Status buffers = adreno_gmu::AdrenoGmuBuffers::Status::Ok;
  adreno_gmu::GmuImageStatus image = adreno_gmu::GmuImageStatus::Ok;
  adreno_gmu::RpmhStatus rpmh = adreno_gmu::RpmhStatus::Ok;
  adreno_gmu::AossAcdStatus acd = adreno_gmu::AossAcdStatus::Ok;
  bool acd_enabled = false;           // some level has an ACD level and the AOSS was told
  bool acd_dropped = false;           // some level has an ACD level, but the AOSS was not told: ACD stays off
  bool generated_bandwidth = false;   // the GMU scales bandwidth with the generated table
  bool ok() const { return error == GmuProbeError::None; }
};

enum class GmuPowerError : uint8_t {
  None,
  NotProbed,     // probe() did not succeed
  AlreadyOn,
  Resume,        // section 7.2 failed and was undone (`resume` says where)
  Wrapper,       // the A702's power-up failed and was undone (`wrapper`)
};
const char* gmu_power_error_name(GmuPowerError error);

struct GmuPowerUpReport {
  GmuPowerError error = GmuPowerError::NotProbed;
  adreno_gmu::ResumeReport resume{};
  adreno_gmu::AdrenoGmuWrapperPower::Report wrapper{};
  bool ok() const { return error == GmuPowerError::None; }
};

struct GmuPowerDownReport {
  bool was_on = false;
  adreno_gmu::SlumberReport slumber{};                  // GMU chips
  adreno_gmu::AdrenoGmuWrapperPower::Report wrapper{};  // A702
};

struct GmuRecoveryReport {
  bool was_on = false;
  bool gmu_hung = false;                                       // the GMU was forced off (a watchdog, CM3 fault, failed handshake)
  adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport gmu{};       // GMU chips
  adreno_gmu::HaltReport wrapper_reset{};                      // A702: the bus halt before the reset pulse
  adreno_gmu::AdrenoGmuWrapperPower::Report wrapper{};         // A702: the power-down after it
};

// Section 15.2 for a host GX access.
enum class GxAccess : uint8_t {
  Held,          // GX stays on until release_gx()
  NotPowered,    // the GPU is powered down: GX registers read 0 and drop writes
  Timeout,       // the GMU did not acknowledge GPU_SET within 10 ms: the GMU is marked hung
};

class AdrenoA7xxGmu {
 public:
  explicit AdrenoA7xxGmu(allocators::IAllocator& allocator);  // for the GMU image file
  AdrenoA7xxGmu(const AdrenoA7xxGmu&) = delete;
  AdrenoA7xxGmu& operator=(const AdrenoA7xxGmu&) = delete;

  // Once per device. On failure nothing stays mapped and probe() may be called again with corrected input.
  [[nodiscard]] GmuProbeReport probe(const GmuProbeInput& input);
  bool probed() const { return probed_; }
  // Undoes probe() (powered down only): the GMU buffers unmapped, the image and the tables dropped, so probe() may run again. False while powered.
  [[nodiscard]] bool unprobe();

  [[nodiscard]] GmuPowerUpReport power_up();
  // `gpu_initialized`: section 7.3 ran since the last power-up (else the dummy GPU_SET handshake of 15.7 step 3 is made). `gpu_hung`: halt the GX
  // side of the bus too. Does nothing when powered down.
  GmuPowerDownReport power_down(bool gpu_initialized, bool gpu_hung);
  // Section 15.9 steps 1-4 (the caller powers up again for step 5). Uses the hung state the interrupts and handshakes gathered.
  GmuRecoveryReport recover();
  bool powered() const { return powered_; }

  [[nodiscard]] adreno_gmu::DcvsStatus set_frequency(uint64_t hz);
  uint64_t current_hz() const { return current_hz_; }

  [[nodiscard]] GxAccess hold_gx();
  void release_gx();
  // The PERFCOUNTER OOB (15.2), reference-counted, for counter reads while profiling.
  [[nodiscard]] adreno_gmu::OobStatus acquire_perf_counter();
  [[nodiscard]] adreno_gmu::OobStatus release_perf_counter();

  // Section 14.4 fast routines. False: the line is disabled or nothing of this GMU is pending.
  bool on_gmu_line();
  bool on_hfi_line();
  // The thread half: folds the faults the fast routines saw into the hung state. True when the GMU is now hung (recover).
  bool take_faults();
  bool gmu_hung() const { return gmu_hung_; }
  void mark_gmu_hung() { gmu_hung_ = true; }

  // Section 6.3 around the GPU interrupt's RBBM accesses (thread half; nothing on the A702).
  [[nodiscard]] adreno_gmu::GpuInterruptGuard begin_gpu_interrupt();
  void end_gpu_interrupt(adreno_gmu::GpuInterruptGuard& guard, bool hard_fault);

  const adreno_gmu::FrequencyTable& gpu_table() const { return gpu_table_; }
  const adreno_gmu::FrequencyTable& gmu_table() const { return gmu_table_; }
  const adreno_gmu::BandwidthLevels& bandwidth_levels() const { return levels_; }
  const adreno_gmu::BandwidthTable& bandwidth_table() const { return bandwidth_; }
  ArrayView<const uint32_t> gx_votes() const { return ArrayView<const uint32_t>(gx_votes_, gpu_table_.count); }
  ArrayView<const uint32_t> cx_votes() const { return ArrayView<const uint32_t>(cx_votes_, gmu_table_.count); }
  const adreno_gmu::AdrenoGmuBuffers& buffers() const { return buffers_; }
  const adreno_gmu::AdrenoGmuHfiQueues& queues() const { return queues_; }
  const adreno_gmu::AdrenoGmuInterrupts& interrupts() const { return interrupts_; }
  const AdrenoA7xxGmuLines& lines() const { return lines_; }
  const adreno_gmu::AdrenoGmuLlc& llc() const { return llc_; }
  const adreno_gmu::AdrenoGmuImage& image() const { return image_; }
  uint32_t hfi_version() const { return hfi_version_; }     // 0: unknown (the Linux acknowledgement form is used)
  uint32_t suspends() const { return cycle_.suspends(); }
  // Section 7.2: what the secure init (or the A740's fixed answer) says about ray tracing; valid after the first power-up.
  bool raytracing_fused() const { return raytracing_; }
  uint32_t software_fuse() const { return fuse_value_; }
  bool wrapper() const { return power_ == adreno_gmu::PowerControl::Wrapper; }

 private:
  [[nodiscard]] GmuProbeError probe_gmu(const GmuProbeInput& input, GmuProbeReport& report);
  [[nodiscard]] GmuProbeError load_image(const GmuProbeInput& input, GmuProbeReport& report);
  uint32_t current_peak_kbps() const;
  void reset_probe();

  const ChipConfig* chip_ = nullptr;
  const adreno_gmu::ChipInfo* gmu_chip_ = nullptr;
  adreno_gmu::PowerControl power_ = adreno_gmu::PowerControl::Gmu;
  adreno_gmu::IdleLevel idle_ = adreno_gmu::IdleLevel::Active;
  adreno_gmu::AdrenoGmuRegisterMap* map_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* gpu_device_ = nullptr;
  adreno_gmu::IAdrenoGmuSecureWorld* secure_ = nullptr;
  bool use_llc_ = false;

  adreno_gmu::FrequencyTable gpu_table_{}, gmu_table_{};
  adreno_gmu::BandwidthLevels levels_{};
  adreno_gmu::BandwidthTable bandwidth_{};
  uint32_t gx_votes_[adreno_gmu::kMaxGpuLevels] = {};
  uint32_t cx_votes_[adreno_gmu::kMaxGmuLevels] = {};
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
  adreno_gmu::AdrenoGmuWrapperPower wrapper_;
  AdrenoA7xxGmuLines lines_;
  uint32_t hfi_version_ = 0;

  uint64_t current_hz_ = 0;
  bool probed_ = false, powered_ = false, gx_held_ = false;
  bool gmu_hung_ = false;
  bool raytracing_ = false;
  uint32_t fuse_value_ = 0;
};

// The HFI version word of a validated image: the metadata's, else the DTCM word at kDtcmHfiVersionOffset the image writes; 0 when neither.
uint32_t image_hfi_version(const adreno_gmu::AdrenoGmuImage& image, const adreno_gmu::GmuLayout& layout);

}  // namespace hardware::adreno_a7xx
