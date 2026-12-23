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

// The BIOS scratch registers as the driver keeps them for the video BIOS (docs/Hardware/AMD/RadeonKmsCore.md 7.5 and 12.5, Combios
// companion section 7, and the ATOM_S0 to ATOM_S7 bits of AtomBios.Constants.md): the start-up values, the "driver critical" / output
// lock around a mode set, and the connected, active, CRTC and DPMS bits of each display device after detection and DPMS changes.
// Save and restore around suspend and reset are AmdRadeonBios::save_scratch / restore_scratch.
//
// Devices are named by the ATOM device bits (the same mask the COMBIOS code uses): CRT1 0x1, LCD1 0x2, TV1 0x4, DFP1 0x8, CRT2 0x10,
// LCD2 0x20, DFP6 0x40, DFP2 0x80, CV 0x100, DFP3 0x200, DFP4 0x400, DFP5 0x800.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::amd_radeon {

namespace device {
inline constexpr uint32_t kCrt1 = 0x1, kLcd1 = 0x2, kTv1 = 0x4, kDfp1 = 0x8, kCrt2 = 0x10, kLcd2 = 0x20, kDfp6 = 0x40, kDfp2 = 0x80,
                          kCv = 0x100, kDfp3 = 0x200, kDfp4 = 0x400, kDfp5 = 0x800;
inline constexpr uint32_t kAll = 0xfff;
}  // namespace device

// COMBIOS scratch bits (Combios companion section 7).
namespace combios_scratch {
inline constexpr uint32_t kBios0DriverBrightness = 0x4000000;
inline constexpr uint32_t kBios6DisplaySwitchingDisabled = 0x40000000, kBios6AccModeChange = 0x4, kBios6DriverCritical = 0x8000000;
inline constexpr uint32_t kBios7DriverLoaded = 0x1000;
inline constexpr uint32_t kBios6DpmsOnLcd = 0x100000, kBios6DpmsOnCrt = 0x200000, kBios6DpmsOnTv = 0x400000, kBios6DpmsOnDfp = 0x800000;
}  // namespace combios_scratch

// ATOM scratch bits (AtomBios.Constants.md).
namespace atom_scratch {
inline constexpr uint32_t kS2VriBrightEnable = 0x20000000, kS2DeviceDpmsState = 0x10000, kS2CurrentBlLevelMask = 0xff00,
                          kS2CurrentBlLevelShift = 8;
inline constexpr uint32_t kS6AccMode = 0x10, kS6CriticalState = 0x100, kS6HwI2cBusyState = 0x200, kS6AccBlockDisplaySwitch = 0x20000000;
inline constexpr uint32_t kS0Crt1Color = 0x2, kS0Crt1Mask = 0x3, kS0Crt2Color = 0x200, kS0Crt2Mask = 0x300, kS0Tv1Mask = 0x4c00,
                          kS0CvMask = 0x3000, kS0Dfp1 = 0x10000, kS0Dfp2 = 0x20000, kS0Lcd1 = 0x40000, kS0Lcd2 = 0x80000,
                          kS0Dfp6 = 0x100000, kS0Dfp3 = 0x200000, kS0Dfp4 = 0x400000, kS0Dfp5 = 0x800000;
}  // namespace atom_scratch

enum class TvKind : uint8_t { Composite, SVideo };

// One per device. Every change is a read-modify-write of whole scratch registers under one lock, so two encoders updating at once
// cannot lose each other's bits.
class AmdRadeonBiosScratch {
 public:
  AmdRadeonBiosScratch(AmdRadeonRegisterAccess& access, bool atom) : access_(access), atom_(atom) {}

  // Driver start-up. ATOM: the BIOS keeps the backlight (S2 VRI_BRIGHT_ENABLE cleared), mode switching is blocked (S6
  // ACC_BLOCK_DISPLAY_SWITCH), and on DCE4 and later the DPMS state is cleared. COMBIOS: BIOS_0 DRIVER_BRIGHTNESS_EN cleared, BIOS_6
  // DISPLAY_SWITCHING_DIS and ACC_MODE_CHANGE set, BIOS_7 DRV_LOADED set.
  void initialize();
  // Around a group of table calls that reprogram outputs: ATOM S6 CRITICAL_STATE set and ACC_MODE cleared (unlock: the reverse);
  // COMBIOS BIOS_6 DRIVER_CRITICAL.
  void output_lock(bool lock);
  // After detection: the connected bits of `devices` (ATOM: S0 connected, S3 active and S6 accelerator request; COMBIOS: BIOS_4).
  // A connected TV records `tv` on COMBIOS; on ATOM the TV and CV type bits of S0 are only cleared on disconnection.
  void set_connected(uint32_t devices, bool connected, TvKind tv = TvKind::SVideo);
  // After a mode set: which CRTC drives `devices` (CRTC 0 or 1; ATOM S3 CRTC bits before DCE4 only, COMBIOS BIOS_5 bits 14:8).
  void set_crtc(uint32_t devices, uint32_t crtc);
  // After DPMS: ATOM S2 DPMS state (set when off; before DCE4 only); COMBIOS BIOS_5 active bits and BIOS_6 DPMS-on request.
  void set_dpms(uint32_t devices, bool on);
  // LegacyDisplay 10.1 step 1 and 10.2 step 1: ATOM S6 HW_I2C_BUSY_STATE around a hardware I2C transfer (ATOM boards only; nothing on a
  // COMBIOS board).
  void set_hw_i2c_busy(bool busy);
  // 12.5 and Platform 4: the backlight level the BIOS keeps in BIOS_2 bits 15:8 (ATOM boards; nothing on a COMBIOS board).
  void set_backlight_level(uint8_t level);
  // The level now in BIOS_2 bits 15:8 (0 on a COMBIOS board).
  uint8_t backlight_level() const;
  // The encoder tables that read BIOS_3 for the device they drive (EnableYUV, the RS690 DVOOutputControl): `value` is written and the
  // old contents returned, so the caller can put them back with a second call. Under the same lock as the other updates.
  uint32_t exchange_s3(uint32_t value);

  // The bit of BIOS_5 (COMBIOS) a device's "active" state uses; 0 for devices COMBIOS does not record.
  static uint32_t combios_active_bit(uint32_t device);

 private:
  uint32_t reg(uint32_t index) const;

  AmdRadeonRegisterAccess& access_;
  bool atom_;
  kernel::Mutex lock_;
};

}  // namespace hardware::amd_radeon
