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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_memfifo {

namespace {

using G = NvMemFifoGeneration;

constexpr uint32_t kGv100Base = 0x100e24;
constexpr uint32_t kGv100Stride = 0x14;
constexpr uint32_t kTu102Base = 0xb83000;
constexpr uint32_t kTu102Stride = 0x20;
constexpr uint32_t kTu102InfoVector = 0x100ee0;
constexpr uint32_t kTu102BufferVector = 0x100ee4;
constexpr uint32_t kEntryInfo1 = 0x1c;
constexpr uint32_t kLoPhysical = 1u << 0;
constexpr uint32_t kLoVolatile = 1u << 3;

uint32_t rd(driver::IRegisterSpace& bar0, uint32_t offset) { return static_cast<uint32_t>(bar0.read(offset, 4)); }
void wr(driver::IRegisterSpace& bar0, uint32_t offset, uint32_t value) { bar0.write(offset, 4, value); }

bool gp100_buffer(const NvMemFifoChip& chip) { return chip.generation == G::Pascal && chip.replayable_faults; }

}  // namespace

Optional<NvMemFifoFaultBufferRegisters> nvmf_fault_buffer_registers(const NvMemFifoChip& chip, uint32_t buffer) {
  if (!chip.fault_buffers || chip.gsp_only || buffer > 1) return {};
  const bool volta = chip.generation == G::Volta;
  const uint32_t base = volta ? kGv100Base + kGv100Stride * buffer : kTu102Base + kTu102Stride * buffer;
  NvMemFifoFaultBufferRegisters r;
  r.lo = base;
  r.hi = base + 0x4;
  r.get = base + 0x8;
  r.put = base + 0xc;
  r.size = base + 0x10;
  return r;
}

uint32_t nvmf_fault_buffer_count(const NvMemFifoChip& chip) {
  if (chip.fault_buffers && !chip.gsp_only) return 2;
  return gp100_buffer(chip) ? 1 : 0;
}

Optional<uint32_t> nvmf_fault_buffer_default_entries(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer) {
  const Optional<NvMemFifoFaultBufferRegisters> regs = nvmf_fault_buffer_registers(chip, buffer);
  if (!regs.has_value()) [[unlikely]] return {};
  const uint32_t size = rd(bar0, regs.value().size);
  if (size == 0xffffffffu) [[unlikely]] return {};
  wr(bar0, regs.value().size, size | kNvmfFaultBufferSetDefault);
  const uint32_t entries = rd(bar0, regs.value().size) & kNvmfFaultBufferIndexMask;
  if (entries == 0) [[unlikely]] return {};
  return entries;
}

Optional<uint64_t> nvmf_fault_buffer_bytes(uint32_t entries) {
  if (entries == 0 || entries > kNvmfFaultBufferIndexMask) [[unlikely]] return {};
  return uint64_t{entries} * kNvmfFaultEntryBytes;
}

bool nvmf_fault_buffer_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer, const NvMemFifoFaultBufferPlacement& p) {
  const Optional<NvMemFifoFaultBufferRegisters> regs = nvmf_fault_buffer_registers(chip, buffer);
  if (!regs.has_value() || (p.address & 0xfff) != 0) [[unlikely]] return false;
  uint32_t lo = static_cast<uint32_t>(p.address) & 0xfffff000u;
  if (p.physical) {
    uint32_t target = 0;
    switch (p.aperture) {
      case NvMemFifoAperture::Vram: target = 0; break;
      case NvMemFifoAperture::SystemCoherent: target = 2; break;
      case NvMemFifoAperture::SystemNonCoherent: target = 3; break;
      case NvMemFifoAperture::Peer: return false;
    }
    lo |= kLoPhysical | (target << 1) | (p.volatile_ ? kLoVolatile : 0);
  }
  const NvMemFifoFaultBufferRegisters& r = regs.value();
  wr(bar0, r.size, (rd(bar0, r.size) & ~(kNvmfFaultBufferEnable | kNvmfFaultBufferSetDefault)) | kNvmfFaultBufferSetDefault);
  wr(bar0, r.hi, static_cast<uint32_t>(p.address >> 32));
  wr(bar0, r.lo, lo);
  // SET_DEFAULT is a trigger: it is not written again with ENABLE, so the size it loaded stays.
  wr(bar0, r.size, (rd(bar0, r.size) & ~kNvmfFaultBufferSetDefault) | kNvmfFaultBufferEnable);
  return true;
}

bool nvmf_fault_buffer_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint32_t buffer) {
  const Optional<NvMemFifoFaultBufferRegisters> regs = nvmf_fault_buffer_registers(chip, buffer);
  if (!regs.has_value()) [[unlikely]] return false;
  wr(bar0, regs.value().size, rd(bar0, regs.value().size) & ~kNvmfFaultBufferEnable);
  return true;
}

Optional<NvMemFifoFaultVectors> nvmf_tu102_fault_vectors(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (!chip.fault_buffers || chip.gsp_only || chip.generation == G::Volta) [[unlikely]] return {};
  NvMemFifoFaultVectors v;
  v.info = rd(bar0, kTu102InfoVector) & 0xffff;
  for (uint32_t i = 0; i < 2; ++i) v.buffer[i] = rd(bar0, kTu102BufferVector + 4 * i) >> 16;
  return v;
}

// ---- Processing ----

bool NvMemFifoFaultBuffer::initialize(const NvMemFifoChip& chip, uint32_t buffer, ByteView memory, uint32_t entries) {
  const Optional<uint64_t> bytes = nvmf_fault_buffer_bytes(entries);
  if (!bytes.has_value() || memory.size() < bytes.value()) [[unlikely]] return false;
  const Optional<NvMemFifoFaultBufferRegisters> regs = nvmf_fault_buffer_registers(chip, buffer);
  if (regs.has_value()) {
    get_register_ = regs.value().get;
    put_register_ = regs.value().put;
    gp100_ = false;
  } else if (gp100_buffer(chip) && buffer == kNvmfFaultBufferReplayable) {
    get_register_ = kNvmfGp100FaultBufferGet;
    put_register_ = kNvmfGp100FaultBufferPut;
    gp100_ = true;
  } else {
    return false;
  }
  chip_ = chip;
  buffer_ = buffer;
  memory_ = memory;
  entries_ = entries;
  ready_ = true;
  return true;
}

bool NvMemFifoFaultBuffer::process(driver::IRegisterSpace& bar0, INvMemFifoFaultSink& sink, NvMemFifoFaultBufferReport* report) {
  if (!ready_) [[unlikely]] return false;
  NvMemFifoFaultBufferReport r;
  const uint32_t get_value = rd(bar0, get_register_);
  const uint32_t put_value = rd(bar0, put_register_);
  if (get_value == 0xffffffffu && put_value == 0xffffffffu) [[unlikely]] {
    r.device_gone = true;
    *report = r;
    return true;
  }
  // The GP100 registers hold the bare index; the GV100+ ones carry the status bits 30-31 beside [19:0].
  const uint32_t status = gp100_ ? 0 : ((get_value | put_value) & (kNvmfFaultBufferOverflow | kNvmfFaultBufferCorrupted));
  r.overflow = (status & kNvmfFaultBufferOverflow) != 0;
  r.corrupted = (status & kNvmfFaultBufferCorrupted) != 0;
  uint32_t get = get_value & kNvmfFaultBufferIndexMask;
  const uint32_t put = put_value & kNvmfFaultBufferIndexMask;
  if (put >= entries_) [[unlikely]] {
    r.bad_put = true;
    *report = r;
    return true;
  }
  if (r.corrupted || get >= entries_) {
    // GET cannot be trusted: drop what lies between and restart at PUT.
    get = put;
    r.corrupted = true;
  } else {
    while (get != put) {
      const ByteView entry = memory_.subview(uint64_t{get} * kNvmfFaultEntryBytes, kNvmfFaultEntryBytes);
      NvMemFifoMmuFault fault;
      if (nvmf_decode_fault_entry(chip_, entry, &fault) && fault.valid) {
        sink.fault(buffer_, fault);
        ++r.processed;
        // The entry is consumed: clear VALID so a reused slot is not mistaken for a new fault.
        uint32_t info1 = 0;
        if (nvmf_load32(entry, kEntryInfo1, &info1)) (void)nvmf_store32(entry, kEntryInfo1, info1 & ~kNvmfFaultEntryValid);
      } else {
        ++r.skipped;
      }
      get = get + 1 == entries_ ? 0 : get + 1;
      wr(bar0, get_register_, get);
    }
  }
  if (status != 0) wr(bar0, get_register_, get | status);   // write-1-to-clear, after the entries were consumed
  else if (r.corrupted) wr(bar0, get_register_, get);
  *report = r;
  return true;
}

// ---- GP100 ----

bool nvmf_gp100_fault_buffer_enable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0, uint64_t address, uint32_t entries) {
  if (!gp100_buffer(chip) || (address & 0xfff) != 0 || !nvmf_fault_buffer_bytes(entries).has_value()) [[unlikely]] return false;
  wr(bar0, kNvmfGp100FaultBufferHi, static_cast<uint32_t>(address >> 32));
  wr(bar0, kNvmfGp100FaultBufferEntries, entries);
  wr(bar0, kNvmfGp100FaultBufferLo, static_cast<uint32_t>(address) | 1u);
  return true;
}

bool nvmf_gp100_fault_buffer_disable(const NvMemFifoChip& chip, driver::IRegisterSpace& bar0) {
  if (!gp100_buffer(chip)) [[unlikely]] return false;
  wr(bar0, kNvmfGp100FaultBufferLo, rd(bar0, kNvmfGp100FaultBufferLo) & ~1u);
  return true;
}

// ---- Replay and cancel ----

NvMemFifoInvalidate nvmf_fault_replay_invalidate() { return nvmf_invalidate_from_type(0x0b); }

Optional<NvMemFifoInvalidate> nvmf_fault_cancel_invalidate(const NvMemFifoMmuFault& fault) {
  if (fault.client > 0x3f || fault.gpc > 0x1f) [[unlikely]] return {};
  NvMemFifoInvalidate inv = nvmf_invalidate_from_type(0x1b);
  inv.cancel_client = static_cast<uint8_t>(fault.client);
  inv.cancel_gpc = static_cast<uint8_t>(fault.gpc);
  inv.cancel_hub = fault.hub;
  return inv;
}

uint32_t nvmf_gp100_fecs_context(uint64_t instance, uint8_t aperture) {
  return (static_cast<uint32_t>(instance >> 12) & 0x0fffffffu) | (uint32_t{aperture & 3u} << 28) | 0x80000000u;
}

}  // namespace hardware::nv_memfifo
