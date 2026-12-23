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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxAddressSpace.hpp"

namespace hardware::adreno_a5xx {

static_assert(kMapReadOnly == adreno_cs::kMapReadOnly && kMapPrivileged == adreno_cs::kMapPrivileged);

const char* space_status_name(SpaceStatus status) {
  switch (status) {
    case SpaceStatus::Ok: return "ok";
    case SpaceStatus::OutOfMemory: return "out of memory for the GPU page tables";
    case SpaceStatus::NotReady: return "GPU page tables not initialised";
    case SpaceStatus::BankTimeout: return "SMMU TLB flush timed out";
    case SpaceStatus::BadArgument: return "SMMU context bank refused the table";
  }
  return "unknown";
}

SpaceStatus AdrenoA5xxAddressSpace::initialize() {
  if (space_.ready()) return SpaceStatus::Ok;
  return space_.initialize() ? SpaceStatus::Ok : SpaceStatus::OutOfMemory;
}

SpaceStatus AdrenoA5xxAddressSpace::attach(adreno_cs::AdrenoCsContextBank& bank, adreno_cs::FaultMode mode) {
  if (!space_.ready()) [[unlikely]] return SpaceStatus::NotReady;
  space_.set_tlb(nullptr);
  bank_ = nullptr;
  switch (bank.attach_kernel(space_, 32, coherent_walk_, mode)) {
    case adreno_cs::BankStatus::Ok: break;
    case adreno_cs::BankStatus::Timeout: [[unlikely]] return SpaceStatus::BankTimeout;
    case adreno_cs::BankStatus::BadArgument: [[unlikely]] return SpaceStatus::BadArgument;
  }
  bank_ = &bank;
  space_.set_tlb(&bank);
  return SpaceStatus::Ok;
}

void AdrenoA5xxAddressSpace::detach() {
  space_.set_tlb(nullptr);
  bank_ = nullptr;
}

bool AdrenoA5xxAddressSpace::map(const driver::DmaBuffer& buffer, uint32_t flags, uint64_t* iova) {
  const uint64_t bus = buffer.bus(), bytes = buffer.size();
  if (bytes == 0 || (bytes & (kGpuPageBytes - 1)) != 0 || (bus & (kGpuPageBytes - 1)) != 0 || (flags & ~adreno_cs::kMapFlagsMask) != 0) [[unlikely]] {
    last_error_ = adreno_cs::VmStatus::BadArgument;
    return false;
  }
  uint64_t address = 0;
  const adreno_cs::VmStatus status = space_.map(bus, bytes, flags, &address);
  if (status != adreno_cs::VmStatus::Ok) [[unlikely]] {
    last_error_ = status;
    return false;
  }
  *iova = address;
  return true;
}

bool AdrenoA5xxAddressSpace::unmap(uint64_t iova) {
  const adreno_cs::VmStatus status = space_.unmap(iova);
  if (status != adreno_cs::VmStatus::Ok) [[unlikely]] {
    last_error_ = status;
    return false;
  }
  return true;
}

}  // namespace hardware::adreno_a5xx
