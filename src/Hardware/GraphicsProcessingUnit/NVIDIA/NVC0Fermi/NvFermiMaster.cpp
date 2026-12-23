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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

// Mirror offsets (4.2).
constexpr uint32_t kMirrorDeviceCaps = 0x07c;     // bit 5: extended tags supported
constexpr uint32_t kMirrorDeviceControl = 0x080;  // bit 8: extended tags enable
constexpr uint32_t kMirrorLinkStatus = 0x088;     // bits 17:16 current speed
constexpr uint32_t kMirrorTagLimit = 0x41c;       // bits 0x60 cleared without extended tags
constexpr uint32_t kMirrorLinkControl = 0x460;

constexpr uint32_t kFuseBlockBytes = 0x0f00;      // 0x021100-0x021fff

uint32_t mirror(uint32_t offset) { return reg::kPciMirror + offset; }

}  // namespace

uint32_t nvf_unit_enable_bit(NvFermiUnit unit) {
  switch (unit) {
    case NvFermiUnit::Msppp: return reg::kEnableMsppp;
    case NvFermiUnit::Ce0: return reg::kEnableCe0;
    case NvFermiUnit::Ce1: return reg::kEnableCe1;
    case NvFermiUnit::Pfifo: return reg::kEnablePfifo;
    case NvFermiUnit::Pgraph: return reg::kEnablePgraph;
    case NvFermiUnit::Pmu: return reg::kEnablePmu;
    case NvFermiUnit::Msvld: return reg::kEnableMsvld;
    case NvFermiUnit::Mspdec: return reg::kEnableMspdec;
  }
  return 0;
}

uint32_t nvf_unit_interrupt_bit(NvFermiUnit unit) {
  switch (unit) {
    case NvFermiUnit::Msppp: return reg::kIntrMsppp;
    case NvFermiUnit::Ce0: return reg::kIntrCe0;
    case NvFermiUnit::Ce1: return reg::kIntrCe1;
    case NvFermiUnit::Pfifo: return reg::kIntrPfifo;
    case NvFermiUnit::Pgraph: return reg::kIntrPgraph;
    case NvFermiUnit::Pmu: return reg::kIntrPmu;
    case NvFermiUnit::Msvld: return reg::kIntrMsvld;
    case NvFermiUnit::Mspdec: return reg::kIntrMspdec;
  }
  return 0;
}

NvFermiStatus nvf_pmc_enable_all(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPmcEnable, 0xffffffffu);
  (void)bar0.read32(reg::kPmcEnable);
  // 0xffffffff is also the value written, so the read-back says nothing; BOOT0 does (it is never all-ones on a present chip).
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  return NvFermiStatus::Ok;
}

void nvf_pmc_reset(driver::IRegisterSpace& bar0, uint32_t enable_mask) {
  bar0.update32(reg::kPmcEnable, enable_mask, 0);
  (void)bar0.read32(reg::kPmcEnable);
  bar0.update32(reg::kPmcEnable, enable_mask, enable_mask);
  (void)bar0.read32(reg::kPmcEnable);
}

void nvf_pmc_enable(driver::IRegisterSpace& bar0, uint32_t enable_mask, bool enabled) {
  bar0.update32(reg::kPmcEnable, enable_mask, enabled ? enable_mask : 0);
  (void)bar0.read32(reg::kPmcEnable);
}

void nvf_firmware_gate(driver::IRegisterSpace& bar0, bool open) { bar0.write32(reg::kPmcFirmwareGate, open ? 1u : 0u); }

void nvf_pbus_init(driver::IRegisterSpace& bar0) {
  bar0.write32(reg::kPbusIntr, 0xffffffffu);
  bar0.write32(reg::kPbusIntrEn, reg::kPbusIntrMmioFaults);
}

void nvf_privring_init(const NvFermiChip& chip, driver::IRegisterSpace& bar0) {
  bar0.update32(0x122310, 0x0003ffff, 0x00000800);
  if (chip.privring == NvFermiPrivringImpl::Gf100) {
    bar0.write32(0x12232c, 0x00100064);
    bar0.write32(0x122330, 0x00100064);
    bar0.write32(0x122334, 0x00100064);
    bar0.update32(0x122348, 0x0003ffff, 0x00000100);
  } else {
    bar0.update32(0x122348, 0x0003ffff, 0x00000100);
    bar0.update32(0x1223b0, 0x0003ffff, 0x00000fff);
  }
}

bool nvf_ptimer_compute(uint32_t crystal_khz, NvFermiTimerSetup* out) {
  if (crystal_khz == 0) [[unlikely]] return false;
  // Step 1: d = 1000000 / 32, n = f, m = 1; while n < 2d: n += n / m, m += 1. n at least doubles in the first round and never
  // shrinks afterwards, so the loop ends; the bound only guards the arithmetic.
  uint64_t d = 1000000u / 32u;
  uint64_t n = crystal_khz;
  uint64_t m = 1;
  while (n < 2 * d && m < 64) {
    n += n / m;
    m += 1;
  }
  // Step 2: remove common factors 5, then 2.
  while (n % 5 == 0 && d % 5 == 0) {
    n /= 5;
    d /= 5;
  }
  while (n % 2 == 0 && d % 2 == 0) {
    n /= 2;
    d /= 2;
  }
  // Step 3: fit both into 16 bits.
  while (n > 0xffff || d > 0xffff) {
    n >>= 1;
    d >>= 1;
  }
  out->multiplier_minus_one = static_cast<uint32_t>(m - 1);
  out->numerator = static_cast<uint32_t>(n);
  out->denominator = static_cast<uint32_t>(d);
  return true;
}

NvFermiStatus nvf_ptimer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz) {
  NvFermiTimerSetup setup;
  if (!nvf_ptimer_compute(crystal_khz, &setup)) [[unlikely]] return NvFermiStatus::BadArgument;
  bar0.write32(reg::kPtimerInputMultiplier, setup.multiplier_minus_one);
  bar0.write32(reg::kPtimerNumerator, setup.numerator);
  bar0.write32(reg::kPtimerDenominator, setup.denominator);
  return NvFermiStatus::Ok;
}

NvFermiStatus nvf_ptimer_read(driver::IRegisterSpace& bar0, uint64_t* time_ns) {
  for (uint32_t attempt = 0; attempt < 16; ++attempt) {
    const uint32_t high = bar0.read32(reg::kPtimerTime1);
    const uint32_t low = bar0.read32(reg::kPtimerTime0);
    const uint32_t again = bar0.read32(reg::kPtimerTime1);
    if (high != again) continue;
    if (high == 0xffffffffu && low == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
    *time_ns = (uint64_t{high} << 32) | low;
    return NvFermiStatus::Ok;
  }
  return NvFermiStatus::Timeout;
}

void nvf_ptimer_arm_alarm(driver::IRegisterSpace& bar0, uint64_t time_ns) {
  bar0.write32(reg::kPtimerAlarm, static_cast<uint32_t>(time_ns));
  bar0.write32(reg::kPtimerIntrEn, 1);
}

void nvf_ptimer_disarm_alarm(driver::IRegisterSpace& bar0) { bar0.write32(reg::kPtimerIntrEn, 0); }

NvFermiStatus nvf_fuse_read(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t* value) {
  if ((offset & 3u) != 0 || offset >= kFuseBlockBytes) [[unlikely]] return NvFermiStatus::BadArgument;
  const uint32_t gate = bar0.read32(reg::kFuseGate);
  const uint32_t control = bar0.read32(reg::kFuseControl);
  bar0.write32(reg::kFuseGate, gate | (1u << 11));
  bar0.write32(reg::kFuseControl, control | 1u);
  const uint32_t word = bar0.read32(reg::kFuseWords + offset);
  bar0.write32(reg::kFuseControl, control);
  bar0.write32(reg::kFuseGate, gate);
  if (gate == 0xffffffffu && control == 0xffffffffu && word == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  *value = word;
  return NvFermiStatus::Ok;
}

NvFermiEngineFuses nvf_engine_fuses(driver::IRegisterSpace& bar0) {
  NvFermiEngineFuses f;
  f.raw = bar0.read32(reg::kEngineFuses);
  f.display = (f.raw & 0x001u) != 0;
  f.mspdec_msppp = (f.raw & 0x002u) != 0;
  f.msvld = (f.raw & 0x004u) != 0;
  f.msenc = (f.raw & 0x008u) != 0;
  f.ce0 = (f.raw & 0x100u) != 0;
  f.ce1 = (f.raw & 0x200u) != 0;
  return f;
}

uint8_t nvf_usable_copy_engines(const NvFermiChip& chip, const NvFermiEngineFuses& fuses) {
  const uint8_t fused = static_cast<uint8_t>((fuses.ce0 ? kNvfCopyEngine0 : 0) | (fuses.ce1 ? kNvfCopyEngine1 : 0));
  return static_cast<uint8_t>(chip.copy_engines & ~fused);
}

NvFermiStatus nvf_speedo(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t* speedo) {
  return nvf_fuse_read(bar0, chip.id == NvFermiChipId::Gf117 ? 0x3a8u : 0x1ccu, speedo);
}

NvFermiStatus nvf_thermal_calibrated(driver::IRegisterSpace& bar0, bool* calibrated) {
  uint32_t value = 0;
  const NvFermiStatus status = nvf_fuse_read(bar0, 0x1a8, &value);
  if (status != NvFermiStatus::Ok) [[unlikely]] return status;
  *calibrated = value == 1;
  return NvFermiStatus::Ok;
}

void nvf_pcie_init(driver::IRegisterSpace& bar0, bool pcie) {
  if (pcie) {
    if ((bar0.read32(mirror(kMirrorDeviceCaps)) & (1u << 5)) != 0) {
      bar0.set_bits32(mirror(kMirrorDeviceControl), 1u << 8);
    } else {
      bar0.clear_bits32(mirror(kMirrorTagLimit), 0x60);
    }
  }
  if (nvf_pcie_current_speed(bar0) == NvFermiLinkSpeed::Gen2) bar0.set_bits32(reg::kPcieControl, 1u << 7);
}

NvFermiLinkSpeed nvf_pcie_current_speed(driver::IRegisterSpace& bar0) {
  const uint32_t field = (bar0.read32(mirror(kMirrorLinkStatus)) >> 16) & 3u;
  return static_cast<NvFermiLinkSpeed>(field);   // 0 is Unknown, 1-3 the three speeds
}

NvFermiLinkSpeed nvf_pcie_max_speed(driver::IRegisterSpace& bar0) {
  return (bar0.read32(mirror(kMirrorLinkControl)) & 0x3300u) == 0x2200u ? NvFermiLinkSpeed::Gen2 : NvFermiLinkSpeed::Gen1;
}

uint8_t nvf_pcie_version(driver::IRegisterSpace& bar0) { return static_cast<uint8_t>((bar0.read32(reg::kPcieControl) & 1u) + 1u); }

NvFermiStatus nvf_pcie_set_speed(driver::IRegisterSpace& bar0, NvFermiLinkSpeed speed) {
  if (speed == NvFermiLinkSpeed::Unknown) [[unlikely]] return NvFermiStatus::BadArgument;
  if (speed == NvFermiLinkSpeed::Gen3) [[unlikely]] return NvFermiStatus::Unsupported;
  const bool full = speed == NvFermiLinkSpeed::Gen2;
  if (full && nvf_pcie_max_speed(bar0) != NvFermiLinkSpeed::Gen2) [[unlikely]] return NvFermiStatus::Unsupported;
  bar0.update32(reg::kPcieControl, 1u << 7, full ? (1u << 7) : 0u);
  bar0.update32(mirror(kMirrorLinkControl), 0x30, full ? 0x20u : 0x10u);
  bar0.set_bits32(mirror(kMirrorLinkControl), 1u);
  return NvFermiStatus::Ok;
}

void nvf_msi_rearm(const NvFermiChip& chip, driver::IRegisterSpace& bar0) { bar0.write8(mirror(chip.msi_rearm), 0xff); }

}  // namespace hardware::nv_fermi
