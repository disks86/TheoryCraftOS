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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCpDebug.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisters.hpp"

namespace hardware::adreno_gmu {
namespace {

// The A7xx chips with a BV and an LPAC pipe (concurrent binning): every A7xx except the A702, which is an A6xx-style core in the A7xx numbering.
bool has_bv(const ChipInfo& chip) { return generation(chip) == Generation::A7xx && !is_a610_family(chip); }

// The ADDR register of a port on A6xx/A7xx (DATA is ADDR + 1), or 0 when the chip lacks it.
uint32_t port_address(const ChipInfo& chip, CpDebugPort port) {
  using namespace reg::gpu;
  const Generation gen = generation(chip);
  if (gen != Generation::A6xx && gen != Generation::A7xx) [[unlikely]] return 0;
  const bool bv = has_bv(chip);
  switch (port) {
    case CpDebugPort::SqeStat: return kCpSqeStatAddr;
    case CpDebugPort::UcodeDbg: return kCpSqeUcodeDbgAddr;
    case CpDebugPort::Roq: return kCpRoqDbgAddr;
    case CpDebugPort::MemPool: return kCpMemPoolDbgAddr;
    case CpDebugPort::BvSqeStat: return bv ? kCpBvSqeStatAddr : 0;
    case CpDebugPort::BvUcodeDbg: return bv ? kCpBvSqeUcodeDbgAddr : 0;
    case CpDebugPort::LpacSqeStat: return bv ? kCpSqeAcStatAddr : 0;
    case CpDebugPort::LpacUcodeDbg: return bv ? kCpSqeAcUcodeDbgAddr : 0;
    case CpDebugPort::BvMemPool: return bv ? kCpBvMemPoolDbgAddr : 0;
  }
  return 0;
}

void read_words(AdrenoGmuRegisterMap& map, uint32_t address, ArrayView<uint32_t> out) {
  map.gpu_write(address, 0);
  for (uint32_t& word : out) word = map.gpu_read(address + 1);
}

void set_bit(AdrenoGmuRegisterMap& map, uint32_t reg, uint32_t bit, bool on) {
  const uint32_t value = map.gpu_read(reg);
  map.gpu_write(reg, on ? (value | bit) : (value & ~bit));
}

}  // namespace

uint32_t aperture_value(Generation generation, CpPipe pipe, int32_t slice) {
  const uint32_t id = static_cast<uint32_t>(pipe);
  if (generation == Generation::A8xx) {
    uint32_t value = (id & 0xf) << 12;
    if (slice >= 0) value |= ((static_cast<uint32_t>(slice) & 0x7) << 16) | (1u << 23);
    return value;
  }
  return (id & 0x3) << 12;
}

uint32_t cp_debug_port_words(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port) {
  if (port_address(chip, port) == 0) [[unlikely]] return 0;
  const bool a7xx = generation(chip) == Generation::A7xx;
  switch (port) {
    case CpDebugPort::SqeStat:
    case CpDebugPort::BvSqeStat:
    case CpDebugPort::LpacSqeStat: return a7xx ? 0x40 : 0x33;
    case CpDebugPort::UcodeDbg:
    case CpDebugPort::BvUcodeDbg:
    case CpDebugPort::LpacUcodeDbg: return 0x8000;
    case CpDebugPort::MemPool:
    case CpDebugPort::BvMemPool: return a7xx ? 0x2200 : 0x2060;
    case CpDebugPort::Roq:
      if (!a7xx) return map.gpu_read(kCpRoqThresholds2A6xx) >> 14;
      map.gpu_write(reg::gpu::kCpSqeUcodeDbgAddr, kUcodeDbgRoqThresholds);
      return 4 * (map.gpu_read(reg::gpu::kCpSqeUcodeDbgAddr + 1) >> 20);
  }
  return 0;
}

CpDebugStatus read_cp_debug_port(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port, ArrayView<uint32_t> out, uint32_t* words) {
  using namespace reg::gpu;
  *words = 0;
  const uint32_t address = port_address(chip, port);
  if (address == 0) [[unlikely]] return CpDebugStatus::NoSuchPort;
  const uint32_t count = cp_debug_port_words(map, chip, port);
  if (out.size() < count) [[unlikely]] return CpDebugStatus::TooSmall;
  ArrayView<uint32_t> dump = out.first(count);
  const bool pool = port == CpDebugPort::MemPool || port == CpDebugPort::BvMemPool;
  const bool a7xx = generation(chip) == Generation::A7xx;
  if (!pool) {
    read_words(map, address, dump);
  } else if (a7xx || is_a650_family(chip)) {
    // CHICKEN_DBG bit 2 around the dump (and the BV copy on chips with concurrent binning).
    const bool bv = has_bv(chip);
    set_bit(map, kCpChickenDbg, kChickenDbgPoolDump, true);
    if (bv) set_bit(map, kCpBvChickenDbg, kChickenDbgPoolDump, true);
    read_words(map, address, dump);
    if (bv) set_bit(map, kCpBvChickenDbg, kChickenDbgPoolDump, false);
    set_bit(map, kCpChickenDbg, kChickenDbgPoolDump, false);
  } else {
    // Other A6xx: the pool size saved, zeroed for the dump, restored, and recorded in the dump.
    const uint32_t size = map.gpu_read(kCpMemPoolSize);
    map.gpu_write(kCpMemPoolSize, 0);
    read_words(map, address, dump);
    map.gpu_write(kCpMemPoolSize, size);
    if (count > kMemPoolSizeWord) dump[kMemPoolSizeWord] = size;
  }
  *words = count;
  return CpDebugStatus::Ok;
}

CpDebugStatus read_pipe_port(AdrenoGmuRegisterMap& map, const ChipInfo& chip, CpDebugPort port, CpPipe pipe, ArrayView<uint32_t> out) {
  if (generation(chip) != Generation::A8xx) [[unlikely]] return CpDebugStatus::NoSuchPort;
  uint32_t address = 0;
  switch (port) {
    case CpDebugPort::SqeStat: address = kCpSqeStatAddrPipe; break;
    case CpDebugPort::UcodeDbg: address = kCpSqeUcodeDbgAddrPipe; break;
    case CpDebugPort::Roq: address = kCpRoqDbgAddrPipe; break;
    case CpDebugPort::MemPool: address = kCpMemPoolDbgAddrPipe; break;
    default: return CpDebugStatus::NoSuchPort;
  }
  map.gpu_write(reg::gpu::kCpApertureCntlHostA8xx, aperture_value(Generation::A8xx, pipe));
  if (port == CpDebugPort::MemPool) {
    set_bit(map, kCpChickenDbgPipe, kChickenDbgPoolDump, true);
    read_words(map, address, out);
    set_bit(map, kCpChickenDbgPipe, kChickenDbgPoolDump, false);
  } else {
    read_words(map, address, out);
  }
  map.gpu_write(reg::gpu::kCpApertureCntlHostA8xx, 0);
  return CpDebugStatus::Ok;
}

}  // namespace hardware::adreno_gmu
