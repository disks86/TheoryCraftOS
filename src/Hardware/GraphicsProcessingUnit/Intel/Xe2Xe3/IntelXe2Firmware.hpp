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

// The firmware of Xe2/Xe3 devices (docs/Hardware/Intel/Xe2Xe3.md 8): what this unit tells the wave 1 GuC/HuC/GSC library (IntelUc) about
// each GT, the files and minimum versions of 8.1, the forcewake rule of the GSC load (8.4, workaround 14018094691) and the Battlemage
// late-bound fan table (8.5).
//
// IntelUc derives the file names, the GuC workaround KLVs of 8.2, the boot flags and the GuC reset with workaround 14025883347 (8.3) from a
// UcPlatform. uc_platform() fills one per GT from the identified device; the host test checks every row of 8.1, 8.2 and 8.3 against what
// IntelUc then does, so the document stays the reference.
//
// Wildcat Lake is "handled as Panther Lake" (1.1): it is passed to IntelUc as Panther Lake, which gives it the Panther Lake files of 8.1.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLateBind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcWorkarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Forcewake.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_xe2 {

// --- The GT as IntelUc sees it

// What the identity alone does not say.
struct Xe2UcOptions {
  bool psmi_enabled = false;     // the administrator turned on PSMI capture (8.2: 0x9004, 16023683509)
  uint8_t compute_engines = 0;   // the compute engines the fuses allow on this GT (7.4); 0 on the media GT
  uint32_t media_gmd_id = 0;     // the media GT's GMD_ID as read (its sub-IP flags, bits 13:6, matter on media 35)
};

intel_uc::UcPlatformId uc_platform_id(Xe2Platform platform);
// The stepping in IntelUc's encoding ((letter << 4) | digit) from GMD_ID's (four per letter).
constexpr uint8_t uc_stepping(Xe2Stepping step) { return static_cast<uint8_t>((step.revision / 4u) << 4 | (step.revision % 4u)); }
// The UcPlatform of one GT. An invalid identity gives the default value (no firmware is selected for it).
intel_uc::UcPlatform uc_platform(const Xe2Identity& identity, Gt gt, const Xe2UcOptions& options);

// --- 8.1: files and minimum versions

struct Xe2FirmwareFiles {
  const char* guc = nullptr;           // null: none listed for the platform
  intel_uc::UcVersion guc_minimum;
  const char* huc = nullptr;
  const char* gsc = nullptr;           // null also on Battlemage (the CSC firmware on the card is not loaded by the driver)
  uint16_t gsc_minimum_major = 0;      // the GSC minimum, project.compatibility (104.1.0 is 104 and 1)
  uint16_t gsc_minimum_compat = 0;
};
const Xe2FirmwareFiles& firmware_files(Xe2Platform platform);

enum class FirmwareVerdict : uint8_t {
  Accepted,
  NotListed,      // the platform has no file of this kind (8.1)
  WrongGt,        // HuC and GSC belong to the media GT
  WrongFile,      // another file than the one 8.1 names
  WrongMajor,     // the release's major version is not the one the file name carries (70)
  BelowMinimum,   // the release is older than the minimum of 8.1
};
const char* firmware_verdict_name(FirmwareVerdict verdict);
// Whether a GuC release read from `file` may run on this GT: the file 8.1 names (the same image on both GTs), at or above its minimum.
[[nodiscard]] FirmwareVerdict check_guc_release(const Xe2Identity& identity, Gt gt, StringView file, const intel_uc::UcVersion& release);
// Whether this GT asks for a HuC or a GSC file at all (8.1: the media GT, and only where a file is listed).
bool gt_loads_huc(const Xe2Identity& identity, Gt gt);
bool gt_loads_gsc(const Xe2Identity& identity, Gt gt);

// --- 8.2: the options of the GuC workaround list that are the administrator's

// `multi_queue_disabled`: the administrator turned multi-queue off (Linux leaves it on). IntelUc sends key 0x5001 for it on the primary
// GT with GuC 70.66 or later; older firmware takes GUC_CTL_FEATURE bit 24 instead (guc_boot_multi_queue).
intel_uc::UcWaKlvOptions guc_klv_options(bool multi_queue_disabled);
// The UcBootOptions::multi_queue value of a GT: the switch is the primary GT's (8.2), so the media GT always keeps multi-queue on, and
// IntelUc then sets GUC_CTL_FEATURE bit 24 only for the primary GT and only below GuC 70.66.
constexpr bool guc_boot_multi_queue(Gt gt, bool multi_queue_disabled) { return !(gt == Gt::Primary && multi_queue_disabled); }

// --- 8.4: the forcewake wells held while the GSC firmware is uploaded and started

// The GSC well of the media GT always; with workaround 14018094691 every well of the primary GT as well. One acquire at a time, from the
// GSC load worker.
class IntelXe2GscLoadHold {
 public:
  IntelXe2GscLoadHold(IntelXe2Forcewake& forcewake, const Xe2Identity& identity);
  ~IntelXe2GscLoadHold() { release(); }
  IntelXe2GscLoadHold(const IntelXe2GscLoadHold&) = delete;
  IntelXe2GscLoadHold& operator=(const IntelXe2GscLoadHold&) = delete;

  // Takes the wells (primary GT first). On a failure nothing is held.
  [[nodiscard]] ForcewakeStatus acquire();
  void release();
  bool held() const { return held_; }
  bool holds_primary() const { return all_primary_; }

 private:
  IntelXe2Forcewake& forcewake_;
  bool all_primary_;
  bool held_ = false;
};

// --- 8.5: late binding (Battlemage)

// The pcode capability word of command 0x5C sub-command 0 (read only; nothing depends on it).
struct LateBindCapabilities {
  bool read = false;           // the command answered
  uint32_t raw = 0;
  bool fan_supported = false, fan_provisioned = false;   // bits 0, 16
  bool vr_supported = false, vr_provisioned = false;     // bits 3, 19
};
LateBindCapabilities decode_late_bind_capabilities(uint32_t word);

// Ties IntelUc's late-binding code to this device: the pcode mailbox for the fan count, the PCI IDs for the file name, and the points of
// 8.5 step 5 (a push at boot, none during a suspend, another after a resume from D3cold).
class IntelXe2LateBind final : private intel_uc::IUcPcodeMailbox {
 public:
  IntelXe2LateBind(IntelXe2Pcode& pcode, allocators::IAllocator& allocator) : pcode_(pcode), late_bind_(allocator) {}
  IntelXe2LateBind(const IntelXe2LateBind&) = delete;
  IntelXe2LateBind& operator=(const IntelXe2LateBind&) = delete;

  // Steps 1 to 3. NotApplicable without any pcode traffic on a platform without late binding (1.5).
  [[nodiscard]] intel_uc::UcLateBindStatus load(const Xe2Identity& identity, driver::IFirmwareSource& source, uint16_t subsystem_vendor,
                                                uint16_t subsystem_device);
  // Step 4, at load. NotLoaded when there is nothing to push (no file, no fans, a failure earlier this boot).
  [[nodiscard]] intel_uc::UcLateBindStatus push(intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time);
  // Step 5: waits until a push in progress has finished. Until resume() no push starts (push() returns Busy).
  void suspend();
  // Step 5: after a resume from D3cold the CSC has lost the table and gets it again; after any other resume nothing is sent (Ok).
  [[nodiscard]] intel_uc::UcLateBindStatus resume(bool from_d3cold, intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time);

  const LateBindCapabilities& capabilities() const { return capabilities_; }
  const intel_uc::UcLateBind& state() const { return late_bind_; }

 private:
  bool read(uint32_t command, uint32_t param1, uint32_t param2, uint32_t* value) override;
  intel_uc::UcLateBindStatus push_locked(intel_uc::IUcLateBindMei& mei, driver::ITimeSource& time);

  IntelXe2Pcode& pcode_;
  intel_uc::UcLateBind late_bind_;
  kernel::Mutex mutex_;   // one push at a time; suspend() waits on it
  LateBindCapabilities capabilities_;
  bool suspended_ = false;
};

}  // namespace hardware::intel_xe2
