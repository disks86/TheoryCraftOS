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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"

namespace hardware::nv_nv50 {
namespace {

using U = Nv50IntrUnit;
using E = Nv50Engine;

// INTR_0 bits (5.1).
constexpr uint32_t kIntrMpeg = 1u << 0, kIntrFifo = 1u << 8, kIntrGraph = 1u << 12, kIntrCrypt = 1u << 14, kIntrBsp = 1u << 15,
                   kIntrVp = 1u << 17, kIntrPmu = 1u << 18, kIntrTherm = 1u << 19, kIntrTimer = 1u << 20, kIntrGpio = 1u << 21,
                   kIntrCe0 = 1u << 22, kIntrDisplay = 1u << 26, kIntrBus = 1u << 28, kIntrSoftware = 1u << 31;

struct Claim {
  Nv50IntrUnits units = 0;
  uint32_t claimed = 0;
  void add(uint32_t intr0, uint32_t bit, bool present, U unit) {
    const bool pending = (intr0 & bit) != 0;
    if (pending && present) units |= nv50_intr_bit(unit), claimed |= bit;
  }
};

}  // namespace

void nv50_pmc_init(driver::IRegisterSpace& bar0) {
  bar0.write32(kPmcEnable, 0xffffffff);
  bar0.write32(kPmcIntrEn, 0);
  bar0.write32(kPbusIntr, 0xffffffff);
  bar0.write32(kPbusIntrEn, kPbusIntrEnInit);
}

bool nv50_engine_enable(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50Engine engine, bool enable) {
  const uint32_t bits = chip.enable_bits(engine);
  if (bits == 0) [[unlikely]] return false;
  (void)bar0.update32(kPmcEnable, bits, enable ? bits : 0);
  (void)bar0.read32(kPmcEnable);
  return true;
}

bool nv50_engine_reset(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50Engine engine) {
  const uint32_t bits = chip.enable_bits(engine);
  if (bits == 0) [[unlikely]] return false;
  (void)bar0.update32(kPmcEnable, bits, 0);
  (void)bar0.update32(kPmcEnable, bits, bits);
  (void)bar0.read32(kPmcEnable);
  return true;
}

Nv50IntrDecode nv50_intr_decode(const Nv50Chip& chip, Nv50EngineSet engines, uint32_t intr0) {
  Claim c;
  c.add(intr0, kIntrMpeg, nv50_has(engines, E::Pmpeg), U::Pmpeg);
  c.add(intr0, kIntrMpeg, nv50_has(engines, E::Msppp), U::Msppp);
  c.add(intr0, kIntrFifo, nv50_has(engines, E::Pfifo), U::Pfifo);
  c.add(intr0, kIntrGraph, nv50_has(engines, E::Pgraph), U::Pgraph);
  c.add(intr0, kIntrCrypt, nv50_has(engines, E::Pcrypt), U::Pcrypt);
  c.add(intr0, kIntrCrypt, nv50_has(engines, E::Sec), U::Sec);
  c.add(intr0, kIntrBsp, nv50_has(engines, E::Pbsp), U::Pbsp);
  c.add(intr0, kIntrBsp, nv50_has(engines, E::Msvld), U::Msvld);
  c.add(intr0, kIntrVp, nv50_has(engines, E::Pvp), U::Pvp);
  c.add(intr0, kIntrVp, nv50_has(engines, E::Mspdec), U::Mspdec);
  c.add(intr0, kIntrPmu, chip.gt215_family && nv50_has(engines, E::Pmu), U::Pmu);
  c.add(intr0, kIntrTherm, chip.gt215_family, U::Therm);
  c.add(intr0, kIntrTimer, true, U::Timer);
  c.add(intr0, kIntrGpio, true, U::Gpio);
  c.add(intr0, kIntrCe0, chip.gt215_family && nv50_has(engines, E::Ce0), U::Ce0);
  c.add(intr0, kIntrDisplay, nv50_has(engines, E::Display), U::Display);
  c.add(intr0, kIntrBus, true, U::Bus);
  c.add(intr0, kIntrSoftware, true, U::Software);
  Nv50IntrDecode d;
  d.units = c.units;
  if (intr0 & chip.fb_fault_mask) d.units |= nv50_intr_bit(U::FbFault);
  d.unclaimed = intr0 & ~c.claimed;
  return d;
}

uint32_t nv50_intr_disarm(driver::IRegisterSpace& bar0) {
  bar0.write32(kPmcIntrEn, 0);
  (void)bar0.read32(kPmcIntrEn);
  return bar0.read32(kPmcIntr);
}

bool nv50_intr_rearm(const Nv50Chip& chip, driver::IRegisterSpace& bar0, bool msi) {
  bar0.write32(kPmcIntrEn, 1);
  if (!msi) return true;
  return nv50_msi_rearm_through_mirror(chip, bar0);
}

bool nv50_pbus_intr(driver::IRegisterSpace& bar0, INv50ThermalAlarm* thermal, Nv50PbusReport* report) {
  Nv50PbusReport r;
  const uint32_t enabled = bar0.read32(kPbusIntrEn);
  r.status = bar0.read32(kPbusIntr) & enabled;
  if (r.status == 0) {
    if (report) *report = r;
    return false;
  }
  uint32_t left = r.status;
  if (left & kPbusIntrMmioFault) {
    const uint32_t address = bar0.read32(kPbusMmioFaultAddr);
    r.mmio_fault = true;
    r.fault_address = address & 0x00fffffc;
    r.fault_write = (address & 2) != 0;
    r.fault_data = bar0.read32(kPbusMmioFaultData);
    bar0.write32(kPbusIntr, kPbusIntrMmioFault);
    left &= ~kPbusIntrMmioFault;
  }
  if (left & kPbusIntrTherm) {
    if (thermal) thermal->thermal_alarm();
    r.thermal = true;
    bar0.write32(kPbusIntr, kPbusIntrTherm);
    left &= ~kPbusIntrTherm;
  }
  if (left) {
    r.disabled = left;
    bar0.write32(kPbusIntrEn, enabled & ~left);
  }
  if (report) *report = r;
  return true;
}

bool nv50_gpio_intr(const Nv50Chip& chip, driver::IRegisterSpace& bar0, Nv50GpioEvents* events) {
  Nv50GpioEvents e;
  const uint32_t low = bar0.read32(kGpioIntr0) & bar0.read32(kGpioIntrEn0);
  if (low) bar0.write32(kGpioIntr0, low);
  uint32_t high = 0;
  if (chip.gpio_lines > 16) {
    high = bar0.read32(kGpioIntr1) & bar0.read32(kGpioIntrEn1);
    if (high) bar0.write32(kGpioIntr1, high);
  }
  // Bits 15:0 = the line went high, bits 31:16 = it went low (5.6).
  e.rising = (low & 0xffff) | ((high & 0xffff) << 16);
  e.falling = (low >> 16) | ((high >> 16) << 16);
  if (events) *events = e;
  return (low | high) != 0;
}

bool nv50_gpio_intr_enable(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t line, bool enable) {
  if (line >= chip.gpio_lines) [[unlikely]] return false;
  const uint32_t reg = line < 16 ? kGpioIntrEn0 : kGpioIntrEn1;
  const uint32_t bits = 0x00010001u << (line & 15);
  (void)bar0.update32(reg, bits, enable ? bits : 0);
  return true;
}

}  // namespace hardware::nv_nv50
