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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"

namespace hardware::intel_uc {

const char* uc_firmware_state_name(UcFirmwareState state) {
  switch (state) {
    case UcFirmwareState::NotSupported: return "not supported";
    case UcFirmwareState::Disabled: return "disabled";
    case UcFirmwareState::Selected: return "selected";
    case UcFirmwareState::Missing: return "missing";
    case UcFirmwareState::Error: return "error";
    case UcFirmwareState::Available: return "available";
    case UcFirmwareState::Loadable: return "loadable";
    case UcFirmwareState::LoadFailed: return "load failed";
    case UcFirmwareState::Transferred: return "transferred";
    case UcFirmwareState::Running: return "running";
  }
  return "unknown";
}

const char* uc_fetch_result_name(UcFetchResult result) {
  switch (result) {
    case UcFetchResult::Ok: return "ok";
    case UcFetchResult::NotSelected: return "not selected";
    case UcFetchResult::Missing: return "firmware file missing";
    case UcFetchResult::BadImage: return "bad firmware image";
    case UcFetchResult::BadVersion: return "wrong firmware version";
    case UcFetchResult::OutOfMemory: return "no memory for the firmware";
  }
  return "unknown";
}

void UcFirmware::select(const UcPlatform& platform, bool disabled) {
  release();
  candidates_ = uc_firmware_candidates(platform, kind_);
  used_ = 0;
  read_ = false;
  release_ = UcVersion();
  submission_ = UcVersion();
  verdict_ = UcVersionVerdict::Accepted;
  image_error_ = UcImageError::None;
  // No file for this GT, a GSC pre-loaded from flash, or a HuC only the GSC can load (DG2: no mei PXP driver here): nothing to fetch.
  const bool supported = candidates_.count != 0 && !candidates_.from_flash && !candidates_.huc_loaded_by_gsc;
  state_ = !supported ? UcFirmwareState::NotSupported : disabled ? UcFirmwareState::Disabled : UcFirmwareState::Selected;
}

const char* UcFirmware::name() const {
  if (candidates_.count == 0) return nullptr;
  return candidates_.entries[read_ ? used_ : 0].path;
}

bool UcFirmware::copy(ConstByteView file, IUcGgtt& ggtt, uint64_t floor, uint64_t top) {
  UcGgttAllocation memory;
  if (!memory.allocate(ggtt, file.size(), UcMemoryPlace::System, floor, top)) [[unlikely]] return false;
  if (!memory.cpu().copy_from(file)) [[unlikely]] return false;
  memory.cpu_wrote(memory.cpu().first(file.size()));
  memory_ = util::move(memory);
  size_ = file.size();
  return true;
}

UcFetchResult UcFirmware::fetch(driver::IFirmwareSource* source, IUcGgtt& ggtt, uint64_t ggtt_floor, uint64_t ggtt_top) {
  if (state_ != UcFirmwareState::Selected && state_ != UcFirmwareState::Missing && state_ != UcFirmwareState::Error) return UcFetchResult::NotSelected;
  StringView names[kMaxFirmwareCandidates];
  for (uint32_t i = 0; i < candidates_.count; ++i) names[i] = StringView(candidates_.entries[i].path);
  ByteBuffer file(allocator_);
  uint32_t used = 0;
  if (!source || !source->read_first(ArrayView<const StringView>(names, candidates_.count), file, &used)) {
    state_ = UcFirmwareState::Missing;   // (ordinary: no file installed, or the file system is not mounted yet)
    return UcFetchResult::Missing;
  }
  used_ = used;
  read_ = true;
  const ConstByteView bytes = file.view();
  UcImageError error = UcImageError::None;
  switch (kind_) {
    case UcFirmwareKind::Guc:
      error = uc_parse_css(bytes, 0, false, &css_);
      release_ = css_.release;
      submission_ = uc_guc_submission_version(css_);
      break;
    case UcFirmwareKind::Huc:
      error = uc_parse_huc(bytes, candidates_.huc_css_inside_cpd, &huc_);
      // Only a HuC with a CSS image can be copied by DMA (bare code is the GSC's to load).
      if (error == UcImageError::None && huc_.format == UcHucFormat::CpdCodeOnly) [[unlikely]] error = UcImageError::MissingEntry;
      css_ = huc_.css;
      release_ = huc_.release;
      break;
    case UcFirmwareKind::Gsc:
      error = uc_parse_gsc(bytes, &gsc_);
      release_ = gsc_.release;
      break;
  }
  image_error_ = error;
  if (error != UcImageError::None) [[unlikely]] {
    state_ = UcFirmwareState::Error;
    return UcFetchResult::BadImage;
  }
  verdict_ = uc_check_version(kind_, candidates_.entries[used_], release_);
  if (verdict_ != UcVersionVerdict::Accepted && verdict_ != UcVersionVerdict::BelowRecommended) [[unlikely]] {
    state_ = UcFirmwareState::Error;
    return UcFetchResult::BadVersion;
  }
  if (!copy(bytes, ggtt, ggtt_floor, ggtt_top)) [[unlikely]] return UcFetchResult::OutOfMemory;
  state_ = UcFirmwareState::Available;
  return UcFetchResult::Ok;
}

bool UcFirmware::mark_loadable() {
  if (state_ != UcFirmwareState::Available) [[unlikely]] return false;
  state_ = UcFirmwareState::Loadable;
  return true;
}

bool UcFirmware::mark_transferred() {
  if (state_ != UcFirmwareState::Loadable) [[unlikely]] return false;
  state_ = UcFirmwareState::Transferred;
  return true;
}

bool UcFirmware::mark_running() {
  if (state_ != UcFirmwareState::Transferred) [[unlikely]] return false;
  state_ = UcFirmwareState::Running;
  return true;
}

bool UcFirmware::mark_load_failed() {
  if (state_ != UcFirmwareState::Loadable && state_ != UcFirmwareState::Transferred) [[unlikely]] return false;
  state_ = UcFirmwareState::LoadFailed;
  return true;
}

void UcFirmware::guc_was_reset() {
  if (state_ == UcFirmwareState::Transferred || state_ == UcFirmwareState::Running || state_ == UcFirmwareState::LoadFailed)
    state_ = UcFirmwareState::Loadable;
}

void UcFirmware::release() {
  const bool had = memory_.valid();
  memory_.release();
  size_ = 0;
  if (had) state_ = UcFirmwareState::Selected;
}

bool UcFirmware::upload(UcUpload* out) const {
  if (kind_ == UcFirmwareKind::Gsc || !memory_.valid()) return false;
  out->ggtt = memory_.ggtt();
  out->image = image();
  out->css = css_;
  return true;
}

}  // namespace hardware::intel_uc
