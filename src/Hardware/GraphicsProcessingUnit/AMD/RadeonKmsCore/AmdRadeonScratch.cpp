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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"

namespace hardware::amd_radeon {

namespace {

// ATOM S0 "connected" bits of each device; the bits cleared on disconnection (CRT and TV/CV: the whole type field).
struct AtomConnected {
  uint32_t device;
  uint32_t set;
  uint32_t clear;
};
constexpr AtomConnected kAtomConnected[] = {
    {device::kCrt1, atom_scratch::kS0Crt1Color, atom_scratch::kS0Crt1Mask},
    {device::kLcd1, atom_scratch::kS0Lcd1, atom_scratch::kS0Lcd1},
    {device::kTv1, 0, atom_scratch::kS0Tv1Mask},
    {device::kDfp1, atom_scratch::kS0Dfp1, atom_scratch::kS0Dfp1},
    {device::kCrt2, atom_scratch::kS0Crt2Color, atom_scratch::kS0Crt2Mask},
    {device::kLcd2, atom_scratch::kS0Lcd2, atom_scratch::kS0Lcd2},
    {device::kDfp6, atom_scratch::kS0Dfp6, atom_scratch::kS0Dfp6},
    {device::kDfp2, atom_scratch::kS0Dfp2, atom_scratch::kS0Dfp2},
    {device::kCv, 0, atom_scratch::kS0CvMask},
    {device::kDfp3, atom_scratch::kS0Dfp3, atom_scratch::kS0Dfp3},
    {device::kDfp4, atom_scratch::kS0Dfp4, atom_scratch::kS0Dfp4},
    {device::kDfp5, atom_scratch::kS0Dfp5, atom_scratch::kS0Dfp5},
};

// COMBIOS BIOS_4 "attached" bits (Combios companion section 7): set when connected, the field cleared when not.
uint32_t combios_attached(uint32_t device, TvKind tv, uint32_t* field) {
  switch (device) {
    case device::kCrt1: *field = 0x3; return 0x2;
    case device::kLcd1: *field = 0x4; return 0x4;
    case device::kDfp1: *field = 0x8; return 0x8;
    case device::kTv1: *field = 0x30; return tv == TvKind::Composite ? 0x10 : 0x20;
    case device::kCrt2: *field = 0x300; return 0x200;
    case device::kDfp2: *field = 0x800; return 0x800;
    default: *field = 0; return 0;
  }
}

// COMBIOS BIOS_5 bits 14:8: the output is driven by CRTC 2 (LCD1, CRT1, TV1, DFP1, CRT2, CV, DFP2 from bit 8 up).
uint32_t combios_crtc2_bit(uint32_t device) {
  switch (device) {
    case device::kLcd1: return 1u << 8;
    case device::kCrt1: return 1u << 9;
    case device::kTv1: return 1u << 10;
    case device::kDfp1: return 1u << 11;
    case device::kCrt2: return 1u << 12;
    case device::kCv: return 1u << 13;
    case device::kDfp2: return 1u << 14;
    default: return 0;
  }
}

// COMBIOS BIOS_6 DPMS-on request bit of a device's kind.
uint32_t combios_dpms_bit(uint32_t device) {
  switch (device) {
    case device::kLcd1:
    case device::kLcd2: return combios_scratch::kBios6DpmsOnLcd;
    case device::kCrt1:
    case device::kCrt2: return combios_scratch::kBios6DpmsOnCrt;
    case device::kTv1:
    case device::kCv: return combios_scratch::kBios6DpmsOnTv;
    case device::kDfp1:
    case device::kDfp2: return combios_scratch::kBios6DpmsOnDfp;
    default: return 0;
  }
}

}  // namespace

uint32_t AmdRadeonBiosScratch::reg(uint32_t index) const { return AmdRadeonBios::scratch_register(access_.chip(), index); }

uint32_t AmdRadeonBiosScratch::combios_active_bit(uint32_t device) {
  switch (device) {
    case device::kLcd1: return 0x1;
    case device::kCrt1: return 0x2;
    case device::kTv1: return 0x4;
    case device::kDfp1: return 0x8;
    case device::kCrt2: return 0x20;
    case device::kCv: return 0x40;
    case device::kDfp2: return 0x80;
    default: return 0;
  }
}

void AmdRadeonBiosScratch::initialize() {
  kernel::ScopedMutex guard(lock_);
  if (atom_) {
    uint32_t s2 = access_.read(reg(2));
    uint32_t s6 = access_.read(reg(6));
    s2 &= ~atom_scratch::kS2VriBrightEnable;
    s6 |= atom_scratch::kS6AccBlockDisplaySwitch;
    if (access_.chip().dce4()) s2 &= ~atom_scratch::kS2DeviceDpmsState;
    access_.write(reg(2), s2);
    access_.write(reg(6), s6);
    return;
  }
  access_.write(reg(0), access_.read(reg(0)) & ~combios_scratch::kBios0DriverBrightness);
  access_.write(reg(6), access_.read(reg(6)) | combios_scratch::kBios6DisplaySwitchingDisabled | combios_scratch::kBios6AccModeChange);
  access_.write(reg(7), access_.read(reg(7)) | combios_scratch::kBios7DriverLoaded);
}

void AmdRadeonBiosScratch::output_lock(bool lock) {
  kernel::ScopedMutex guard(lock_);
  uint32_t s6 = access_.read(reg(6));
  if (atom_) {
    s6 = lock ? (s6 | atom_scratch::kS6CriticalState) & ~atom_scratch::kS6AccMode : (s6 & ~atom_scratch::kS6CriticalState) | atom_scratch::kS6AccMode;
  } else {
    s6 = lock ? s6 | combios_scratch::kBios6DriverCritical : s6 & ~combios_scratch::kBios6DriverCritical;
  }
  access_.write(reg(6), s6);
}

void AmdRadeonBiosScratch::set_connected(uint32_t devices, bool connected, TvKind tv) {
  kernel::ScopedMutex guard(lock_);
  if (atom_) {
    uint32_t s0 = access_.read(reg(0)), s3 = access_.read(reg(3)), s6 = access_.read(reg(6));
    for (const AtomConnected& entry : kAtomConnected) {
      if ((devices & entry.device) == 0) continue;
      if (connected) {
        s0 |= entry.set;
        s3 |= entry.device;               // S3 active bits are the device bits
        s6 |= entry.device << 16;         // S6 accelerator request bits are the device bits shifted by 16
      } else {
        s0 &= ~entry.clear;
        s3 &= ~entry.device;
        s6 &= ~(entry.device << 16);
      }
    }
    access_.write(reg(0), s0);
    access_.write(reg(3), s3);
    access_.write(reg(6), s6);
    return;
  }
  uint32_t s4 = access_.read(reg(4));
  for (uint32_t bit = 1; bit <= device::kDfp5; bit <<= 1) {
    if ((devices & bit) == 0) continue;
    uint32_t field = 0;
    const uint32_t value = combios_attached(bit, tv, &field);
    s4 = (s4 & ~field) | (connected ? value : 0);
  }
  access_.write(reg(4), s4);
}

void AmdRadeonBiosScratch::set_crtc(uint32_t devices, uint32_t crtc) {
  kernel::ScopedMutex guard(lock_);
  if (atom_) {
    if (access_.chip().dce4()) return;   // DCE4 and later BIOSes do not read it
    uint32_t s3 = access_.read(reg(3));
    const uint32_t bits = (devices & device::kAll) << 16;
    s3 = (s3 & ~bits) | (crtc == 1 ? bits : 0);
    access_.write(reg(3), s3);
    return;
  }
  uint32_t s5 = access_.read(reg(5));
  for (uint32_t bit = 1; bit <= device::kDfp5; bit <<= 1) {
    const uint32_t on_crtc2 = (devices & bit) != 0 ? combios_crtc2_bit(bit) : 0;
    if (on_crtc2 == 0) continue;
    s5 = (s5 & ~on_crtc2) | (crtc == 1 ? on_crtc2 : 0);
  }
  access_.write(reg(5), s5);
}

void AmdRadeonBiosScratch::set_hw_i2c_busy(bool busy) {
  if (!atom_) return;
  kernel::ScopedMutex guard(lock_);
  const uint32_t s6 = access_.read(reg(6));
  access_.write(reg(6), busy ? s6 | atom_scratch::kS6HwI2cBusyState : s6 & ~atom_scratch::kS6HwI2cBusyState);
}

void AmdRadeonBiosScratch::set_backlight_level(uint8_t level) {
  if (!atom_) return;
  kernel::ScopedMutex guard(lock_);
  const uint32_t s2 = access_.read(reg(2));
  access_.write(reg(2), (s2 & ~atom_scratch::kS2CurrentBlLevelMask) | (uint32_t{level} << atom_scratch::kS2CurrentBlLevelShift));
}

uint8_t AmdRadeonBiosScratch::backlight_level() const {
  if (!atom_) return 0;
  return static_cast<uint8_t>((access_.read(reg(2)) & atom_scratch::kS2CurrentBlLevelMask) >> atom_scratch::kS2CurrentBlLevelShift);
}

uint32_t AmdRadeonBiosScratch::exchange_s3(uint32_t value) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t old = access_.read(reg(3));
  access_.write(reg(3), value);
  return old;
}

void AmdRadeonBiosScratch::set_dpms(uint32_t devices, bool on) {
  kernel::ScopedMutex guard(lock_);
  if (atom_) {
    if (access_.chip().dce4()) return;
    if ((devices & device::kAll) == 0) return;
    uint32_t s2 = access_.read(reg(2));
    s2 = on ? s2 & ~atom_scratch::kS2DeviceDpmsState : s2 | atom_scratch::kS2DeviceDpmsState;
    access_.write(reg(2), s2);
    return;
  }
  uint32_t s5 = access_.read(reg(5)), s6 = access_.read(reg(6));
  for (uint32_t bit = 1; bit <= device::kDfp5; bit <<= 1) {
    if ((devices & bit) == 0) continue;
    const uint32_t active = combios_active_bit(bit), request = combios_dpms_bit(bit);
    s5 = on ? s5 | active : s5 & ~active;
    s6 = on ? s6 | request : s6 & ~request;
  }
  access_.write(reg(5), s5);
  access_.write(reg(6), s6);
}

}  // namespace hardware::amd_radeon
