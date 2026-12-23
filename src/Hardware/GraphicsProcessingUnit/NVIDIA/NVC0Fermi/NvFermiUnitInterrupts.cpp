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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUnitInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"

namespace hardware::nv_fermi {
namespace {

void add_privring(NvFermiPrivringReport* report, driver::IRegisterSpace& bar0, NvFermiStation station, uint32_t index, uint32_t base) {
  if (report->count >= kNvfPrivringMaxRecords) [[unlikely]] return;   // cannot happen: the three ranges hold 56 stations at most
  const uint32_t record = base + index * reg::kPrivringRecordStride;
  NvFermiPrivringError& e = report->errors[report->count++];
  e.station = station;
  e.index = static_cast<uint8_t>(index);
  e.address = bar0.read32(record);
  e.data = bar0.read32(record + 4);
  e.status = bar0.read32(record + 8);
}

// Walks the set bits of `bits` (station i at bit `first + i`), reading records for stations below `present`.
void walk_stations(NvFermiPrivringReport* report, driver::IRegisterSpace& bar0, uint32_t bits, uint32_t first, uint32_t stations,
                   uint32_t present, NvFermiStation station, uint32_t base) {
  for (uint32_t i = 0; i < stations; ++i) {
    if ((bits & (1u << (first + i))) == 0) continue;
    if (i < present) {
      add_privring(report, bar0, station, i, base);
    } else {
      ++report->beyond_count;
    }
  }
}

constexpr const char* kLtcReasons[16] = {"IDLE_ERROR_IQ", "IDLE_ERROR_CBC", "IDLE_ERROR_TSTG", "IDLE_ERROR_DSTG", "EVICTED_CB",
                                         "ILLEGAL_COMPSTAT", "BLOCKLINEAR_CB", "", "ECC_SEC_ERROR", "ECC_DED_ERROR", "DEBUG",
                                         "ATOMIC_TO_Z", "ILLEGAL_ATOMIC", "BLKACTIVITY_ERR", "", ""};

}  // namespace

uint32_t nvf_pmc_handled_mask(const NvFermiChip& chip, uint8_t copy_engines, bool display, bool video) {
  uint32_t mask = reg::kIntrPfifo | reg::kIntrPgraph | reg::kIntrPtimer | reg::kIntrGpioI2c | reg::kIntrLtc | reg::kIntrPbus |
                  reg::kIntrPrivring;
  const uint8_t ce = copy_engines & chip.copy_engines;
  mask |= (ce & kNvfCopyEngine0) ? reg::kIntrCe0 : 0u;
  mask |= (ce & kNvfCopyEngine1) ? reg::kIntrCe1 : 0u;
  mask |= chip.has_pmu() ? reg::kIntrPmu : 0u;
  mask |= display ? reg::kIntrPdisp : 0u;
  mask |= video ? (reg::kIntrMsppp | reg::kIntrMsvld | reg::kIntrMspdec) : 0u;
  return mask;
}

bool nvf_pbus_interrupt(driver::IRegisterSpace& bar0, NvFermiPbusReport* report) {
  *report = NvFermiPbusReport{};
  const uint32_t status = bar0.read32(reg::kPbusIntr) & bar0.read32(reg::kPbusIntrEn);
  report->status = status;
  if (status == 0) return false;
  const uint32_t faults = status & reg::kPbusIntrMmioFaults;
  if (faults != 0) {
    const uint32_t address = bar0.read32(reg::kMmioFaultAddress);
    report->mmio_fault = true;
    report->fault_causes = faults;
    report->fault_address = address & 0x00fffffcu;
    report->fault_write = (address & 2u) != 0;
    report->fault_data = bar0.read32(reg::kMmioFaultData);
    bar0.write32(reg::kMmioFaultAddress, 0);
    bar0.write32(reg::kPbusIntr, faults);
  }
  const uint32_t other = status & ~reg::kPbusIntrMmioFaults;
  if (other != 0) {
    bar0.clear_bits32(reg::kPbusIntrEn, other);
    report->disabled = other;
  }
  return true;
}

NvFermiStatus nvf_privring_interrupt(driver::IRegisterSpace& bar0, driver::ITimeSource& time, NvFermiPrivringReport* report) {
  *report = NvFermiPrivringReport{};
  const uint32_t status0 = bar0.read32(reg::kPrivringIntr0);
  const uint32_t status1 = bar0.read32(reg::kPrivringIntr1);
  report->status0 = status0;
  report->status1 = status1;
  if (status0 == 0 && status1 == 0) return NvFermiStatus::Ok;
  if (status0 == 0xffffffffu && status1 == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;
  const uint32_t hubs = bar0.read32(reg::kPrivringHubCount);
  const uint32_t rops = bar0.read32(reg::kPrivringRopCount);
  const uint32_t gpcs = bar0.read32(reg::kPrivringGpcCount);
  walk_stations(report, bar0, status0, 8, 8, hubs, NvFermiStation::Hub, reg::kPrivringHubRecord);
  walk_stations(report, bar0, status0, 16, 16, rops, NvFermiStation::Rop, reg::kPrivringRopRecord);
  walk_stations(report, bar0, status1, 0, 32, gpcs, NvFermiStation::Gpc, reg::kPrivringGpcRecord);
  bar0.update32(reg::kPrivringCommand, 0x3f, 0x02);
  if (!bar0.poll32(reg::kPrivringCommand, 0x3f, 0, time, kNvfWaitUs, kNvfPollIntervalUs)) [[unlikely]] return NvFermiStatus::Timeout;
  return NvFermiStatus::Ok;
}

bool nvf_ptimer_interrupt(driver::IRegisterSpace& bar0, uint32_t* other) {
  const uint32_t status = bar0.read32(reg::kPtimerIntr);
  *other = status & ~1u;
  if ((status & 1u) == 0) return false;
  bar0.write32(reg::kPtimerIntr, 1);
  return true;
}

bool nvf_gpio_interrupt(driver::IRegisterSpace& bar0, NvFermiGpioReport* report) {
  *report = NvFermiGpioReport{};
  const uint32_t low = bar0.read32(reg::kGpioIntrLow);
  const uint32_t low_pending = low & bar0.read32(reg::kGpioIntrEnLow);
  const uint32_t high = bar0.read32(reg::kGpioIntrHigh);
  const uint32_t high_pending = high & bar0.read32(reg::kGpioIntrEnHigh);
  const uint32_t aux = bar0.read32(reg::kAuxIntr);
  const uint32_t aux_pending = aux & bar0.read32(reg::kAuxIntrEn);
  // Each status word: bits 15:0 = line went high, bits 31:16 = line went low; the high word covers lines 16-31.
  report->rising = (low_pending & 0xffffu) | ((high_pending & 0xffffu) << 16);
  report->falling = (low_pending >> 16) | (high_pending & 0xffff0000u);
  report->aux = aux_pending;
  if (low != 0) bar0.write32(reg::kGpioIntrLow, low);
  if (high != 0) bar0.write32(reg::kGpioIntrHigh, high);
  if (aux != 0) bar0.write32(reg::kAuxIntr, aux);
  return (low_pending | high_pending | aux_pending) != 0;
}

bool nvf_ltc_interrupt(driver::IRegisterSpace& bar0, NvFermiLtcReport* report) {
  *report = NvFermiLtcReport{};
  const uint32_t mask = bar0.read32(reg::kPmcIntrPmfb);
  report->ltc_mask = mask;
  if (mask == 0) return false;
  const uint32_t slices = bar0.read32(reg::kLtcSlicesPerLtc) >> 28;
  for (uint32_t ltc = 0; ltc < 32; ++ltc) {
    if ((mask & (1u << ltc)) == 0) continue;
    for (uint32_t slice = 0; slice < slices; ++slice) {
      const uint32_t address = reg::kLtcSliceBase + ltc * reg::kLtcStride + slice * reg::kLtcSliceStride + reg::kLtcSliceIntr;
      const uint32_t value = bar0.read32(address);
      const uint16_t reasons = static_cast<uint16_t>(value & 0xffffu);
      report->all_reasons |= reasons;
      if (reasons != 0) {
        if (report->count < kNvfLtcMaxRecords) {
          report->errors[report->count++] = NvFermiLtcError{static_cast<uint8_t>(ltc), static_cast<uint8_t>(slice), reasons};
        } else {
          ++report->dropped;
        }
      }
      bar0.write32(address, value);
    }
  }
  return true;
}

const char* nvf_ltc_reason_name(uint32_t bit) { return bit < 16 ? kLtcReasons[bit] : ""; }

}  // namespace hardware::nv_fermi
