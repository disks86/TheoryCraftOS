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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspPrepare.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspRegisters.hpp"

namespace hardware::nv_gsp {
namespace {

using S = NvGspPrepareStatus;

// A split flush-address pair (GH100 and later, 5.2): high half first, the low write triggers; bits 7:0 are ignored.
void write_pair(driver::IRegisterSpace& bar0, uint32_t lo, uint32_t hi, uint64_t address) {
  bar0.write32(hi, static_cast<uint32_t>(address >> 32));
  bar0.write32(lo, static_cast<uint32_t>(address));
}

}  // namespace

const char* nv_gsp_prepare_status_name(NvGspPrepareStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Timeout: return "GPU firmware boot did not complete";
    case S::Wpr2Set: return "WPR2 still set: GPU reset needed";
    case S::DeviceDead: return "device reads all-ones";
    case S::OutOfMemory: return "out of memory";
    case S::AddressTooHigh: return "flush page address too high";
  }
  return "unknown";
}

NvGspPrepareStatus nv_gsp_wait_gfw_boot(const NvGspChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  if (!chip.booter()) return S::Ok;
  bool dead = false;
  const bool done = driver::IRegisterSpace::poll(time, kGfwBootTimeoutUs, kGfwBootPollUs, [&] {
    const uint32_t mask = bar0.read32(reg::kAonSecureScratchGroup05PrivLevelMask);
    if (mask == 0xffffffffu) [[unlikely]] {
      dead = true;
      return true;
    }
    if ((mask & 1u) == 0) return false;   // the progress register is not readable yet
    return reg::kGfwBootProgress.take(bar0.read32(reg::kAonSecureScratchGroup05_0)) == reg::kGfwBootCompleted;
  });
  if (dead) [[unlikely]] return S::DeviceDead;
  return done ? S::Ok : S::Timeout;
}

NvGspPrepareStatus nv_gsp_check_wpr2_clear(driver::IRegisterSpace& bar0) {
  const uint32_t hi = bar0.read32(reg::kWpr2AddrHi);
  if (hi == 0xffffffffu) [[unlikely]] return S::DeviceDead;
  return hi == 0 ? S::Ok : S::Wpr2Set;
}

NvGspPrepareStatus nv_gsp_program_flush_page(const NvGspChip& chip, driver::IRegisterSpace& bar0, uint64_t address) {
  switch (chip.family) {
    case NvGspFamily::Tu10x:
    case NvGspFamily::Tu11x:
      if (address >> 40) [[unlikely]] return S::AddressTooHigh;   // bits 39:8 only
      bar0.write32(reg::kNisoFlushSysmemAddr, static_cast<uint32_t>(address >> 8));
      return S::Ok;
    case NvGspFamily::Ga100:
    case NvGspFamily::Ga10x:
    case NvGspFamily::Ad10x:
      // Bits 63:40 in the 24-bit high field: every 64-bit address fits.
      bar0.write32(reg::kNisoFlushSysmemAddrHi, static_cast<uint32_t>(address >> 40));
      bar0.write32(reg::kNisoFlushSysmemAddr, static_cast<uint32_t>(address >> 8));
      return S::Ok;
    case NvGspFamily::Gh100:
      write_pair(bar0, reg::kFbhubPcieFlushSysmemLoGh100, reg::kFbhubPcieFlushSysmemHiGh100, address);
      return S::Ok;
    case NvGspFamily::Gb10x:
      // The primary pair and the egress pair must hold the same address.
      write_pair(bar0, reg::kHshubPcieFlushSysmemLoGb100, reg::kHshubPcieFlushSysmemHiGb100, address);
      write_pair(bar0, reg::kHshubEgPcieFlushSysmemLoGb100, reg::kHshubEgPcieFlushSysmemHiGb100, address);
      return S::Ok;
    case NvGspFamily::Gb20x:
      write_pair(bar0, reg::kFbhub0PcieFlushSysmemLoGb202, reg::kFbhub0PcieFlushSysmemHiGb202, address);
      return S::Ok;
  }
  return S::AddressTooHigh;
}

NvGspPrepareStatus NvGspFlushPage::setup(allocators::IAllocator& allocator, const NvGspChip& chip, driver::IRegisterSpace& bar0) {
  release();
  const driver::DmaZone zone = chip.turing() ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere;
  if (!page_.allocate(allocator, 4096, 4096, zone)) [[unlikely]] return S::OutOfMemory;
  const NvGspPrepareStatus status = program(chip, bar0);
  if (status != S::Ok) [[unlikely]] release();
  return status;
}

NvGspPrepareStatus NvGspFlushPage::program(const NvGspChip& chip, driver::IRegisterSpace& bar0) const {
  if (!page_.valid()) [[unlikely]] return S::OutOfMemory;
  return nv_gsp_program_flush_page(chip, bar0, page_.bus());
}

}  // namespace hardware::nv_gsp
