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

// The A8xx GMU (docs/Hardware/Qualcomm/AdrenoA8xx.md section 7 "GMU resume", section 8 "GMU firmware format and boot" and "HFI on A8xx",
// section 14 "GMU interrupts", section 15 "IFPC and slumber" and recovery step 3), composed from the AdrenoGmu library unit:
//
//   prepare()   probe time: the GMU buffers of section 8 (instruction cache, dummy page, debug buffer, log, HFI queues) in the GMU's own address
//               space, the image parsed against them (its memory requests backed), the HFI queue table, the GPU and GMU frequency tables from the
//               operating points filtered by the speed bin, the GX, CX and A8xx dependency ARC votes and the bandwidth table from cmd-db, DCVS and
//               the LLC slices bound.
//   resume()    AdrenoGmuPowerCycle::resume with the A8xx inputs (section 7 "GMU resume" steps 1-9: clocks, secure init once per boot, the slice
//               mask, the boot bandwidth vote, the AO interrupts, the cold boot of section 8 steps 1-10, the HFI start of "HFI on A8xx" steps 1-7
//               with the A8xx performance table, CLX and limits where the chip has them, IFPC on chips with the quirk, thin memory; the GMU2HOST
//               interrupts, the frequency, the LLC), then the A8xx reading of the slice mask (section 1: GEN1 always every slice).
//   suspend()   slumber or the forced power-off of section 15 and the power-down after either path.
//   recover()   recovery steps 1 and 3 (the SQE halt only when GX is on, the stop, the CX GDSC forced off); the caller resumes and runs hw_init.
//
// The two GMU interrupt lines (`hfi` SPI 304, `gmu` SPI 305; section 14) go through AdrenoGmuInterrupts. This object is the IAdrenoGmuLines the
// sequences switch: a disabled line's fast routine answers "not mine" without reading a GMU register (the GMU may be powered off then; both
// masks are all-ones while a line is disabled, so the hardware raises nothing).
//
// The aperture: AdrenoGmu's sequences reach GPU-block registers (the GBIF CX list, the bus halt, the SQE halt) through the plain GPU window. They
// land in the global copy because CP_APERTURE_CNTL_HOST is at the global view whenever no AdrenoA8xxAperture::Scope is open (every scope ends
// with clear()) and resets to 0, also the global view, when GX powers up. The device guarantees that no scope is open meanwhile (its lock). After a
// suspend or a recovery GX has lost power, so the aperture's cached value is forgotten (power_lost()).
//
// Locking: not locked. The device serializes prepare, resume, suspend and recovery under its own lock; the fast routines only read the atomic gate
// and call AdrenoGmuInterrupts' interrupt-safe routines.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxAperture.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuResume.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a8xx {

// What the SoC gives the GMU (the integration requests of the status file): the GMU's IOMMU stream, cmd-db, the secure world, the LLCC, the
// domain provider, the resource control with the two device-tree nodes, and the operating points of the GPU node's and GMU node's OPP tables.
struct GmuSoc {
  adreno_gmu::IAdrenoGmuMemory* memory = nullptr;          // required
  adreno_gmu::IAdrenoGmuCommandDb* command_db = nullptr;   // required (ARC and BCM votes)
  adreno_gmu::IAdrenoGmuSecureWorld* secure = nullptr;     // optional: without it SW_FUSE_VALUE = 7 is written (section 7 step 2)
  adreno_gmu::IAdrenoGmuLlcc* llcc = nullptr;              // optional: no system cache slices
  adreno_gmu::IAdrenoGmuDomains* domains = nullptr;        // optional: recovery then reports the CX collapse as Unsupported
  driver::IResourceControl* resources = nullptr;           // required
  const driver::PlatformDevice* gmu_node = nullptr;        // required
  const driver::PlatformDevice* gpu_node = nullptr;        // required
  StringView interconnect;                                 // the GPU node's interconnect path name
  ArrayView<const adreno_gmu::OperatingPoint> gpu_points;  // required: the GPU OPP table
  ArrayView<const adreno_gmu::OperatingPoint> gmu_points;  // required: the GMU OPP table
  uint32_t supported_hw = 0;                               // the speed bin's mask (match_speed_bin); 0: no filtering
  bool mmu500 = true;                                      // the GPU's SMMU is an MMU-500 (the Adreno SMMU on the three SoCs)
};

enum class GmuPrepareStatus : uint8_t {
  Ok,
  Input,          // a required part of GmuSoc is missing, or the chip has no AdrenoGmu entry
  Buffers,        // the GMU buffers could not be mapped (AdrenoGmuBuffers::Status in the report)
  Image,          // the GMU image did not parse or a block lands nowhere (GmuImageStatus in the report)
  ImageMemory,    // a memory request of the image could not be backed
  Queues,         // the HFI queue table could not be laid out
  FrequencyTable, // the GPU or GMU OPP table has no usable point
  Votes,          // an ARC vote could not be built from cmd-db (VoteStatus in the report)
  Bandwidth,      // the bandwidth table could not be built (VoteStatus), or the chip has neither BCMs nor a fixed table
};
const char* gmu_prepare_status_name(GmuPrepareStatus status);

struct GmuPrepareReport {
  GmuPrepareStatus status = GmuPrepareStatus::Ok;
  adreno_gmu::AdrenoGmuBuffers::Status buffers = adreno_gmu::AdrenoGmuBuffers::Status::Ok;
  adreno_gmu::GmuImageStatus image = adreno_gmu::GmuImageStatus::Ok;
  adreno_gmu::VoteStatus votes = adreno_gmu::VoteStatus::Ok;
  bool generated_bandwidth = false;   // the GMU scales bandwidth (generated table) instead of the chip's fixed table
  bool ok() const { return status == GmuPrepareStatus::Ok; }
};

struct GmuResumeReport {
  adreno_gmu::ResumeReport gmu{};
  uint32_t slice_mask = 0;     // the A8xx enabled slices (enabled_slices()); 0 on a GEN2 fuse that reads nothing
  bool slices_valid = false;   // false: the resume itself succeeded but the slice mask is unusable (the device refuses the GPU)
  bool ray_tracing = false;    // section 7 step 2: the RAYTRACING bit of the fuse (assumed present without a secure world)
  bool ok() const { return gmu.ok() && slices_valid; }
};

class AdrenoA8xxGmu final : public adreno_gmu::IAdrenoGmuLines {
 public:
  // `map` is bound to the GPU, GMU and `cx_mem` windows (the RSCC is in the GPU block at +0x50000 on A8xx).
  AdrenoA8xxGmu(const ChipInfo& chip, adreno_gmu::AdrenoGmuRegisterMap& map, AdrenoA8xxAperture& aperture, driver::ITimeSource& time);
  AdrenoA8xxGmu(const AdrenoA8xxGmu&) = delete;
  AdrenoA8xxGmu& operator=(const AdrenoA8xxGmu&) = delete;
  ~AdrenoA8xxGmu() = default;

  // Probe time. `gmu_file` is the GMU image (qcom/gen80000_gmu.bin, ...); it must outlive this object (the parsed image refers to it). On failure
  // everything mapped is unmapped again.
  [[nodiscard]] GmuPrepareReport prepare(const GmuSoc& soc, ConstByteView gmu_file);
  bool prepared() const { return prepared_; }
  // Unmaps the GMU buffers (after the last suspend; the device's stop).
  void release();

  // Section 7 "GMU resume". On failure AdrenoGmu has undone everything it turned on; a resume whose slice mask is unusable is undone here by a
  // forced power-off.
  [[nodiscard]] GmuResumeReport resume();
  // Section 15 "IFPC and slumber": `gpu_initialized` false when hw_init has not run since the wake-up (the dummy OOB first); `gpu_hung` adds the
  // GX side to the bus halt; `gmu_hung` goes to the forced power-off at once. The power-down runs after either path.
  adreno_gmu::SlumberReport suspend(bool gpu_initialized, bool gpu_hung, bool gmu_hung);
  // Recovery step 3 (the caller did step 1 and resumes afterwards).
  adreno_gmu::AdrenoGmuPowerCycle::RecoveryReport recover(bool gmu_hung);
  bool running() const { return cycle_.state().firmware_running; }

  // Section 15 "Frequency scaling": GX_BW_PERF_VOTE through HFI for the operating point at `hz`.
  [[nodiscard]] adreno_gmu::DcvsStatus set_frequency(uint64_t hz);

  // The fast routines of the two lines (interrupt context). False: the line is disabled or nothing was pending.
  bool on_gmu_line();
  bool on_hfi_line();
  // GmuFault bits since the last call (watchdog bite, CM3 fault): the GMU hung.
  uint32_t take_faults() { return interrupts_.take_faults(); }
  bool line_enabled(adreno_gmu::GmuLine line) const;

  // IAdrenoGmuLines.
  void set_enabled(adreno_gmu::GmuLine line, bool enabled) override;

  adreno_gmu::AdrenoGmuOob& oob() { return oob_; }
  adreno_gmu::AdrenoGmuHfiChannel& hfi() { return channel_; }
  adreno_gmu::AdrenoGmuInterrupts& interrupts() { return interrupts_; }
  const adreno_gmu::FrequencyTable& gpu_table() const { return gpu_table_; }
  const adreno_gmu::BandwidthTable& bandwidth_table() const { return bandwidth_; }
  const adreno_gmu::GmuVersions& versions() const { return image_.versions(); }
  uint32_t suspends() const { return cycle_.suspends(); }
  uint32_t slice_mask() const { return slice_mask_; }
  bool ray_tracing() const { return ray_tracing_; }

 private:
  [[nodiscard]] GmuPrepareStatus build_tables(const GmuSoc& soc, GmuPrepareReport* report);
  const ChipInfo& chip_;
  const adreno_gmu::ChipInfo* gmu_chip_;
  adreno_gmu::AdrenoGmuRegisterMap& map_;
  AdrenoA8xxAperture& aperture_;
  driver::ITimeSource& time_;

  adreno_gmu::AdrenoGmuBuffers buffers_;
  adreno_gmu::AdrenoGmuImage image_;
  adreno_gmu::AdrenoGmuHfiQueues queues_;
  adreno_gmu::AdrenoGmuHfiChannel channel_;
  adreno_gmu::AdrenoGmuOob oob_;
  adreno_gmu::AdrenoGmuRpmh rpmh_;
  adreno_gmu::AdrenoGmuInterrupts interrupts_;
  adreno_gmu::AdrenoGmuDcvs dcvs_;
  adreno_gmu::AdrenoGmuLlc llc_;
  adreno_gmu::AdrenoGmuPowerCycle cycle_;
  adreno_gmu::FrequencyTable gpu_table_{}, gmu_table_{};
  adreno_gmu::BandwidthLevels levels_{};
  adreno_gmu::BandwidthTable bandwidth_{};
  uint32_t gx_votes_[adreno_gmu::kMaxGpuLevels] = {};
  uint32_t dependency_votes_[adreno_gmu::kMaxGpuLevels] = {};
  uint32_t cx_votes_[adreno_gmu::kMaxGmuLevels] = {};
  adreno_gmu::ResumeInput input_{};
  GmuSoc soc_{};
  uint32_t lines_ = 0;        // bit 0: `gmu` line enabled, bit 1: `hfi` (atomic)
  uint32_t slice_mask_ = 0;
  bool ray_tracing_ = false;
  bool prepared_ = false;
};

}  // namespace hardware::adreno_a8xx
