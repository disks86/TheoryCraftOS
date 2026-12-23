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

// What the AMD firmware unit needs from the GPU it works on (docs/Hardware/AMD/FirmwarePspSmu.md section 4). The unit does not own the device:
// the AmdgpuCore unit (or a family unit) implements this interface over its register BAR, its IP discovery table, its PCIE index pair, its HDP
// and its GPU memory, and hands it to AmdFwPsp / AmdFwSmu. A host test puts tests/FakeAmdFwGpu.hpp in its place.
//
// Registers are named as in the document: (IP block, instance, segment, dword offset). Their byte offset in the register BAR is
// 4 * (segment base + offset); register_offset() does that sum once, with overflow checks, and the PSP and SMU classes keep the result.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_fw {

// The IP blocks whose registers the unit touches.
enum class Ip : uint8_t { Mp0, Mp1, Thm, Smuio, Gc, Pwr, Nbio, Count };

// Where a firmware buffer may live (section 4 table): the device decides between VRAM and GTT for VramOrGtt.
enum class Placement : uint8_t { Vram, Gtt, VramOrGtt };

// A GPU-visible buffer. `cpu` is the CPU's view of all of it; `gpu_address` is the address the PSP or SMU is given (GART or VRAM aperture,
// VMID 0, section 9); `vram_physical` is the offset in VRAM when `in_vram` (the TMR's "system physical address", section 7.2 step 9).
struct GpuBuffer {
  ByteView cpu;
  uint64_t gpu_address = 0;
  uint64_t vram_physical = 0;
  uint64_t cookie = 0;   // the device's own handle, for release()
  bool in_vram = false;

  bool valid() const { return !cpu.empty(); }
};

class IAmdFwDevice {
 public:
  // The register BAR (BAR5 on SOC15 parts, BAR2 before), byte offsets.
  virtual driver::IRegisterSpace& registers() = 0;
  // The dword base of segment `segment` of instance `instance` of `ip`. False if the device has no such segment.
  [[nodiscard]] virtual bool segment_base(Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const = 0;
  // System Management Network access through the PCIE index/data pair (section 4). The device serializes the pair.
  virtual uint32_t smn_read32(uint32_t address) = 0;
  virtual void smn_write32(uint32_t address, uint32_t value) = 0;
  // HDP flush (after the CPU wrote memory the PSP/SMU will read) and invalidate (before the CPU reads memory they wrote).
  virtual void hdp_flush() = 0;
  virtual void hdp_invalidate() = 0;
  // A zeroed buffer of `bytes` (a multiple of 4 KiB is asked for) aligned to `alignment` in the GPU's address space. False: out of memory.
  [[nodiscard]] virtual bool allocate(uint64_t bytes, uint64_t alignment, Placement placement, GpuBuffer* out) = 0;
  // Gives a buffer back; `buffer` is cleared. A buffer that is not valid is ignored.
  virtual void release(GpuBuffer& buffer) = 0;
  // The usable VRAM size in bytes (the firmware reservation query and the runtime database are placed from its top).
  virtual uint64_t vram_bytes() const = 0;

 protected:
  constexpr IAmdFwDevice() = default;
  ~IAmdFwDevice() = default;
};

// A register as the document names it.
struct RegisterName {
  Ip ip = Ip::Mp0;
  uint8_t segment = 0;
  uint32_t offset = 0;   // dwords from the segment base
};

// The byte offset of a register in the register BAR, or false (no such segment, or the sum leaves the BAR).
[[nodiscard]] inline bool register_offset(IAmdFwDevice& device, RegisterName name, uint64_t* out, uint8_t instance = 0) {
  uint32_t base = 0;
  if (!device.segment_base(name.ip, instance, name.segment, &base)) [[unlikely]] return false;
  const uint64_t dword = uint64_t{base} + name.offset;
  const uint64_t bytes = dword * 4;
  if (bytes > device.registers().length() || device.registers().length() - bytes < 4) [[unlikely]] return false;
  *out = bytes;
  return true;
}

// The SMN address of an MP1 firmware-flags style register: the public aperture (0x03B00000) OR-ed with the documented offset (section 5.2).
inline constexpr uint32_t kMp1PublicAperture = 0x03B00000u;
inline constexpr uint32_t mp1_smn(uint32_t offset) { return kMp1PublicAperture | offset; }

}  // namespace hardware::amd_fw
