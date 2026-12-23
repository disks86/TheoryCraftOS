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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxBuffers.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_a8xx {

namespace {

constexpr uint64_t kMemptrsBufferBytes = uint64_t{adreno_cs::kMemptrsBytes} * kMaxRings;
static_assert(adreno_cs::kMemptrsBytes % 8 == 0, "memptrs blocks stay 8-byte aligned when packed");

void free_buffer(AdrenoA8xxGpuMemory& memory, adreno_gmu::GpuBuffer& buffer) {
  if (buffer.gpu_address != 0) (void)memory.free(buffer);
  buffer = adreno_gmu::GpuBuffer{};
}

// One image into a read-only buffer, without its header dword (section 8 "Files").
BufferStatus load_image(AdrenoA8xxGpuMemory& memory, ConstByteView file, adreno_gmu::GpuBuffer* out) {
  adreno_cs::FirmwareImage image;
  if (!image.parse(file) || image.loaded_dwords() == 0) [[unlikely]] return BufferStatus::BadImage;
  const ConstByteView loaded = image.loaded_bytes();
  if (memory.allocate(loaded.size(), adreno_cs::kMapReadOnly, out) != GpuMemoryStatus::Ok) [[unlikely]] return BufferStatus::NoMemory;
  out->host.first(loaded.size()).copy_from(loaded);
  AdrenoA8xxGpuMemory::clean(out->host);
  return BufferStatus::Ok;
}

}  // namespace

const char* buffer_status_name(BufferStatus status) {
  switch (status) {
    case BufferStatus::Ok: return "ok";
    case BufferStatus::BadConfig: return "bad ring configuration";
    case BufferStatus::NoMemory: return "out of GPU memory";
    case BufferStatus::BadImage: return "damaged microcode image";
    case BufferStatus::NotAllocated: return "buffers not allocated";
  }
  return "?";
}

BufferStatus AdrenoA8xxBuffers::allocate(AdrenoA8xxGpuMemory& memory, const BufferConfig& config) {
  if (rings_ != 0 || config.rings == 0 || config.rings > kMaxRings || (config.rings > 1 && config.record_bytes == 0) ||
      config.aqe_record_bytes > UINT64_MAX / 2 - config.record_bytes) [[unlikely]] {
    return BufferStatus::BadConfig;
  }
  auto fail = [&]() {
    rings_ = config.rings;   // so release() walks every slot that may hold something
    release(memory);
    return BufferStatus::NoMemory;
  };
  // Rings: the CP fetches them with its privileged accesses (APRIV RBFETCH); the GPU only reads them.
  for (uint32_t i = 0; i < config.rings; ++i) {
    if (memory.allocate(adreno_cs::kRingBytes, adreno_cs::kMapReadOnly | adreno_cs::kMapPrivileged, &ring_buffer_[i]) != GpuMemoryStatus::Ok)
      [[unlikely]] return fail();
    if (!ring_[i].attach(ring_buffer_[i].host.first(adreno_cs::kRingBytes), ring_buffer_[i].gpu_address)) [[unlikely]] return fail();
  }
  // memptrs: the CP writes the shadows and fences with privileged accesses (APRIV RBRPWB).
  if (memory.allocate(kMemptrsBufferBytes, adreno_cs::kMapPrivileged, &memptrs_buffer_) != GpuMemoryStatus::Ok) [[unlikely]] return fail();
  for (uint32_t i = 0; i < config.rings; ++i) {
    const uint64_t offset = uint64_t{adreno_cs::kMemptrsBytes} * i;
    if (!memptrs_[i].attach(memptrs_buffer_.host.subview(offset, adreno_cs::kMemptrsBytes), memptrs_buffer_.gpu_address + offset)) [[unlikely]]
      return fail();
  }
  if (config.rings > 1) {
    const uint64_t record_bytes = config.record_bytes + config.aqe_record_bytes;
    for (uint32_t i = 0; i < config.rings; ++i) {
      if (memory.allocate(record_bytes, adreno_cs::kMapPrivileged, &record_[i]) != GpuMemoryStatus::Ok) [[unlikely]] return fail();
      if (memory.allocate(adreno_cs::kSmmuInfoBytes, adreno_cs::kMapPrivileged | adreno_cs::kMapReadOnly, &smmu_info_[i]) != GpuMemoryStatus::Ok)
        [[unlikely]] return fail();
    }
    if (memory.allocate(adreno_cs::kKernelPostambleDwords * 4, adreno_cs::kMapPrivileged | adreno_cs::kMapReadOnly, &postamble_) != GpuMemoryStatus::Ok)
      [[unlikely]] return fail();
  }
  rings_ = config.rings;
  if (config.rings > 1 && write_postamble(!config.sysprof) != BufferStatus::Ok) [[unlikely]] return fail();
  return BufferStatus::Ok;
}

BufferStatus AdrenoA8xxBuffers::load_microcode(AdrenoA8xxGpuMemory& memory, ConstByteView sqe_file, ConstByteView aqe_file) {
  free_buffer(memory, sqe_);
  free_buffer(memory, aqe_);
  BufferStatus status = load_image(memory, sqe_file, &sqe_);
  if (status != BufferStatus::Ok) [[unlikely]] {
    free_buffer(memory, sqe_);
    return status;
  }
  if (!aqe_file.empty()) {
    status = load_image(memory, aqe_file, &aqe_);
    if (status != BufferStatus::Ok) [[unlikely]] {
      free_buffer(memory, aqe_);
      free_buffer(memory, sqe_);
      return status;
    }
  }
  return BufferStatus::Ok;
}

void AdrenoA8xxBuffers::release(AdrenoA8xxGpuMemory& memory) {
  for (uint32_t i = 0; i < kMaxRings; ++i) {
    free_buffer(memory, ring_buffer_[i]);
    free_buffer(memory, record_[i]);
    free_buffer(memory, smmu_info_[i]);
    ring_[i] = adreno_cs::Ring();
    memptrs_[i] = adreno_cs::Memptrs();
  }
  free_buffer(memory, memptrs_buffer_);
  free_buffer(memory, postamble_);
  free_buffer(memory, sqe_);
  free_buffer(memory, aqe_);
  rings_ = 0;
  postamble_enabled_ = false;
}

BufferStatus AdrenoA8xxBuffers::reset_for_init(uint64_t global_ttbr0) {
  if (rings_ == 0) [[unlikely]] return BufferStatus::NotAllocated;
  // Read pointers and their memory copies back to the ring start; the fences stay (sequence numbers carry on across a re-init).
  for (uint32_t i = 0; i < rings_; ++i) {
    ring_[i].reset();
    memptrs_[i].set_rptr(0);
    memptrs_[i].set_bv_rptr(0);
    memptrs_[i].clean();
  }
  if (!preemption()) return BufferStatus::Ok;
  for (uint32_t i = 0; i < rings_; ++i) {
    adreno_cs::PreemptRecordInit init;
    init.cntl = kRbCntlValue;
    init.rptr_shadow = memptrs_[i].address_of(adreno_cs::kMemptrsRptr);
    init.ring_base = ring_[i].gpu_address();
    init.counter = 0;   // section 10: the A8xx header's counter is 0
    init.bv_rptr_shadow = memptrs_[i].address_of(adreno_cs::kMemptrsBvRptr);
    // Only the header is reset (write_preempt_record zeroes the view it is given); the save area is the CP's.
    if (!adreno_cs::write_preempt_record(adreno_cs::Generation::A8xx, record_[i].host.first(adreno_cs::kA6xxRecordHeaderBytes), init) ||
        !adreno_cs::write_smmu_info(smmu_info_[i].host, global_ttbr0, kSmmuInfoInitialAsid, 0, 0)) [[unlikely]] {
      return BufferStatus::NotAllocated;
    }
    AdrenoA8xxGpuMemory::clean(record_[i].host.first(adreno_cs::kA6xxRecordHeaderBytes));
    AdrenoA8xxGpuMemory::clean(smmu_info_[i].host);
  }
  return BufferStatus::Ok;
}

BufferStatus AdrenoA8xxBuffers::write_postamble(bool enabled) {
  if (postamble_.gpu_address == 0) [[unlikely]] return BufferStatus::NotAllocated;
  uint32_t words[adreno_cs::kKernelPostambleDwords];
  if (!adreno_cs::build_kernel_postamble(reg::gpu::kRbbmPerfctrSramInitCmd, reg::gpu::kRbbmPerfctrSramInitStatus, !enabled, words)) [[unlikely]]
    return BufferStatus::NotAllocated;
  ByteWriter out(postamble_.host);
  for (uint32_t word : words) out.le32(word);
  if (!out.ok()) [[unlikely]] return BufferStatus::NotAllocated;
  AdrenoA8xxGpuMemory::clean(postamble_.host);
  postamble_enabled_ = enabled;
  return BufferStatus::Ok;
}

BufferStatus AdrenoA8xxBuffers::set_postamble(bool enabled) {
  if (!preemption()) [[unlikely]] return BufferStatus::NotAllocated;
  if (enabled == postamble_enabled_) return BufferStatus::Ok;
  return write_postamble(enabled);
}

}  // namespace hardware::adreno_a8xx
