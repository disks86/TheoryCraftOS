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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Energy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Registers.hpp"

namespace hardware::intel_gen4 {

namespace {

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;

// 15.4 step 2 and 5: the fixed weights.
constexpr uint32_t kSdewValue = 0x15040D00, kCsiew0Value = 0x007F0000, kCsiew1Value = 0x1E220004, kCsiew2Value = 0x04000004;
constexpr uint32_t kEgValues[8] = {0x00007F00, 0x0000000E, 0x000E0000, 0x68000300, 0x42000000, 0x00140031, 0, 0};
constexpr uint32_t kEcrEnable = 0x80000019;

struct CoefficientRow {
  uint32_t c_m, t, m, c;
};
constexpr CoefficientRow kCoefficientRows[] = {
    {1, 1333, 301, 28664}, {1, 1067, 294, 24460}, {1, 800, 294, 25192},
    {0, 1333, 276, 27605}, {0, 1067, 276, 27605}, {0, 800, 231, 23784},
};

struct CodeValue {
  uint16_t code;
  uint32_t khz;
};
constexpr CodeValue kCsiCodes[] = {{0x00C, 3200000}, {0x00E, 3733000}, {0x010, 4267000}, {0x012, 4800000},
                                   {0x014, 5333000}, {0x016, 5867000}, {0x018, 6400000}};
constexpr CodeValue kDdrCodes[] = {{0x0C, 800000}, {0x10, 1066667}, {0x14, 1333333}, {0x18, 1600000}};

}  // namespace

uint32_t csi_bus_khz(uint16_t csipll0) {
  const uint16_t code = csipll0 & 0x3FF;
  for (const CodeValue& row : kCsiCodes)
    if (row.code == code) return row.khz;
  return 0;
}

uint32_t ddr_khz(uint16_t ddrmpll1) {
  const uint16_t code = ddrmpll1 & 0xFF;
  for (const CodeValue& row : kDdrCodes)
    if (row.code == code) return row.khz;
  return 0;
}

ChipsetCoefficients chipset_coefficients(uint32_t bus_khz, uint32_t memory_khz) {
  ChipsetCoefficients k;
  k.c_m = bus_khz <= 3200000u ? 0u : (bus_khz <= 4800000u ? 1u : 2u);
  k.t = (memory_khz + 500u) / 1000u;
  for (const CoefficientRow& row : kCoefficientRows) {
    if (row.c_m == k.c_m && row.t == k.t) {
      k.m = row.m;
      k.c = row.c;
      break;
    }
  }
  return k;
}

uint64_t graphics_static_formula(uint32_t state1, int32_t t, uint8_t fuse) {
  const int64_t temperature = t;
  int64_t corr = temperature > 80 ? temperature * 2349 + 135940
                                  : (temperature >= 50 ? temperature * 964 + 29317 : temperature * 301 + 1004);
  corr = corr * 150142 * int64_t{state1} / 10000 - 78642;
  const int64_t corr2 = (corr / 100000) * int64_t{fuse};
  const int64_t power = corr2 * int64_t{state1} / 10000 / 100;
  return power > 0 ? static_cast<uint64_t>(power) : 0u;
}

IntelGen4Energy::IntelGen4Energy(IntelGen4Mmio& mmio, Group group, bool mobile)
    : mmio_(mmio), ironlake_(group == Group::Ironlake), mobile_(mobile) {}

bool IntelGen4Energy::initialized() const {
  kernel::ScopedMutex lock(mutex_);
  return initialized_;
}

MemStatus IntelGen4Energy::initialize() {
  if (!ironlake_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  initialized_ = false;
  // Step 1.
  mmio_.write32(reg::kEcr, 0);
  if (mmio_.read32(reg::kEcr) == kAllOnes) [[unlikely]] return MemStatus::Dead;
  // Steps 2 and 3.
  mmio_.write32(reg::kSdew, kSdewValue);
  mmio_.write32(reg::kCsiew0, kCsiew0Value);
  mmio_.write32(reg::kCsiew1, kCsiew1Value);
  mmio_.write32(reg::kCsiew2, kCsiew2Value);
  for (uint32_t i = 0; i < 5; ++i) mmio_.write32(reg::kPewBase + 4 * i, 0);
  for (uint32_t i = 0; i < 3; ++i) mmio_.write32(reg::kDewBase + 4 * i, 0);
  // Step 4.
  for (uint32_t i = 0; i < kPoints; ++i) {
    const uint32_t pxvfreq = mmio_.read32(reg::kPxvfreqBase + 4 * i);
    if (pxvfreq == kAllOnes) [[unlikely]] return MemStatus::Dead;
    weights_[i] = energy_point_weight(i, pxvfreq);
  }
  for (uint32_t k = 0; k < 4; ++k) {
    const uint32_t packed = (uint32_t{weights_[4 * k]} << 24) | (uint32_t{weights_[4 * k + 1]} << 16) |
                            (uint32_t{weights_[4 * k + 2]} << 8) | weights_[4 * k + 3];
    mmio_.write32(reg::kPxwBase + 4 * k, packed);
  }
  // Steps 5 and 6.
  mmio_.write32(reg::kOgw0, 0);
  mmio_.write32(reg::kOgw1, 0);
  for (uint32_t i = 0; i < 8; ++i) mmio_.write32(reg::kEgBase + 4 * i, kEgValues[i]);
  for (uint32_t i = 0; i < 8; ++i) mmio_.write32(reg::kPxwlBase + 8 * i, 0);
  // Step 7.
  const uint32_t ecr = mmio_.read32(reg::kEcr);
  if (ecr == kAllOnes) [[unlikely]] return MemStatus::Dead;
  mmio_.write32(reg::kEcr, ecr | kEcrEnable);
  // Step 8 and the model inputs of the chipset estimate.
  // From here on a failure switches the monitor off again (step 1's write), so nothing is left counting for an estimate that is never made.
  const uint32_t fuse = mmio_.read32(reg::kLcfuse02);
  if (fuse == kAllOnes) [[unlikely]] {
    mmio_.write32(reg::kEcr, 0);
    return MemStatus::Dead;
  }
  fuse_ = static_cast<uint8_t>(fuse & 0xFF);
  const uint16_t csi = mmio_.read16(reg::kCsipll0), ddr = mmio_.read16(reg::kDdrmpll1);
  if (csi == 0xFFFF && ddr == 0xFFFF) [[unlikely]] {
    mmio_.write32(reg::kEcr, 0);
    return MemStatus::Dead;
  }
  coefficients_ = chipset_coefficients(csi_bus_khz(csi), ddr_khz(ddr));
  const MemStatus status = sample_locked();
  if (status != MemStatus::Ok) [[unlikely]] {
    mmio_.write32(reg::kEcr, 0);
    return status;
  }
  initialized_ = true;
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::sample_locked() {
  const uint32_t dmi = mmio_.read32(reg::kDmiec), ddr = mmio_.read32(reg::kDdrec), csi = mmio_.read32(reg::kCsiec);
  if (dmi == kAllOnes && ddr == kAllOnes && csi == kAllOnes) [[unlikely]] return MemStatus::Dead;
  chipset_total_ = uint64_t{dmi} + ddr + csi;
  chipset_stamp_us_ = mmio_.time().now_us();
  gfx_count_ = mmio_.read32(reg::kGfxec);
  gfx_stamp_us_ = mmio_.time().now_us();
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::take_samples() {
  if (!ironlake_) [[unlikely]] return MemStatus::Unsupported;
  kernel::ScopedMutex lock(mutex_);
  return sample_locked();
}

MemStatus IntelGen4Energy::chipset_locked(uint64_t* mw) {
  *mw = chipset_mw_;
  const uint64_t now = mmio_.time().now_us();
  const uint64_t dt_ms = (now - chipset_stamp_us_) / 1000u;
  if (dt_ms <= kMinIntervalUs / 1000u) return MemStatus::Ok;   // too soon: the previous value
  const uint32_t dmi = mmio_.read32(reg::kDmiec), ddr = mmio_.read32(reg::kDdrec), csi = mmio_.read32(reg::kCsiec);
  if (dmi == kAllOnes && ddr == kAllOnes && csi == kAllOnes) [[unlikely]] return MemStatus::Dead;
  const uint64_t total = uint64_t{dmi} + ddr + csi;
  if (total >= chipset_total_) chipset_mw_ = chipset_power_formula(coefficients_, total - chipset_total_, dt_ms);
  // (A total below the previous one is a counter that wrapped at an unknown width: the sample is only the new baseline.)
  chipset_total_ = total;
  chipset_stamp_us_ = now;
  *mw = chipset_mw_;
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::dynamic_locked(uint64_t* mw) {
  *mw = gfx_mw_;
  const uint64_t now = mmio_.time().now_us();
  const uint64_t dt_ms = (now - gfx_stamp_us_) / 1000u;
  if (dt_ms <= kMinIntervalUs / 1000u) return MemStatus::Ok;
  const uint32_t count = mmio_.read32(reg::kGfxec);
  if (count >= gfx_count_) gfx_mw_ = graphics_dynamic_formula(count - gfx_count_, dt_ms);
  gfx_count_ = count;
  gfx_stamp_us_ = now;
  *mw = gfx_mw_;
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::temperature_locked(int32_t* celsius) {
  *celsius = 0;
  const uint32_t tsfs = mmio_.read32(reg::kTsfs);
  if (tsfs == kAllOnes) [[unlikely]] return MemStatus::Dead;
  *celsius = mch_temperature_formula(tsfs, mmio_.read8(reg::kTr1));
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::static_locked(uint64_t* mw) {
  *mw = 0;
  const uint16_t memstat = mmio_.read16(reg::kMemstat);
  if (memstat == 0xFFFF) [[unlikely]] return MemStatus::Dead;
  const uint32_t point = (memstat >> 3) & 0x1F;
  if (point >= kPoints) [[unlikely]] return MemStatus::Invalid;   // MEMSTAT names a point PXVFREQ does not have
  const uint32_t pxvfreq = mmio_.read32(reg::kPxvfreqBase + 4 * point);
  if (pxvfreq == kAllOnes) [[unlikely]] return MemStatus::Dead;
  int32_t t = 0;
  const MemStatus status = temperature_locked(&t);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  *mw = graphics_static_formula(vid_to_voltage_code(pxvfreq_vid(pxvfreq), mobile_), t, fuse_);
  return MemStatus::Ok;
}

MemStatus IntelGen4Energy::chipset_power_mw(uint64_t* mw) {
  *mw = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return MemStatus::NotReady;
  return chipset_locked(mw);
}

MemStatus IntelGen4Energy::graphics_dynamic_mw(uint64_t* mw) {
  *mw = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return MemStatus::NotReady;
  return dynamic_locked(mw);
}

MemStatus IntelGen4Energy::mch_temperature(int32_t* celsius) {
  *celsius = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return MemStatus::NotReady;
  return temperature_locked(celsius);
}

MemStatus IntelGen4Energy::graphics_static_mw(uint64_t* mw) {
  *mw = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return MemStatus::NotReady;
  return static_locked(mw);
}

MemStatus IntelGen4Energy::graphics_power_mw(uint64_t* mw) {
  *mw = 0;
  kernel::ScopedMutex lock(mutex_);
  if (!initialized_) [[unlikely]] return MemStatus::NotReady;
  uint64_t dynamic = 0, fixed = 0;
  MemStatus status = dynamic_locked(&dynamic);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  status = static_locked(&fixed);
  if (status != MemStatus::Ok) [[unlikely]] return status;
  *mw = dynamic + fixed;
  return MemStatus::Ok;
}

uint8_t IntelGen4Energy::fuse() const {
  kernel::ScopedMutex lock(mutex_);
  return fuse_;
}

ChipsetCoefficients IntelGen4Energy::coefficients() const {
  kernel::ScopedMutex lock(mutex_);
  return coefficients_;
}

uint8_t IntelGen4Energy::weight(uint32_t point) const {
  kernel::ScopedMutex lock(mutex_);
  return point < kPoints ? weights_[point] : 0;
}

}  // namespace hardware::intel_gen4
