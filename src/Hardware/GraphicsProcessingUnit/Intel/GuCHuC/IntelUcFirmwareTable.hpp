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

// Which firmware files a GT asks for and which versions it accepts (docs/Hardware/Intel/GuCHuC.md 1.2, 8.1).
//
// Each platform gets a list of candidates, tried in order (IFirmwareSource::read_first): the xe file first where xe has one, then i915's
// additional names. A "major-only" name (`tgl_guc_70.bin`) accepts any file of that major version, at or above the xe minimum for GuC files
// (70.29.2), and is only flagged when minor and patch are below the recommended ones; a name with a full version (`tgl_guc_70.1.1.bin`) must
// contain exactly that version.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareImage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::intel_uc {

enum class UcFirmwareKind : uint8_t { Guc, Huc, Gsc };

struct UcFirmwareCandidate {
  const char* path = nullptr;   // relative to the firmware folder, as linux-firmware names it
  UcVersion wanted;             // major-only names: the recommended version; full-version names: the exact version
  bool exact = false;           // the name carries the full version, which the file must match
};

inline constexpr uint32_t kMaxFirmwareCandidates = 3;

struct UcFirmwareCandidates {
  UcFirmwareCandidate entries[kMaxFirmwareCandidates];
  uint32_t count = 0;
  // GSC files only: the compatibility version the MKHI query must report (project major, compatibility major) (7.6 step 6, 8.1).
  uint16_t gsc_project_major = 0, gsc_compat_major = 0;
  // The firmware comes from flash and the file is not needed (Battlemage and later discrete, DG1/DG2 GSC).
  bool from_flash = false;
  // The HuC of this platform is loaded by the GSC, not by DMA (DG2): a file is listed, but this OS has no mei PXP driver to hand it to.
  bool huc_loaded_by_gsc = false;
  // The new-style HuC file whose "huc_fw" entry is a CSS image (Meteor Lake and later).
  bool huc_css_inside_cpd = false;
  // Where the candidate list came from: xe's table or i915's.
  bool i915_table = false;

  ArrayView<const UcFirmwareCandidate> view() const { return ArrayView<const UcFirmwareCandidate>(entries, count); }
};

// The candidates of one firmware kind for a platform. An empty list: the platform has no such firmware (or no file is known for it).
UcFirmwareCandidates uc_firmware_candidates(const UcPlatform& platform, UcFirmwareKind kind);

// The GuC releases xe refuses (GuCHuC.md 1.2) apply to major-only file names.
inline constexpr UcVersion kGucMinimumRelease{70, 29, 2, 0};

enum class UcVersionVerdict : uint8_t {
  Accepted,          // usable, at or above the recommended version
  BelowRecommended,  // usable; minor/patch below the recommended version (the drivers warn)
  WrongMajor,        // the major version differs from the file name's
  NotExact,          // a full-version name whose file holds another version
  TooOld,            // below kGucMinimumRelease
};
// Judges a GuC or HuC release against the candidate that was read.
UcVersionVerdict uc_check_version(UcFirmwareKind kind, const UcFirmwareCandidate& candidate, const UcVersion& release);

// The GuC's submission (host interface) version (1.2): from the CSS header from release 70.6.0, else derived from the release.
UcVersion uc_guc_submission_version(const UcCssImage& css);
// A submission version below 1.0.0 selects the v69 interface (10.9).
constexpr bool uc_submission_is_v69(const UcVersion& submission) { return submission.major < 1; }

}  // namespace hardware::intel_uc
