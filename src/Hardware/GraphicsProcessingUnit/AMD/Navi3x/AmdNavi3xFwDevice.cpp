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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFwDevice.hpp"

namespace hardware::amd_navi3x {

bool discovery_ip(amd_fw::Ip ip, amd_core::Ip* out) {
  switch (ip) {
    case amd_fw::Ip::Mp0: *out = amd_core::Ip::kMp0; return true;
    case amd_fw::Ip::Mp1: *out = amd_core::Ip::kMp1; return true;
    case amd_fw::Ip::Thm: *out = amd_core::Ip::kThm; return true;
    case amd_fw::Ip::Smuio: *out = amd_core::Ip::kSmuio; return true;
    case amd_fw::Ip::Gc: *out = amd_core::Ip::kGc; return true;
    case amd_fw::Ip::Pwr: *out = amd_core::Ip::kPwr; return true;
    case amd_fw::Ip::Nbio: *out = amd_core::Ip::kNbio; return true;
    case amd_fw::Ip::Count: break;
  }
  return false;
}

bool AmdNavi3xFwDevice::segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const {
  amd_core::Ip core = amd_core::Ip::kGc;
  if (!discovery_ip(ip, &core)) [[unlikely]] return false;
  const amd_core::IpEntry* entry = table_.find(core, instance);
  if (!entry || segment >= entry->base_count) [[unlikely]] return false;
  *dword_base = entry->base[segment];
  return true;
}

uint32_t AmdNavi3xFwDevice::smn_read32(uint32_t address) {
  uint32_t value = 0;
  if (nbio_.smn_read(address, &value) != NbioStatus::kOk) [[unlikely]] {
    __atomic_add_fetch(&smn_failures_, 1, __ATOMIC_RELAXED);
    return 0xFFFFFFFFu;
  }
  return value;
}

void AmdNavi3xFwDevice::smn_write32(uint32_t address, uint32_t value) {
  if (nbio_.smn_write(address, value) != NbioStatus::kOk) [[unlikely]] __atomic_add_fetch(&smn_failures_, 1, __ATOMIC_RELAXED);
}

void AmdNavi3xFwDevice::hdp_flush() {
  if (!hdp_.flush_hdp()) [[unlikely]] __atomic_add_fetch(&hdp_failures_, 1, __ATOMIC_RELAXED);
}

bool AmdNavi3xFwDevice::allocate_gtt(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out) {
  GttBuffer b;
  const uint64_t align = alignment < kGpuPageBytes ? kGpuPageBytes : alignment;
  const MemoryStatus status = memory_.allocate(bytes, &b, align);
  // kTlb: the buffer is bound but the flush failed. Before the PSP uses it nothing stale can be cached for a fresh range, but a failed
  // flush means the hub is not answering: give it back.
  if (status == MemoryStatus::kTlb) [[unlikely]] {
    (void)memory_.release(b);
    return false;
  }
  if (status != MemoryStatus::kOk) [[unlikely]] return false;
  amd_fw::GpuBuffer g;
  g.cpu = b.cpu.first(bytes);
  g.gpu_address = b.gpu;
  g.cookie = b.id;
  g.in_vram = false;
  *out = g;
  return true;
}

bool AmdNavi3xFwDevice::allocate_vram(uint64_t bytes, uint64_t alignment, amd_fw::GpuBuffer* out) {
  VramBuffer b;
  if (memory_.allocate_vram(bytes, alignment, &b) != MemoryStatus::kOk) [[unlikely]] return false;
  amd_fw::GpuBuffer g;
  g.cpu = b.cpu;
  g.gpu_address = b.mc;
  g.vram_physical = b.offset;
  g.cookie = kVramCookie | b.offset;
  g.in_vram = true;
  *out = g;
  return true;
}

bool AmdNavi3xFwDevice::allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) {
  if (bytes == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  switch (placement) {
    case amd_fw::Placement::Vram: return allocate_vram(bytes, alignment, out);
    case amd_fw::Placement::Gtt: return allocate_gtt(bytes, alignment, out);
    case amd_fw::Placement::VramOrGtt:
      if (!apu_ && allocate_vram(bytes, alignment, out)) return true;
      return allocate_gtt(bytes, alignment, out);
  }
  return false;
}

void AmdNavi3xFwDevice::release(amd_fw::GpuBuffer& buffer) {
  if (!buffer.valid()) return;
  if (buffer.in_vram) {
    VramBuffer b;
    b.cpu = buffer.cpu;
    b.mc = buffer.gpu_address;
    b.offset = buffer.vram_physical;
    (void)memory_.release_vram(b);   // kUnknown only for a buffer this device did not hand out: nothing to give back
  } else {
    GttBuffer b;
    b.cpu = buffer.cpu;
    b.gpu = buffer.gpu_address;
    b.id = static_cast<uint32_t>(buffer.cookie);
    (void)memory_.release(b);        // a failed flush after the release leaves the entries cleared: the memory is gone either way
  }
  buffer = amd_fw::GpuBuffer{};
}

}  // namespace hardware::amd_navi3x
