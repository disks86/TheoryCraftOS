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

// AGP set-up of R100 to R420-class boards (docs/Hardware/AMD/RadeonKmsCore.Platform.md 1 and 1.1): the 32 MiB aperture minimum, the
// supported mode bits (with the chip's AGP_STATUS up to RV350), the default rate for AGP 2.0 and 3.0, the generated quirk list, a
// user-forced rate and its range check, the mode word given to the bridge, the GTT as the aperture, the AGP_CNTL workaround before R200,
// and the re-enable on resume.
//
// The AGP bridge belongs to the platform (the host bridge's GART driver): this unit reaches it through IAmdRadeonAgpBridge and decides
// every value it is given.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {

namespace agp {
inline constexpr uint64_t kMinimumAperture = 32ull << 20;
inline constexpr uint32_t kV3Mode = 0x8;            // AGP 3.0 signalling
inline constexpr uint32_t kRateBitsAndFastWrite = 0x17;
inline constexpr uint32_t kFastWrite = 0x10;
inline constexpr uint32_t kCntlWorkaround = 0x000e0000;   // AGP_CNTL bits 19:17 before R200
inline constexpr uint16_t kAtiVendor = 0x1002;
inline constexpr int32_t kForceOff = -1;            // the user option value that turns AGP off
}  // namespace agp

// One quirk entry (1.1).
struct AgpQuirk {
  uint16_t host_vendor, host_device;
  uint16_t gpu_vendor, gpu_device;
  uint16_t subsystem_vendor, subsystem_device;
  uint8_t rate;
};
// The quirk table of the companion, in its order.
ArrayView<const AgpQuirk> agp_quirks();

struct AgpBridgeInfo {
  uint32_t mode = 0;               // the bridge's mode word (its AGP status)
  uint64_t aperture_base = 0;
  uint64_t aperture_bytes = 0;
  uint16_t host_vendor = 0, host_device = 0;
};

class IAmdRadeonAgpBridge {
 public:
  // Acquires the bridge and reads its information. False: no usable bridge.
  [[nodiscard]] virtual bool acquire(AgpBridgeInfo* out) = 0;
  // Enables the bridge with the mode word. False: it refused.
  [[nodiscard]] virtual bool enable(uint32_t mode) = 0;
  virtual void release() = 0;

 protected:
  IAmdRadeonAgpBridge() = default;
  ~IAmdRadeonAgpBridge() = default;
};

enum class AgpStatus : uint8_t {
  Ok,
  NotAgp,        // the chip is not on AGP
  Disabled,      // the user turned AGP off (-1)
  NoBridge,      // the bridge could not be acquired
  SmallAperture, // under 32 MiB: the GPU's own PCI GART is used
  EnableFailed,  // the bridge refused the mode
  NotEnabled,    // resume before a successful set-up
};
const char* agp_status_name(AgpStatus status);

// Steps 2 to 6 as pure functions.
// Step 2: the supported mode bits. `agp_status`: the chip's AGP_STATUS (read only up to RV350).
uint32_t agp_supported_mode(const AmdRadeonChip& chip, uint32_t agp_status, uint32_t bridge_mode);
// Step 3: the default rate (1, 2, 4 or 8) for the supported bits.
uint32_t agp_default_rate(uint32_t mode);
// Step 4: the rate of the last quirk that matches, or 0.
uint32_t agp_quirk_rate(uint16_t host_vendor, uint16_t host_device, uint16_t gpu_device, uint16_t subsystem_vendor, uint16_t subsystem_device);
// Step 5: whether a user-forced rate is valid for the mode (a power of two, 4 to 8 for AGP 3.0, 1 to 4 for AGP 2.0).
bool agp_forced_rate_valid(uint32_t mode, int32_t rate);
// Step 6: the mode word for the rate (the rate bits and fast writes cleared first; fast writes stay off).
uint32_t agp_mode_word(uint32_t mode, uint32_t rate);

struct AgpSetup {
  uint32_t mode = 0;     // the word given to the bridge
  uint32_t rate = 0;     // 1, 2, 4 or 8
  bool quirk = false;    // a quirk chose the rate
  bool forced = false;   // the user's rate was used
  bool forced_invalid = false;   // a forced rate was refused and the default used
  AgpAperture gtt;       // step 7
};

class AmdRadeonAgp {
 public:
  AmdRadeonAgp(AmdRadeonRegisterAccess& access, IAmdRadeonAgpBridge& bridge) : access_(access), bridge_(bridge) {}

  // Steps 1 to 8. `forced_rate`: the user option (0 none, -1 AGP off, else a rate). On anything but Ok the bridge is released and the
  // board uses its PCI GART.
  [[nodiscard]] AgpStatus init(int32_t forced_rate, AgpSetup* out);
  // Step 9: the bridge enabled again with the same mode (only the bridge: the chip's registers are the family resume's).
  [[nodiscard]] AgpStatus resume();
  bool enabled() const { return enabled_; }
  const AgpSetup& setup() const { return setup_; }

 private:
  AmdRadeonRegisterAccess& access_;
  IAmdRadeonAgpBridge& bridge_;
  AgpSetup setup_;
  bool enabled_ = false;
};

}  // namespace hardware::amd_radeon
