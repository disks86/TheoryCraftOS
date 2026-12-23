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

#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcHuc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcAbi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcMessage.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcRegisters.hpp"

namespace hardware::intel_uc {

const char* uc_huc_status_name(UcHucStatus status) {
  switch (status) {
    case UcHucStatus::Ok: return "ok";
    case UcHucStatus::NotSupported: return "not supported";
    case UcHucStatus::NotReady: return "not ready";
    case UcHucStatus::Transport: return "AUTHENTICATE_HUC failed";
    case UcHucStatus::AuthTimeout: return "authentication not confirmed";
    case UcHucStatus::Gsc: return "GSC authentication failed";
  }
  return "?";
}

UcHucAuthScheme uc_huc_auth_scheme(const UcPlatform& p) {
  if (p.platform == UcPlatformId::Dg2) return UcHucAuthScheme::GscOnly;
  if (uc_gsc_kind(p) == UcGscKind::DriverLoaded) return UcHucAuthScheme::GucThenGsc;
  return UcHucAuthScheme::Guc;
}

int32_t uc_huc_user_status_value(UcHucUserStatus status) {
  // Linux errno numbers (asm-generic/errno-base.h, errno.h).
  constexpr int32_t kEio = 5, kEnoexec = 8, kEnomem = 12, kEnodev = 19, kEnopkg = 65, kEopnotsupp = 95;
  switch (status) {
    case UcHucUserStatus::NotLoaded: return 0;
    case UcHucUserStatus::Authenticated: return 1;
    case UcHucUserStatus::ClearMediaOnly: return 2;
    case UcHucUserStatus::NoDevice: return -kEnodev;
    case UcHucUserStatus::Disabled: return -kEopnotsupp;
    case UcHucUserStatus::Missing: return -kEnopkg;
    case UcHucUserStatus::InvalidImage: return -kEnoexec;
    case UcHucUserStatus::NoMemory: return -kEnomem;
    case UcHucUserStatus::LoadFailed: return -kEio;
  }
  return -kEio;
}

UcHucUserStatus uc_huc_user_status(UcFirmwareState state, UcFetchResult last_fetch, UcHucAuthScheme scheme, bool gsc_authenticated) {
  switch (state) {
    case UcFirmwareState::NotSupported: return UcHucUserStatus::NoDevice;
    case UcFirmwareState::Disabled: return UcHucUserStatus::Disabled;
    case UcFirmwareState::Missing: return UcHucUserStatus::Missing;
    case UcFirmwareState::Error: return UcHucUserStatus::InvalidImage;
    case UcFirmwareState::LoadFailed: return UcHucUserStatus::LoadFailed;
    case UcFirmwareState::Selected:
      return last_fetch == UcFetchResult::OutOfMemory ? UcHucUserStatus::NoMemory : UcHucUserStatus::NotLoaded;
    case UcFirmwareState::Available:
    case UcFirmwareState::Loadable:
    case UcFirmwareState::Transferred: return UcHucUserStatus::NotLoaded;
    case UcFirmwareState::Running:
      if (scheme == UcHucAuthScheme::GucThenGsc && !gsc_authenticated) return UcHucUserStatus::ClearMediaOnly;
      return UcHucUserStatus::Authenticated;
  }
  return UcHucUserStatus::NotLoaded;
}

bool UcHuc::guc_authenticated() {
  if (gen9_) return (gt_.read32(reg::kHucStatus2) & (1u << 7)) != 0;
  return (gt_.read32(reg::kHucKernelLoadInfo) & 1u) != 0;
}

bool UcHuc::signature_ggtt(const UcFirmware& huc, uint32_t* out) {
  UcUpload upload;
  if (!huc.upload(&upload)) [[unlikely]] return false;
  const uint64_t address = upload.ggtt + upload.css.signature_offset();
  if (address > 0xFFFFFFFFull) [[unlikely]] return false;
  *out = static_cast<uint32_t>(address);
  return true;
}

UcHucStatus UcHuc::authenticate_by_guc(UcCtChannel& ct, UcFirmware& huc) {
  if (scheme_ == UcHucAuthScheme::GscOnly) [[unlikely]] return UcHucStatus::NotSupported;
  if (huc.state() != UcFirmwareState::Transferred && huc.state() != UcFirmwareState::Running) [[unlikely]] return UcHucStatus::NotReady;
  // Step 1: nothing to do when the bit is already set.
  if (guc_authenticated()) {
    (void)huc.mark_running();
    return UcHucStatus::Ok;
  }
  uint32_t signature = 0;
  if (!signature_ggtt(huc, &signature)) [[unlikely]] return UcHucStatus::NotReady;
  // Step 2.
  const uint32_t message[2] = {hxg_request(HxgType::Request, abi::kActionAuthenticateHuc), signature};
  UcCtReply reply;
  if (ct.send_blocking(ArrayView<const uint32_t>(message, 2), ArrayView<uint32_t>(), &reply) != UcCtStatus::Ok) [[unlikely]] {
    (void)huc.mark_load_failed();
    return UcHucStatus::Transport;
  }
  // Step 3.
  const uint64_t start = time_.now_us();
  while (!guc_authenticated()) {
    if (time_.now_us() - start >= kHucAuthTimeoutUs) [[unlikely]] {
      (void)huc.mark_load_failed();
      return UcHucStatus::AuthTimeout;
    }
    time_.delay_us(kHucAuthPollUs);
  }
  (void)huc.mark_running();
  return UcHucStatus::Ok;
}

UcHucStatus UcHuc::authenticate_by_gsc(UcGsc& gsc, const UcFirmware& huc) {
  if (scheme_ != UcHucAuthScheme::GucThenGsc) [[unlikely]] return UcHucStatus::NotSupported;
  if (huc.state() != UcFirmwareState::Running || !guc_authenticated()) [[unlikely]] return UcHucStatus::NotReady;
  if (gsc.huc_authenticated()) return UcHucStatus::Ok;
  const uint64_t bytes = huc.size();
  if (bytes == 0 || bytes > 0xFFFFFFFFull) [[unlikely]] return UcHucStatus::NotReady;
  gsc_status_ = gsc.authenticate_huc(huc.ggtt(), static_cast<uint32_t>(bytes), &pxp_status_);
  return gsc_status_ == UcGscStatus::Ok ? UcHucStatus::Ok : UcHucStatus::Gsc;
}

}  // namespace hardware::intel_uc
