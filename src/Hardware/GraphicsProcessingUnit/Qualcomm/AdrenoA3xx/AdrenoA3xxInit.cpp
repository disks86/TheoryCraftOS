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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::Generation;
using reg::byte;

const char* init_error_name(InitError error) {
  switch (error) {
    case InitError::None: return "none";
    case InitError::Chip: return "no VBIF setup for the chip";
    case InitError::Ring: return "ring not usable";
    case InitError::Protect: return "protect table";
    case InitError::Firmware: return "microcode upload failed";
    case InitError::OutOfMemory: return "out of memory";
    case InitError::Stream: return "CP_ME_INIT did not fit the ring";
    case InitError::NotIdle: return "CP not idle after CP_ME_INIT";
  }
  return "?";
}

bool program_vbif(driver::IRegisterSpace& registers, const ChipConfig& chip) {
  const ArrayView<const RegisterValue> values = vbif_sequence(chip);
  if (values.empty()) [[unlikely]] return false;
  for (const RegisterValue& value : values) registers.write32(byte(value.reg), value.value);
  return true;
}

void program_rbbm(driver::IRegisterSpace& registers, const ChipConfig& chip, Optional<uint32_t> gmem_ocmem_offset) {
  registers.write32(byte(reg::kRbbmGpuBusyMasked), 0xffffffffu);
  registers.write32(byte(reg::kRbbmSpHystCnt), 0x10);
  registers.write32(byte(reg::kRbbmWaitIdleClocksCtl), 0x10);
  registers.write32(byte(reg::kRbbmAhbCtl0), 0x00000001);
  registers.write32(byte(reg::kRbbmAhbCtl1), 0xa6ffffffu);
  registers.write32(byte(reg::kRbbmRbbmCtl), 0x00030000);
  registers.write32(byte(reg::kRbbmInterfaceHangIntCtl), 0x00010fff);
  registers.write32(byte(reg::kUcheCacheModeControlReg), 0x00000001);
  const Optional<uint32_t> clock_ctl = rbbm_clock_ctl(chip);
  if (clock_ctl.has_value()) registers.write32(byte(reg::kRbbmClockCtl), clock_ctl.value());
  const Optional<uint32_t> gpr0 = rbbm_gpr0_ctl(chip);
  if (gpr0.has_value()) registers.write32(byte(reg::kRbbmGpr0Ctl), gpr0.value());
  if (gmem_ocmem_offset.has_value()) registers.write32(byte(reg::kRbGmemBaseAddr), gmem_ocmem_offset.value() >> 14);
  registers.write32(byte(reg::kRbbmPerfctrCtl), 1);
  registers.write32(byte(reg::kRbbmInt0Mask), int0::kEnabled);
}

bool AdrenoA3xxIdleTest::idle() { return (registers_.read32(byte(reg::kRbbmStatus)) & kRbbmStatusGpuBusy) == 0; }

InitError initialize_hardware(driver::IRegisterSpace& registers, allocators::IAllocator& allocator, const InitParams& p, driver::ITimeSource& time) {
  if (!p.chip.valid()) [[unlikely]] return InitError::Chip;
  if (!p.ring || !p.memptrs || !p.ring->ready() || !p.memptrs->valid() || p.ring->size_dwords() * 4 != kRingBytes ||
      p.ring->gpu_address() > 0xFFFFFFFFull) [[unlikely]]
    return InitError::Ring;
  if (!p.pm4 || !p.pfp || p.pm4->loaded_dwords() == 0 || p.pfp->loaded_dwords() == 0) [[unlikely]] return InitError::Firmware;
  uint32_t rb_cntl = 0;
  if (!adreno_cs::rb_cntl_value(kRingBytes, adreno_cs::kRptrBlockBytes, false, &rb_cntl)) [[unlikely]] return InitError::Ring;

  // Step 3.
  if (!program_vbif(registers, p.chip)) [[unlikely]] return InitError::Chip;
  // Step 4.
  program_rbbm(registers, p.chip, p.gmem_ocmem_offset);
  // Step 5: pointers 0; the fence slot keeps the last retired number, but never one later than the last submitted (15.4).
  p.ring->reset();
  p.memptrs->set_rptr(0);
  if (adreno_cs::fence_before(p.last_fence_issued, p.memptrs->fence())) p.memptrs->set_fence(p.last_fence_issued);
  p.memptrs->clean();
  // Step 6.
  registers.write32(byte(reg::kCpRbCntl), rb_cntl);
  registers.write32(byte(reg::kCpRbBase), static_cast<uint32_t>(p.ring->gpu_address()));
  // Step 7.
  if (adreno_cs::program_protect(registers, Generation::A3xx, ArrayView<const uint32_t>(kProtectTable, kProtectEntries)) != adreno_cs::InitError::None)
      [[unlikely]]
    return InitError::Protect;
  // Steps 8 to 10: CP_DEBUG, then the ME and PFP images through their ports.
  if (adreno_cs::upload_through_ports(registers, Generation::A3xx, *p.pm4, *p.pfp) != adreno_cs::LoadError::None) [[unlikely]] return InitError::Firmware;
  // Step 11.
  registers.write32(byte(reg::kCpQueueThresholds), queue_thresholds(p.chip));
  // Step 12.
  if (adreno_cs::start_me(registers, Generation::A3xx) != adreno_cs::LoadError::None) [[unlikely]] return InitError::Firmware;

  // Step 13: CP_ME_INIT as the first packet, then idle.
  InitError result = InitError::None;
  {
    List<uint32_t> stream(allocator);
    adreno_cs::StreamWriter writer(Generation::A3xx, stream);
    adreno_cs::write_me_init(writer, adreno_cs::MeInitParams());
    adreno_cs::WptrDoorbell doorbell(registers, Generation::A3xx, time);
    adreno_cs::MmioRptrReader rptr(registers, reg::kCpRbRptr);
    adreno_cs::RptrPolicy policy;   // RPTR from CP_RB_RPTR, NO_UPDATE (10.1)
    AdrenoA3xxIdleTest idle(registers);
    if (!writer.ok()) [[unlikely]] {
      result = writer.error() == adreno_cs::WriterError::OutOfMemory ? InitError::OutOfMemory : InitError::Stream;
    } else {
      const adreno_cs::BringUpError sent = adreno_cs::submit_to_ring(*p.ring, *p.memptrs, Generation::A3xx, policy, allocator, stream.view(), doorbell, rptr, time);
      if (sent == adreno_cs::BringUpError::OutOfMemory) [[unlikely]] result = InitError::OutOfMemory;
      else if (sent != adreno_cs::BringUpError::None) [[unlikely]] result = InitError::Stream;
      else if (adreno_cs::wait_idle(rptr, p.ring->committed(), idle, time) != adreno_cs::IdleStatus::Idle) [[unlikely]] result = InitError::NotIdle;
    }
  }
  if (result != InitError::None) [[unlikely]] (void)adreno_cs::halt_cp(registers, Generation::A3xx);
  return result;
}

}  // namespace hardware::adreno_a3xx
