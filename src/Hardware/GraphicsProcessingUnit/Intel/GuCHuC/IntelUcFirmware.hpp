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

// One firmware image of a GT (GuC, HuC or GSC) through its run-time states (docs/Hardware/Intel/GuCHuC.md 8.11): selected from the file
// tables (8.1), read through IFirmwareSource (newest name first), parsed and version-checked (8.2, 8.3, 1.2), and copied whole into a GGTT
// block the DMA engine or the GSC reads it from. The block stays until release(): after a GuC reset the image only goes back to "loadable"
// and is transferred again from the same copy.
//
//   NotSupported --(no file for this platform, pre-loaded from flash, or a HuC only the GSC can load)
//   Disabled     --(the administrator turned it off)
//   Selected -> fetch() -> Missing (no file; fetch() again later, e.g. after the file system is mounted)
//                       -> Error (the file does not parse or has the wrong version)
//                       -> Available -> mark_loadable() -> Loadable -> mark_transferred() -> Transferred -> mark_running() -> Running
//                                                                   \-> mark_load_failed() -> LoadFailed
//   Transferred, Running, LoadFailed --guc_was_reset()--> Loadable
#pragma once
#include <stdint.h>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcLoader.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

enum class UcFirmwareState : uint8_t {
  NotSupported,
  Disabled,
  Selected,
  Missing,
  Error,
  Available,
  Loadable,
  LoadFailed,
  Transferred,
  Running,
};
const char* uc_firmware_state_name(UcFirmwareState state);

enum class UcFetchResult : uint8_t {
  Ok,             // Available
  NotSelected,    // not in Selected, Missing or Error (nothing was done)
  Missing,        // no source, or none of the names is there
  BadImage,       // the file does not parse (image_error())
  BadVersion,     // the release does not fit the file name (verdict())
  OutOfMemory,    // no buffer or no GGTT memory (the state stays as it was)
};
const char* uc_fetch_result_name(UcFetchResult result);

class UcFirmware {
 public:
  UcFirmware(allocators::IAllocator& allocator, UcFirmwareKind kind) : allocator_(allocator), kind_(kind) {}
  UcFirmware(const UcFirmware&) = delete;
  UcFirmware& operator=(const UcFirmware&) = delete;

  // Picks the candidate files for this GT. Gives back an earlier copy.
  void select(const UcPlatform& platform, bool disabled);
  // Reads, parses, checks and copies the image (from Selected, Missing or Error).
  [[nodiscard]] UcFetchResult fetch(driver::IFirmwareSource* source, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top);

  // State changes made by the load code. Each is false (and changes nothing) from a state it does not apply to.
  [[nodiscard]] bool mark_loadable();       // Available -> Loadable (the ADS and other shared objects are ready)
  [[nodiscard]] bool mark_transferred();    // Loadable -> Transferred (the DMA copy finished)
  [[nodiscard]] bool mark_running();        // Transferred -> Running (boot or authentication confirmed)
  [[nodiscard]] bool mark_load_failed();    // Loadable or Transferred -> LoadFailed
  void guc_was_reset();                     // Transferred, Running, LoadFailed -> Loadable
  // Gives the GGTT copy back; an image that had one goes back to Selected.
  void release();

  UcFirmwareKind kind() const { return kind_; }
  UcFirmwareState state() const { return state_; }
  const UcFirmwareCandidates& candidates() const { return candidates_; }
  // The file that was read (or the first candidate before that); null when there is none.
  const char* name() const;
  UcVersion release_version() const { return release_; }
  UcVersionVerdict verdict() const { return verdict_; }
  UcImageError image_error() const { return image_error_; }
  // GuC only: the submission interface version (1.2).
  UcVersion submission_version() const { return submission_; }
  const UcCssImage& css() const { return css_; }
  const UcHucImage& huc() const { return huc_; }
  const UcGscImage& gsc() const { return gsc_; }
  uint64_t ggtt() const { return memory_.ggtt(); }
  uint64_t size() const { return size_; }
  // The image in its GGTT copy (empty before Available).
  ConstByteView image() const { return memory_.valid() ? ConstByteView(memory_.cpu().first(size_)) : ConstByteView(); }
  // What UcLoader needs to upload a GuC or a DMA-loaded HuC. False for a GSC image or without a copy.
  [[nodiscard]] bool upload(UcUpload* out) const;

 private:
  bool copy(ConstByteView file, IUcGgtt& ggtt, uint64_t floor, uint64_t top);

  allocators::IAllocator& allocator_;
  UcFirmwareKind kind_;
  UcFirmwareState state_ = UcFirmwareState::NotSupported;
  UcFirmwareCandidates candidates_;
  uint32_t used_ = 0;
  bool read_ = false;
  UcVersion release_, submission_;
  UcVersionVerdict verdict_ = UcVersionVerdict::Accepted;
  UcImageError image_error_ = UcImageError::None;
  UcCssImage css_;
  UcHucImage huc_;
  UcGscImage gsc_;
  UcGgttAllocation memory_;
  uint64_t size_ = 0;
};

}  // namespace hardware::intel_uc
