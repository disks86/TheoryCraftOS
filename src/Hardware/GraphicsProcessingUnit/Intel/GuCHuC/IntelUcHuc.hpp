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

// The HuC after its DMA load (docs/Hardware/Intel/GuCHuC.md 7.5, 17): the authentication by the GuC (AUTHENTICATE_HUC with the address of
// the image's RSA signature, then the status bit within 100 ms), the second authentication by the GSC on Meteor Lake and later (through
// UcGsc, only after the GuC's), and the status user space is told (i915's I915_PARAM_HUC_STATUS values, 17).
//
// Which scheme applies (7.5): Gen9 .. Alder Lake and DG1 are authenticated by the GuC alone; Meteor Lake and later (where the GT has a
// driver-loaded GSC) by the GuC, then the GSC; DG2's HuC is loaded and authenticated by the GSC through the mei PXP driver, which this OS
// does not have (status file), so there UcFirmware already reports NotSupported.
//
// Not synchronized: one HuC per GT, driven by the thread that brings the GT up (7.1 step 6.9) and the GSC worker (7.6 step 7).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcCt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcGsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcPlatform.hpp"

namespace hardware::intel_uc {

enum class UcHucAuthScheme : uint8_t {
  Guc,          // authenticated by the GuC only
  GucThenGsc,   // by the GuC (clear media), then by the GSC (protected content)
  GscOnly,      // DG2: by the GSC through the mei PXP driver (not available)
};
UcHucAuthScheme uc_huc_auth_scheme(const UcPlatform& platform);

inline constexpr uint64_t kHucAuthTimeoutUs = 100'000;
inline constexpr uint64_t kHucAuthPollUs = 1'000;

enum class UcHucStatus : uint8_t {
  Ok,
  NotSupported,   // this scheme has no such step (or no HuC here)
  NotReady,       // the firmware is not transferred, or the GSC step came before the GuC step
  Transport,      // AUTHENTICATE_HUC was refused or the CT request failed
  AuthTimeout,    // the status bit was not set within 100 ms
  Gsc,            // the GSC step failed: gsc_status() says why
};
const char* uc_huc_status_name(UcHucStatus status);

// I915_PARAM_HUC_STATUS (17): 0, 1, 2 or a negative errno.
enum class UcHucUserStatus : uint8_t { NotLoaded, Authenticated, ClearMediaOnly, NoDevice, Disabled, Missing, InvalidImage, NoMemory, LoadFailed };
// The value the getparam returns: 0, 1, 2, -ENODEV, -EOPNOTSUPP, -ENOPKG, -ENOEXEC, -ENOMEM, -EIO (Linux numbers).
int32_t uc_huc_user_status_value(UcHucUserStatus status);
// From the firmware's state, the result of its last fetch, the scheme, and whether the GSC confirmed the second authentication.
UcHucUserStatus uc_huc_user_status(UcFirmwareState state, UcFetchResult last_fetch, UcHucAuthScheme scheme, bool gsc_authenticated);

class UcHuc {
 public:
  UcHuc(driver::IRegisterSpace& gt, driver::ITimeSource& time, const UcPlatform& platform)
      : gt_(gt), time_(time), gen9_(uc_is_gen9(platform)), scheme_(uc_huc_auth_scheme(platform)) {}

  UcHucAuthScheme scheme() const { return scheme_; }
  // HUC_STATUS2 bit 7 (Gen9) or HUC_KERNEL_LOAD_INFO bit 0: the GuC authenticated the HuC.
  bool guc_authenticated();
  // The GGTT address AUTHENTICATE_HUC carries: buffer + css_offset + 128 + ucode_size.
  [[nodiscard]] static bool signature_ggtt(const UcFirmware& huc, uint32_t* out);

  // 7.5 "Authentication by the GuC" (after CT is up). `huc` must be Transferred (or Running after a resume); it becomes Running, or
  // LoadFailed on failure.
  [[nodiscard]] UcHucStatus authenticate_by_guc(UcCtChannel& ct, UcFirmware& huc);
  // 7.5 "Authentication by the GSC" (GucThenGsc only, after the GSC firmware is loaded and only once the GuC step succeeded).
  [[nodiscard]] UcHucStatus authenticate_by_gsc(UcGsc& gsc, const UcFirmware& huc);
  UcGscStatus gsc_status() const { return gsc_status_; }
  uint32_t pxp_status() const { return pxp_status_; }

 private:
  driver::IRegisterSpace& gt_;
  driver::ITimeSource& time_;
  const bool gen9_;
  const UcHucAuthScheme scheme_;
  UcGscStatus gsc_status_ = UcGscStatus::Ok;
  uint32_t pxp_status_ = 0;
};

}  // namespace hardware::intel_uc
