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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGpio.hpp"

namespace hardware::nv_kepler {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;

// The status word's layout of 5.8 for 16 lines: bits 15:0 high edges, bits 31:16 low edges.
constexpr uint32_t pair_bits(uint32_t lines16, bool rising, bool falling) {
  return (rising ? lines16 : 0u) | (falling ? lines16 << 16 : 0u);
}

}  // namespace

NvKeplerStatus nvk_gpio_intr(driver::IRegisterSpace& bar0, NvKeplerGpioIntr* out) {
  if (out == nullptr) [[unlikely]] return NvKeplerStatus::BadArgument;
  const uint32_t status0 = bar0.read32(kNvKeplerGpioIntr0);
  const uint32_t status1 = bar0.read32(kNvKeplerGpioIntr1);
  const uint32_t aux_status = bar0.read32(kNvKeplerAuxIntr);
  if (status0 == kAllOnes || status1 == kAllOnes || aux_status == kAllOnes) [[unlikely]] return NvKeplerStatus::DeviceLost;
  const uint32_t low = status0 & bar0.read32(kNvKeplerGpioIntrEn0);
  const uint32_t high = status1 & bar0.read32(kNvKeplerGpioIntrEn1);
  const uint32_t aux = aux_status & bar0.read32(kNvKeplerAuxIntrEn);
  if (low != 0) bar0.write32(kNvKeplerGpioIntr0, low);
  if (high != 0) bar0.write32(kNvKeplerGpioIntr1, high);
  if (aux != 0) bar0.write32(kNvKeplerAuxIntr, aux);
  NvKeplerGpioIntr r;
  r.rising = (low & 0xffffu) | ((high & 0xffffu) << 16);
  r.falling = (low >> 16) | ((high >> 16) << 16);
  r.aux = aux;
  *out = r;
  return NvKeplerStatus::Ok;
}

void nvk_gpio_intr_enable(driver::IRegisterSpace& bar0, uint32_t lines, bool rising, bool falling, bool enable) {
  const uint32_t bits0 = pair_bits(lines & 0xffffu, rising, falling);
  const uint32_t bits1 = pair_bits(lines >> 16, rising, falling);
  if (bits0 != 0) bar0.update32(kNvKeplerGpioIntrEn0, bits0, enable ? bits0 : 0u);
  if (bits1 != 0) bar0.update32(kNvKeplerGpioIntrEn1, bits1, enable ? bits1 : 0u);
}

}  // namespace hardware::nv_kepler
