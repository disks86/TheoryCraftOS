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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmwareTable.hpp"

namespace hardware::intel_uc {

namespace {

void add(UcFirmwareCandidates& list, const char* path, UcVersion wanted, bool exact) {
  if (list.count >= kMaxFirmwareCandidates) [[unlikely]] return;   // (the tables below never list more)
  list.entries[list.count++] = UcFirmwareCandidate{path, wanted, exact};
}
// A major-only GuC name with its recommended version.
void guc(UcFirmwareCandidates& list, const char* path, uint16_t minor, uint16_t patch) { add(list, path, UcVersion{70, minor, patch, 0}, false); }
// A name with the full version in it.
void exact(UcFirmwareCandidates& list, const char* path, uint16_t major, uint16_t minor, uint16_t patch) {
  add(list, path, UcVersion{major, minor, patch, 0}, true);
}
// A HuC name without a version.
void any(UcFirmwareCandidates& list, const char* path) { add(list, path, UcVersion{}, false); }

UcFirmwareCandidates guc_candidates(const UcPlatform& p) {
  UcFirmwareCandidates list;
  using P = UcPlatformId;
  switch (p.platform) {
    case P::NovaLakeS: guc(list, "xe/nvl_guc_70.bin", 71, 0); break;
    case P::PantherLake: guc(list, "xe/ptl_guc_70.bin", 54, 0); break;
    case P::Battlemage: guc(list, "xe/bmg_guc_70.bin", 54, 0); break;
    case P::LunarLake: guc(list, "xe/lnl_guc_70.bin", 53, 0); break;
    case P::MeteorLake:
    case P::ArrowLake: guc(list, "i915/mtl_guc_70.bin", 53, 0); break;
    case P::Dg2: guc(list, "i915/dg2_guc_70.bin", 53, 0); break;
    case P::Dg1: guc(list, "i915/dg1_guc_70.bin", 44, 1); break;
    case P::AlderLakeP:
      guc(list, "i915/adlp_guc_70.bin", 44, 1);
      exact(list, "i915/adlp_guc_70.1.1.bin", 70, 1, 1);
      exact(list, "i915/adlp_guc_69.0.3.bin", 69, 0, 3);
      break;
    case P::AlderLakeS:
      guc(list, "i915/tgl_guc_70.bin", 44, 1);
      exact(list, "i915/tgl_guc_70.1.1.bin", 70, 1, 1);
      exact(list, "i915/tgl_guc_69.0.3.bin", 69, 0, 3);
      break;
    case P::RocketLake:
    case P::TigerLake:
      guc(list, "i915/tgl_guc_70.bin", 44, 1);
      exact(list, "i915/tgl_guc_70.1.1.bin", 70, 1, 1);
      break;
    case P::AlderLakeN: guc(list, "i915/tgl_guc_70.bin", 44, 1); break;
    case P::JasperLake:
    case P::ElkhartLake: exact(list, "i915/ehl_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::IceLake: exact(list, "i915/icl_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::CometLake:
      exact(list, p.pci_revision >= 5 ? "i915/cml_guc_70.1.1.bin" : "i915/kbl_guc_70.1.1.bin", 70, 1, 1);
      list.i915_table = true;
      break;
    case P::CoffeeLake:
    case P::KabyLake: exact(list, "i915/kbl_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::GeminiLake: exact(list, "i915/glk_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::Broxton: exact(list, "i915/bxt_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::Skylake: exact(list, "i915/skl_guc_70.1.1.bin", 70, 1, 1); list.i915_table = true; break;
    case P::Pvc:
    case P::WildcatLake:
    case P::NovaLakeP:
    case P::CrescentIsland: break;   // no file is named for these in GuCHuC.md 8.1
  }
  return list;
}

UcFirmwareCandidates huc_candidates(const UcPlatform& p) {
  UcFirmwareCandidates list;
  // On platforms with a standalone media GT the HuC belongs to the media GT; the primary GT has only a GuC (GuCHuC.md 3).
  if (uc_has_standalone_media(p) && !p.media_gt) return list;
  using P = UcPlatformId;
  switch (p.platform) {
    case P::PantherLake: any(list, "xe/ptl_huc.bin"); list.huc_css_inside_cpd = true; break;
    case P::Battlemage: any(list, "xe/bmg_huc.bin"); list.huc_css_inside_cpd = true; break;
    case P::LunarLake: any(list, "xe/lnl_huc.bin"); list.huc_css_inside_cpd = true; break;
    case P::MeteorLake:
    case P::ArrowLake: any(list, "i915/mtl_huc_gsc.bin"); list.huc_css_inside_cpd = true; break;
    case P::Dg2:
      // xe does not support it; i915 hands it to the GSC through the mei PXP driver.
      any(list, "i915/dg2_huc_gsc.bin");
      list.huc_loaded_by_gsc = true;
      list.i915_table = true;
      break;
    case P::Dg1: any(list, "i915/dg1_huc.bin"); break;
    case P::AlderLakeP:
    case P::AlderLakeS:
    case P::RocketLake:
    case P::TigerLake:
      any(list, "i915/tgl_huc.bin");
      exact(list, "i915/tgl_huc_7.9.3.bin", 7, 9, 3);
      break;
    case P::JasperLake:
    case P::ElkhartLake: exact(list, "i915/ehl_huc_9.0.0.bin", 9, 0, 0); list.i915_table = true; break;
    case P::IceLake: exact(list, "i915/icl_huc_9.0.0.bin", 9, 0, 0); list.i915_table = true; break;
    case P::CometLake:
      exact(list, p.pci_revision >= 5 ? "i915/cml_huc_4.0.0.bin" : "i915/kbl_huc_4.0.0.bin", 4, 0, 0);
      list.i915_table = true;
      break;
    case P::CoffeeLake:
    case P::KabyLake: exact(list, "i915/kbl_huc_4.0.0.bin", 4, 0, 0); list.i915_table = true; break;
    case P::GeminiLake: exact(list, "i915/glk_huc_4.0.0.bin", 4, 0, 0); list.i915_table = true; break;
    case P::Broxton: exact(list, "i915/bxt_huc_2.0.0.bin", 2, 0, 0); list.i915_table = true; break;
    case P::Skylake: exact(list, "i915/skl_huc_2.0.0.bin", 2, 0, 0); list.i915_table = true; break;
    case P::AlderLakeN:   // xe: no HuC for Alder Lake-N
    case P::NovaLakeS:
    case P::Pvc:
    case P::WildcatLake:
    case P::NovaLakeP:
    case P::CrescentIsland: break;
  }
  return list;
}

UcFirmwareCandidates gsc_candidates(const UcPlatform& p) {
  UcFirmwareCandidates list;
  if (uc_has_standalone_media(p) && !p.media_gt) return list;   // the GSC sits on the media GT
  using P = UcPlatformId;
  auto gsc = [&](const char* path, uint16_t project, uint16_t compat) {
    any(list, path);
    list.gsc_project_major = project;
    list.gsc_compat_major = compat;
  };
  switch (p.platform) {
    case P::NovaLakeS: gsc("xe/nvl_gsc_1.bin", 108, 1); break;
    case P::PantherLake: gsc("xe/ptl_gsc_1.bin", 105, 1); break;
    case P::LunarLake: gsc("xe/lnl_gsc_1.bin", 104, 1); break;
    case P::MeteorLake:
    case P::ArrowLake: gsc("i915/mtl_gsc_1.bin", 102, 1); break;
    case P::Battlemage:
    case P::Dg1:
    case P::Dg2:
    case P::CrescentIsland: list.from_flash = true; break;   // pre-loaded from flash: a missing file is not an error
    default: break;
  }
  return list;
}

}  // namespace

UcFirmwareCandidates uc_firmware_candidates(const UcPlatform& platform, UcFirmwareKind kind) {
  switch (kind) {
    case UcFirmwareKind::Guc: return guc_candidates(platform);
    case UcFirmwareKind::Huc: return huc_candidates(platform);
    case UcFirmwareKind::Gsc: return gsc_candidates(platform);
  }
  return UcFirmwareCandidates{};
}

UcVersionVerdict uc_check_version(UcFirmwareKind kind, const UcFirmwareCandidate& candidate, const UcVersion& release) {
  const UcVersion found{release.major, release.minor, release.patch, 0};
  if (candidate.exact) return found == candidate.wanted ? UcVersionVerdict::Accepted : UcVersionVerdict::NotExact;
  if (candidate.wanted.major == 0) return UcVersionVerdict::Accepted;   // a name without a version (HuC, GSC): any release
  if (found.major != candidate.wanted.major) [[unlikely]] return UcVersionVerdict::WrongMajor;
  if (kind == UcFirmwareKind::Guc && uc_version_compare(found, kGucMinimumRelease) < 0) [[unlikely]] return UcVersionVerdict::TooOld;
  return uc_version_compare(found, candidate.wanted) < 0 ? UcVersionVerdict::BelowRecommended : UcVersionVerdict::Accepted;
}

UcVersion uc_guc_submission_version(const UcCssImage& css) {
  const UcVersion& r = css.release;
  if (uc_version_at_least(r, 70, 6)) return css.submission;
  if (r.major == 70 && r.minor >= 3) return UcVersion{1, 1, 0, 0};
  if (r.major == 70) return UcVersion{1, 0, 0, 0};
  if (r.major == 69) return UcVersion{0, 10, 0, 0};
  return UcVersion{0, 1, 0, 0};
}

}  // namespace hardware::intel_uc
